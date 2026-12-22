//===- EcoProgramModuleLoad.cpp - The program module loaded in the background -===//
//
// See EcoProgramModuleLoad.h. The thread, the hold, the exit rule and the park are the latch's
// (EcoLoadLatch.h); this file is the work: the parse and the binding of the facts.
//
//===----------------------------------------------------------------------===//

#include "EcoProgramModuleLoad.h"

#include "EcoLazyEngine.h"
#include "EcoProgramItems.h"
#include "EcoSplit.h"
#include "LoweringStats.h"

#include "llvm/Support/ErrorHandling.h"

#include <csignal>

#if !defined(_WIN32)
#include <pthread.h>
#endif

namespace eco::jit {

namespace {

thread_local ProgramModuleLoad *tlLoad = nullptr;
thread_local LoadLatch *tlLatch = nullptr;

// As a compile thread (HEAP_106): no handler of the program's runs here.
void blockAsynchronousSignals() {
#if !defined(_WIN32)
    sigset_t set;
    sigfillset(&set);
    for (int signo : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS})
        sigdelset(&set, signo);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
#endif
}

} // namespace

ProgramModuleLoad::ProgramModuleLoad(Options options) : options_(std::move(options)) {}

std::shared_ptr<ProgramModuleLoad> ProgramModuleLoad::start(Options options) {
    std::shared_ptr<ProgramModuleLoad> load(new ProgramModuleLoad(std::move(options)));
    ProgramModuleLoad *self = load.get();
    LoadLatch::Work work;
    work.hold = self->options_.hold;
    work.threadBegins = [self] {
        blockAsynchronousSignals();
        if (self->options_.hooks.threadStarted)
            self->options_.hooks.threadStarted();
        tlLoad = self;
        tlLatch = &self->latch_;
        setThreadFatalPark(&ProgramModuleLoad::parkThisThread);
    };
    work.threadEnds = [self] {
        setThreadFatalPark(nullptr);
        tlLoad = nullptr;
        tlLatch = nullptr;
        if (self->options_.hooks.threadEnding)
            self->options_.hooks.threadEnding();
    };
    work.run = [self] { return self->load(); };
    self->latch_.start(std::move(work));
    return load;
}

// The latch's destructor stops and joins the thread first (it is the last member).
ProgramModuleLoad::~ProgramModuleLoad() { latch_.stopForExit(); }

std::string ProgramModuleLoad::load() {
    const auto t0 = std::chrono::steady_clock::now();
    std::string why;
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> module =
        options_.failParseForTest
            ? llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>(
                  llvm::createStringError("the parse failed (test hook)"))
            : readProgramModule(options_.bytes->getMemBufferRef(), *options_.context);
    if (!module)
        why = "program module: " + llvm::toString(module.takeError());
    else if (options_.facts)
        if (llvm::Error err = bindSplitFacts(*options_.facts, **module))
            why = "program module: " + llvm::toString(std::move(err));
    if (!why.empty()) {
        // The bad item goes; then R-B38's fallback, today's cold path on the input.
        if (options_.onFailure)
            options_.onFailure(why);
        if (module && *module)
            module->release()->erase();
        if (!options_.coldPath || !options_.source)
            return why;
        auto cold = options_.coldPath(std::move(options_.source));
        if (!cold) {
            setThreadFatalPark(nullptr);
            llvm::report_fatal_error(llvm::Twine("internal error: the program cache's set was bad (") +
                                     why + ") and the program's own path failed: " +
                                     llvm::toString(cold.takeError()));
        }
        if (options_.facts)
            if (llvm::Error err = bindSplitFacts(*options_.facts, **cold)) {
                setThreadFatalPark(nullptr);
                llvm::report_fatal_error(
                    llvm::Twine("internal error: the program cache's facts do not match the "
                                "program: ") +
                    llvm::toString(std::move(err)));
            }
        module = std::move(cold);
        fellBack_.store(true);
    }
    module_ = std::move(*module);
    options_.bytes.reset();    // the module no longer reads them
    options_.source.reset();   // nor the input (R-B38)
    if (options_.stats)
        options_.stats->record(fellBack_.load() ? "  program: module load (background, fallback)"
                                                : "  program: module load (background)",
                               std::chrono::steady_clock::now() - t0);
    return "";
}

void ProgramModuleLoad::parkThisThread(const char *reason, void (*beforePark)(const char *reason)) {
    if (!tlLatch)
        return;
    if (beforePark)
        beforePark(reason);
    tlLatch->park(std::string("program module: the loader thread failed (") + reason + ")");
}

llvm::Expected<mlir::ModuleOp> ProgramModuleLoad::wait() {
    std::string why;
    std::chrono::steady_clock::duration waited{};
    const bool ok = latch_.wait(why, &waited);
    if (options_.stats && waited.count() > 0)
        options_.stats->record("  program: module wait", waited);
    if (!ok)
        return llvm::createStringError(why);
    return *module_;
}

mlir::ModuleOp ProgramModuleLoad::moduleIfReady() const {
    return latch_.ready() ? *module_ : mlir::ModuleOp();
}

bool ProgramModuleLoad::ended() const { return latch_.done(); }

void ProgramModuleLoad::mainStarted() { latch_.mainStarted(); }
void ProgramModuleLoad::stopForExit() { latch_.stopForExit(); }
std::chrono::steady_clock::duration ProgramModuleLoad::loadTime() const { return latch_.runTime(); }
std::chrono::steady_clock::duration ProgramModuleLoad::waitTime() const { return latch_.waitTime(); }
uint64_t ProgramModuleLoad::waits() const { return latch_.waits(); }

const char *ProgramModuleLoad::stateName() const {
    switch (latch_.state()) {
    case LoadLatch::State::Held: return "held";
    case LoadLatch::State::Running: return "parsing";
    case LoadLatch::State::Ready: return fellBack_.load() ? "loaded (fallback)" : "loaded";
    case LoadLatch::State::Failed: return latch_.stoppedBeforeRun() ? "not loaded (exit)" : "failed";
    case LoadLatch::State::Parked: return "parked";
    }
    return "?";
}

} // namespace eco::jit
