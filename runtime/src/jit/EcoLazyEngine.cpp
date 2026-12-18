//===- EcoLazyEngine.cpp - The lazy JIT engine ----------------------------===//

#include "EcoLazyEngine.h"

#include "EcoJitTls.h"
#include "EcoUnitDigest.h"
#include "EcoUnitLoweringKey.h"

#include "LoweringStats.h"
#include "allocator/RuntimeExports.h"
#include "allocator/StackMap.hpp"
#include "allocator/StackUnwind.hpp"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace eco::jit {

char LinkLeftNoTrace::ID = 0;

namespace {

thread_local llvm::StringRef tlLoweringFunction;
thread_local LowerReason tlLoweringReason = LowerReason::Start;
// Inside a unit's work on this compile thread: `unitBegins` was called and
// `unitEnds` is still owed (a Demand item lowers and publishes in one go).
thread_local bool tlInUnit = false;
std::atomic<LazyEngine *> gRunning{nullptr};
// Held by the before-exit hook while it uses the running engine, and by
// ~LazyEngine while it stops being the running one, so the hook never uses an
// engine being destroyed (06 review S10).
std::mutex gRunningMutex;
std::atomic_flag gLateReporter = ATOMIC_FLAG_INIT;

int64_t monotonicNs() {
#if defined(_WIN32)
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

int64_t currentTid() {
#if defined(_WIN32)
    return (int64_t)GetCurrentThreadId();
#elif defined(__linux__)
    return (int64_t)syscall(SYS_gettid);
#else
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    return (int64_t)tid;
#endif
}

// Blocks the calling thread for ever (a second failing compile thread, or a
// mutator whose unit failed: the process is ending).
[[noreturn]] void blockForever() {
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(24));
}

// Returns `text` on one line: each line break becomes "; ".
std::string oneLine(llvm::StringRef text) {
    std::string out;
    for (char c : text.rtrim("\n")) {
        if (c == '\n')
            out += "; ";
        else if (c != '\r')
            out += c;
    }
    return out;
}

} // namespace

llvm::StringRef currentLoweringFunction() { return tlLoweringFunction; }

LowerReason currentLoweringReason() { return tlLoweringReason; }

/**
 * The unit log (Design 18, `ECO_RUN_UNIT_LOG=<prefix>`): five CSV files a
 * row at a time, each row one `write` on a file opened for appending, by the
 * thread the event happens on, from a stack buffer (nothing on the Elm heap).
 */
class UnitLog {
public:
    // Opens `<prefix>.{functions,plan,events,code,objects}.csv`; returns null
    // after a message on stderr if one cannot be created.
    static std::unique_ptr<UnitLog> open(const std::string &prefix, int64_t epochNs) {
        auto log = std::unique_ptr<UnitLog>(new UnitLog());
        log->epochNs_ = epochNs;
        const char *names[] = {"functions", "plan", "events", "code", "objects"};
        for (int k = 0; k < 5; ++k) {
            std::string path = prefix + "." + names[k] + ".csv";
#if defined(_WIN32)
            log->fd_[k] = _open(path.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_APPEND | _O_BINARY,
                                0644);
#else
            log->fd_[k] = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC,
                                 0644);
#endif
            if (log->fd_[k] < 0) {
                std::fprintf(stderr, "eco JIT: cannot write the unit log %s\n", path.c_str());
                return nullptr;
            }
        }
        return log;
    }
    ~UnitLog() {
        for (int fd : fd_)
            if (fd >= 0) {
#if defined(_WIN32)
                _close(fd);
#else
                ::close(fd);
#endif
            }
    }

    enum File { Functions = 0, Plan, Events, Code, Objects };

    // Writes one formatted row to `file`.
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    void row(File file, const char *fmt, ...) {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        if (n < 0)
            return;
        if ((size_t)n >= sizeof buf)
            n = (int)sizeof buf - 1;
        writeAll(file, buf, (size_t)n);
    }
    // Writes `text` (any length) to `file` as one write.
    void text(File file, const std::string &s) { writeAll(file, s.data(), s.size()); }
    // Seconds since the epoch, for a monotonic time `ns`.
    double seconds(int64_t ns) const { return (double)(ns - epochNs_) / 1e9; }
    int64_t epochNs() const { return epochNs_; }

private:
    UnitLog() = default;
    void writeAll(File file, const char *p, size_t n) {
        while (n > 0) {
#if defined(_WIN32)
            int w = _write(fd_[file], p, (unsigned)n);
#else
            ssize_t w = ::write(fd_[file], p, n);
#endif
            if (w <= 0)
                return;
            p += w;
            n -= (size_t)w;
        }
    }
    int fd_[5] = {-1, -1, -1, -1, -1};
    int64_t epochNs_ = 0;
};

namespace {

// The first 8 bytes of SHA-256 over the units and their members' names in
// order, as 16 hex digits.
std::string planHash(const UnitPlan &plan) {
    llvm::SHA256 h;
    for (const Unit &u : plan.units) {
        for (uint32_t m : u.members) {
            h.update(plan.index.functions[m].name);
            h.update(llvm::StringRef("\n"));
        }
        h.update(llvm::StringRef("\x1e"));
    }
    std::array<uint8_t, 32> d = h.final();
    return llvm::toHex(llvm::ArrayRef<uint8_t>(d.data(), 8), /*LowerCase=*/true);
}

// The first 8 bytes of SHA-256 over `bytes`, as 16 hex digits (objects.csv).
std::string objectHash(llvm::StringRef bytes) {
    std::array<uint8_t, 32> d = llvm::SHA256::hash(
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
    return llvm::toHex(llvm::ArrayRef<uint8_t>(d.data(), 8), /*LowerCase=*/true);
}

// The before-exit hook (eco_set_before_exit_hook): stops the running
// engine's compile threads before `std::exit` runs anything.
void stopEngineBeforeExit() {
    std::lock_guard<std::mutex> lock(gRunningMutex);
    if (LazyEngine *e = LazyEngine::running())
        e->finishForExit();
}

// Adds the [start, end) ranges of `ranges` up: the lowest start and the
// total size.
std::pair<uint64_t, uint64_t> span(const std::vector<std::pair<uint64_t, uint64_t>> &ranges) {
    uint64_t lo = UINT64_MAX, size = 0;
    for (auto [a, b] : ranges) {
        lo = std::min(lo, a);
        size += b - a;
    }
    return {ranges.empty() ? 0 : lo, size};
}

} // namespace

llvm::Expected<std::unique_ptr<LazyEngine>>
LazyEngine::create(std::unique_ptr<mlir::MLIRContext> context,
                   mlir::OwningOpRef<mlir::ModuleOp> frozen, UnitPlan plan,
                   ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
                   LazyEngineOptions options) {
    if (gRunning.load())
        return llvm::make_error<LoweringError>(LoweringStage::Symbols,
                                               "another JIT program is running in this process");
    // Compile threads clone and translate units from this one context at the
    // same time (review finding F8): that needs its multithreading on, and
    // every dialect loaded before the threads start (loading one is not
    // thread-safe).
    if (!context->isMultithreadingEnabled())
        return llvm::make_error<LoweringError>(
            LoweringStage::Symbols, "the JIT needs an MLIR context with multithreading enabled");
    context->loadAllAvailableDialects();
    if (!context->getLoadedDialect<mlir::LLVM::LLVMDialect>())
        return llvm::make_error<LoweringError>(LoweringStage::Symbols,
                                               "the JIT's MLIR context has no LLVM dialect");
    std::unique_ptr<LazyEngine> e(new LazyEngine());
    e->context_ = std::move(context);
    e->module_ = std::move(frozen);
    e->plan_ = std::move(plan);
    e->lowering_ = lowering;
    e->options_ = std::move(options);
    e->jit_ = std::move(jit);

    SplitFactsParams fp = splitFactsParamsForLevel(lowering.optLevel);
    auto facts = buildSplitFacts(*e->module_, fp.imports, fp.leafMaxOps, fp.soloThreshold);
    if (!facts)
        return llvm::make_error<LoweringError>(LoweringStage::Plan,
                                               llvm::toString(facts.takeError()));
    e->facts_ = std::move(*facts);
    installUnitDiagnosticRouting(*e->context_);

    for (const IndexedFunction &f : e->plan_.index.functions) {
        e->programNames_.insert(f.name);
        e->programNames_.insert(f.mlirName);
    }
    for (auto g : e->module_->getOps<mlir::LLVM::GlobalOp>())
        e->programNames_.insert(g.getSymName());
    uint64_t ops = 0;
    for (const Unit &u : e->plan_.units) {
        ops += u.ops;
        e->pinnedUnits_ += u.pinned ? 1 : 0;
    }

    const uint32_t units = (uint32_t)e->plan_.units.size();
    e->requests_ = std::make_unique<Request[]>(units + 1);
    const int64_t epoch = e->options_.epochMonotonicNs ? (int64_t)e->options_.epochMonotonicNs
                                                       : monotonicNs();
    if (const char *prefix = std::getenv("ECO_RUN_UNIT_LOG"); prefix && *prefix) {
        e->log_ = UnitLog::open(prefix, epoch);
        if (!e->log_)
            return llvm::make_error<LoweringError>(LoweringStage::Symbols,
                                                   std::string("cannot write the unit log ") +
                                                       prefix);
    }
    e->held_.resize(units + 1);
    LazyEngine *self = e.get();
    const unsigned threads = effectiveJitThreads(e->options_.threads, availableCpuCount());
    SpeculationOptions spec;
    spec.policy = e->options_.speculate;
    spec.speculativeThreads = speculativeThreadCount(threads, !e->options_.eager, spec.policy);
    if (spec.speculativeThreads == 0)
        spec.policy = SpeculatePolicy::Off;
    e->options_.speculate = spec.policy;
    spec.heldBytes = e->options_.speculationHeldBytes ? e->options_.speculationHeldBytes
                                                      : kDefaultSpeculationHeldBytes;
    // Memory admission (Design 7). The scheduler calls `admit` under its
    // mutex, so it reads only a cached value; speculative threads refresh it,
    // at most every 100 ms, without the mutex (the files are read outside any
    // lock the mutator or thread 0 waits for, 06 review S6).
    struct Reading {
        std::atomic<uint64_t> bytes{0};
        std::atomic<int64_t> atNs{0};   // monotonicNs() of the last reading
        std::mutex refreshing;          // one reader of the files at a time
    };
    auto reading = std::make_shared<Reading>();
    if (spec.policy != SpeculatePolicy::Off) {
        reading->bytes.store(availableMemoryBytes());
        reading->atNs.store(monotonicNs());
    }
    spec.admit = [reading](unsigned running) {
        const uint64_t need = kSpeculationMemoryFloor + (uint64_t)(running + 1) * kSpeculativeJobBytes;
        return reading->bytes.load(std::memory_order_relaxed) >= need;
    };
    spec.refreshAdmission = [reading]() {
        if (monotonicNs() - reading->atNs.load(std::memory_order_relaxed) < 100'000'000)
            return;
        std::unique_lock<std::mutex> lock(reading->refreshing, std::try_to_lock);
        if (!lock.owns_lock())
            return;   // another thread is reading
        reading->bytes.store(availableMemoryBytes(), std::memory_order_relaxed);
        reading->atNs.store(monotonicNs(), std::memory_order_relaxed);
    };
    // Bounded speculation: within reach of first calls, and quiet once the
    // program stops reaching new code.
    spec.reach = kSpeculationReach;
    spec.quiet = kSpeculationQuiet;
    spec.quietPercent = kSpeculationQuietPercent;
    // Each speculative thread lowers its priority once, before any speculative
    // work (the reference graph build included): it never takes other work
    // again (Design 6).
    spec.enterSpeculativeRole = [] { setSpeculativePriority(); };
    // Policy Refs: the reference graphs, built on speculative thread 1 after
    // main (read the split facts and the plan only), with closure-wrapper
    // units transparent: the first step from a called unit follows every
    // reference, later steps direct calls only. The unit log's `refs` keep the
    // full graph.
    spec.buildRefs = [self](const std::atomic<bool> &cancel) {
        return buildSpeculationRefs(*self->facts_, self->plan_, &cancel);
    };
    spec.buildDeepRefs = [self](const std::atomic<bool> &cancel) {
        return buildSpeculationRefs(*self->facts_, self->plan_, &cancel, kSpeculationDeepEdgeKinds);
    };
    e->scheduler_ = std::make_unique<UnitScheduler>(
        units + 1, threads, kCompileThreadStackBytes, e->options_.compileThreadHooks,
        [self](uint32_t u, uint32_t requester, LowerReason why, const std::atomic<bool> *cancel) {
            return self->lowerUnit(u, requester, why, cancel);
        },
        [self](uint32_t u, uint32_t requester) { return self->publishUnit(u, requester); },
        std::move(spec));
    e->scheduler_->setPlanTotals(e->plan_.index.functions.size(), units, ops);
    return std::move(e);
}

LazyEngine::~LazyEngine() {
    if (scheduler_)
        scheduler_->finishForExit();
    {
        // Stop being the running engine before anything is freed, so the
        // before-exit hook cannot reach this one any more; this waits while
        // the hook uses it.
        std::lock_guard<std::mutex> lock(gRunningMutex);
        LazyEngine *self = this;
        if (gRunning.compare_exchange_strong(self, nullptr)) {
            eco_set_before_exit_hook(nullptr);
            setResolveTarget(nullptr);
        }
    }
    scheduler_.reset();
    // No program runs and no stub can be called any more (the compile threads are joined and the resolve target
    // is cleared), and the slab is still mapped: JitCode's contract (2) and (3) (HEAP_101).
    for (uint64_t id : jitCodeIds_)
        Elm::StackUnwind::JitCode::remove(id);
    jitCodeIds_.clear();
    stubs_.reset();
    jit_.reset();
    log_.reset();
}

LazyEngine *LazyEngine::running() { return gRunning.load(); }

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> LazyEngine::buildUnitModule(uint32_t unit) {
    return buildUnitModuleFor(*module_, *facts_, plan_, unit);
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
LazyEngine::buildDataUnitModule(unsigned maxGlobalsPerObject, unsigned part,
                                uint64_t *definitions) {
    return buildDataUnitModuleFor(*module_, *facts_, maxGlobalsPerObject, part, definitions);
}

unsigned LazyEngine::speculativeThreads() const { return scheduler_->totals().specThreads; }

void LazyEngine::seedSpeculation(std::span<const uint32_t> units) {
    scheduler_->seedSpeculation(units);
}

namespace {

const char *cacheColumn(uint8_t v) { return v == 1 ? "hit" : v == 2 ? "miss" : "none"; }

// The symbol name an object gives a global named `name`.
std::string objectSymbolName(llvm::StringRef name) {
#if defined(__APPLE__)
    return "_" + name.str();
#else
    return name.str();
#endif
}

// The pre-link check of a cached object (plans/eco-run-jit-13-warm-start-cache.md, Design 8):
// the facts name the unit's bodies (none for the data unit), and the object parses and defines
// every body, and for the data unit every non-local global its module defines. Catches an entry
// that is a valid object of another unit, which only a key bug could produce.
llvm::Error preLinkCheck(const LoweredUnit &l, bool isData, const UnitRequest &request,
                         mlir::ModuleOp module) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(why);
    };
    std::vector<std::string> want;
    if (isData) {
        if (!l.bodies.empty())
            return bad("the data unit's facts name bodies");
        for (auto g : module.getOps<mlir::LLVM::GlobalOp>()) {
            if (!g.getValue() && g.getInitializerRegion().empty())
                continue;   // a declaration
            const mlir::LLVM::Linkage k = g.getLinkage();
            if (k == mlir::LLVM::Linkage::Private || k == mlir::LLVM::Linkage::Internal ||
                k == mlir::LLVM::Linkage::AvailableExternally)
                continue;
            want.push_back(g.getSymName().str());
        }
    } else {
        if (l.bodies.size() != request.owned.size())
            return bad("the facts name " + llvm::Twine(l.bodies.size()) + " bodies for " +
                       llvm::Twine(request.owned.size()) + " members");
        for (size_t k = 0; k < request.owned.size(); ++k)
            if (l.bodies[k] != "__eco_body." + request.owned[k])
                return bad("the facts name " + l.bodies[k] + " for member " + request.owned[k]);
        want = l.bodies;
    }
    auto obj = llvm::object::ObjectFile::createObjectFile(l.object->getMemBufferRef());
    if (!obj)
        return bad("the object does not parse: " + llvm::toString(obj.takeError()));
    llvm::StringSet<> defined;
    for (const llvm::object::SymbolRef &sym : (*obj)->symbols()) {
        llvm::Expected<uint32_t> flags = sym.getFlags();
        if (!flags) {
            llvm::consumeError(flags.takeError());
            continue;
        }
        if ((*flags & llvm::object::SymbolRef::SF_Undefined) ||
            !(*flags & llvm::object::SymbolRef::SF_Global))
            continue;
        llvm::Expected<llvm::StringRef> name = sym.getName();
        if (!name) {
            llvm::consumeError(name.takeError());
            continue;
        }
        defined.insert(*name);
    }
    for (const std::string &n : want)
        if (!defined.contains(objectSymbolName(n)))
            return bad("no symbol " + n);
    return llvm::Error::success();
}

} // namespace

bool LazyEngine::cacheLookup(uint32_t unit, mlir::ModuleOp module, const UnitRequest &request,
                             bool lookup, HeldCacheEntry &entry, LoweredUnit &out) {
    UnitObjectCache &cache = *options_.unitCache;
    const bool isData = unit == dataUnitId();
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const Digest content = unitContentDigest(module);
    std::string lines;
    appendUnitRequestKey(request, lines);
    entry.key = cache.key(isData ? CachedKind::DataUnit : CachedKind::CodeUnit,
                          isData ? llvm::StringRef(request.moduleName) : llvm::StringRef(headName(unit)),
                          currentLoweringReason(), content, lines);
    entry.key.objectName = request.moduleName;
    const auto t1 = Clock::now();
    std::optional<CachedUnit> hit;
    if (lookup)
        hit = cache.lookup(entry.key);
    const auto t2 = Clock::now();
    bool ok = false;
    if (hit) {
        LoweredUnit l;
        l.object = std::move(hit->object);
        llvm::Error err = decodeUnitFacts(hit->facts, l);
        if (!err)
            err = preLinkCheck(l, isData, request, module);
        if (err) {
            cache.loadFailed(entry.key, oneLine(llvm::toString(std::move(err))));
        } else {
            entry.hit = true;
            out = std::move(l);
            ok = true;
        }
    }
    const auto t3 = Clock::now();
    if (options_.stats) {
        const char *suffix = isData ? " (data)" : "";
        options_.stats->record(std::string("  cache digest") + suffix, t1 - t0);
        if (lookup)
            options_.stats->record(std::string("  cache lookup") + suffix, t2 - t1);
        if (hit)
            options_.stats->record(std::string("  cache check") + suffix, t3 - t2);
        options_.stats->record("JIT link + load", t3 - t0);
    }
    return ok;
}

llvm::Expected<HeldUnit> LazyEngine::produceHeld(uint32_t unit, const std::atomic<bool> *cancel) {
    return produce(unit, cancel, options_.unitCache ? CacheUse::Lookup : CacheUse::None);
}

llvm::Expected<HeldUnit> LazyEngine::produce(uint32_t unit, const std::atomic<bool> *cancel,
                                             CacheUse use) {
    auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled())
        return llvm::make_error<LoweringCancelled>();
    if (unit == dataUnitId() && lowering_.dataSliceGlobals > 0)
        return produceDataSlices(cancel, use);
    auto m = unit == dataUnitId() ? buildDataUnitModule() : buildUnitModule(unit);
    if (!m)
        return m.takeError();
    if (cancelled()) {
        m->release()->erase();
        return llvm::make_error<LoweringCancelled>();
    }
    const UnitRequest req = request(unit);
    HeldUnit held;
    HeldCacheEntry entry;
    // The module digested is the module lowered (13 Design 1).
    const bool hit = use != CacheUse::None &&
                     cacheLookup(unit, **m, req, use == CacheUse::Lookup, entry, held.lowered);
    if (!hit) {
        auto lowered = lowerUnitModule(**m, req, options_.stats, cancel);
        if (!lowered) {
            m->release()->erase();
            return lowered.takeError();
        }
        held.lowered = std::move(*lowered);
    }
    m->release()->erase();   // the unit's MLIR is not needed any more
    if (use != CacheUse::None)
        held.cached.push_back(std::move(entry));
    requests_[unit].cache.store(use == CacheUse::None ? 0 : hit ? 1 : 2, std::memory_order_relaxed);
    held.bytes = held.lowered.object->getBufferSize() + held.lowered.diagnostics.size();
    for (const std::string &n : held.lowered.bodies)
        held.bytes += n.size();
    for (const std::string &n : held.lowered.externalNames)
        held.bytes += n.size();
    return std::move(held);
}

llvm::Expected<HeldUnit> LazyEngine::produceDataSlices(const std::atomic<bool> *cancel,
                                                       CacheUse use) {
    // The data unit in slices of at most `dataSliceGlobals` global definitions,
    // in module order (buildDataUnitModuleFor), each lowered as an object of its
    // own: slice 0 is the held unit's object, the others its `moreObjects`.
    // The number of slices comes from the definitions the slicer indexes (of
    // its clone, 11 review L9), known once slice 0 is built. With a cache each
    // slice is an entry of its own (kind data, object name `eco-data.<k>`).
    const unsigned n = lowering_.dataSliceGlobals;
    unsigned slices = 1;
    bool allHit = true;
    HeldUnit held;
    for (unsigned part = 0; part < slices; ++part) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return llvm::make_error<LoweringCancelled>();
        uint64_t defined = 0;
        auto m = buildDataUnitModule(n, part, part == 0 ? &defined : nullptr);
        if (!m)
            return m.takeError();
        if (part == 0)
            slices = (unsigned)std::max<uint64_t>(1, (defined + n - 1) / n);
        UnitRequest r = request(dataUnitId());
        r.moduleName += "." + std::to_string(part);
        LoweredUnit slice;
        HeldCacheEntry entry;
        const bool hit = use != CacheUse::None &&
                         cacheLookup(dataUnitId(), **m, r, use == CacheUse::Lookup, entry, slice);
        if (!hit) {
            auto lowered = lowerUnitModule(**m, r, options_.stats, cancel);
            if (!lowered) {
                m->release()->erase();
                return lowered.takeError();
            }
            slice = std::move(*lowered);
            if (use != CacheUse::None)
                entry.facts = encodeUnitFacts(slice);   // before the slices' facts are merged
        }
        allHit &= hit;
        m->release()->erase();
        if (use != CacheUse::None)
            held.cached.push_back(std::move(entry));
        held.bytes += slice.object->getBufferSize() + slice.diagnostics.size();
        if (part == 0) {
            held.lowered = std::move(slice);
            continue;
        }
        held.lowered.moreObjects.push_back(std::move(slice.object));
        held.lowered.diagnostics += slice.diagnostics;
        held.lowered.externalNames.insert(held.lowered.externalNames.end(),
                                          slice.externalNames.begin(), slice.externalNames.end());
    }
    for (const std::string &name : held.lowered.externalNames)
        held.bytes += name.size();
    requests_[dataUnitId()].cache.store(use == CacheUse::None ? 0 : allHit ? 1 : 2,
                                        std::memory_order_relaxed);
    return std::move(held);
}

namespace {

// The copies of a held unit's missed objects for the cache's writer, taken just before the link
// consumes them (13 Design 1): one per entry, empty for a hit.
std::vector<std::optional<CachedUnit>> storeCopies(const LoweredUnit &lowered,
                                                   const std::vector<HeldCacheEntry> &entries) {
    std::vector<std::optional<CachedUnit>> copies(entries.size());
    for (size_t k = 0; k < entries.size(); ++k) {
        if (entries[k].hit)
            continue;
        const llvm::MemoryBuffer *obj =
            k == 0 ? lowered.object.get()
                   : (k - 1 < lowered.moreObjects.size() ? lowered.moreObjects[k - 1].get() : nullptr);
        if (!obj)
            continue;
        CachedUnit c;
        c.object = llvm::MemoryBuffer::getMemBufferCopy(obj->getBuffer(), obj->getBufferIdentifier());
        c.facts = entries[k].facts.empty() ? encodeUnitFacts(lowered) : entries[k].facts;
        copies[k] = std::move(c);
    }
    return copies;
}

// Whether `text` names the object `name` as a whole word (so `eco-data.1` is
// not found in `eco-data.10`).
bool namesObject(llvm::StringRef text, llvm::StringRef name) {
    if (name.empty())
        return false;
    auto part = [](char c) { return llvm::isAlnum(c) || c == '_' || c == '.' || c == '-'; };
    for (size_t at = text.find(name); at != llvm::StringRef::npos; at = text.find(name, at + 1)) {
        const size_t end = at + name.size();
        if ((at == 0 || !part(text[at - 1])) && (end >= text.size() || !part(text[end])))
            return true;
    }
    return false;
}

// The cache entries a failed link of a unit's objects implicates (13 review
// K6): none when the slab is full (no object caused it); else, when the error
// names any of the unit's objects, the hits among those (none when it names
// only fresh ones); else every hit of the unit.
std::vector<size_t> implicatedHits(llvm::StringRef error,
                                   const std::vector<HeldCacheEntry> &entries) {
    std::vector<size_t> hits, namedHits;
    if (error.contains(CodeSlab::kExhaustedPrefix))
        return hits;
    bool namesAny = false;
    for (size_t k = 0; k < entries.size(); ++k) {
        const bool named = namesObject(error, entries[k].key.objectName);
        namesAny |= named;
        if (!entries[k].hit)
            continue;
        hits.push_back(k);
        if (named)
            namedHits.push_back(k);
    }
    return namesAny ? namedHits : hits;
}

} // namespace

llvm::Error LazyEngine::publishHeld(uint32_t unit, HeldUnit held) {
    if (!held.lowered.diagnostics.empty()) {
        std::fwrite(held.lowered.diagnostics.data(), 1, held.lowered.diagnostics.size(), stderr);
        std::fflush(stderr);
    }
    UnitObjectCache *cache = options_.unitCache;
    if (!cache || held.cached.empty())
        return linkAndPublish(unit, std::move(held.lowered));
    std::vector<HeldCacheEntry> entries = std::move(held.cached);
    std::vector<std::optional<CachedUnit>> copies = storeCopies(held.lowered, entries);
    const bool anyHit =
        std::any_of(entries.begin(), entries.end(), [](const HeldCacheEntry &e) { return e.hit; });
    llvm::Error err = linkAndPublish(unit, std::move(held.lowered));
    if (err && anyHit) {
        // A link with a cached object failed (13 Design 8). The entries the error implicates
        // (13 review K6: none for a full slab) are deleted unless a fresh lowering then fails the
        // same way, which shows the cached objects were not the cause. A link that left no trace
        // is retried with a fresh lowering on this thread (M33g); any other failure would recur
        // with a fresh object and takes 05's path at once.
        const bool relink = err.isA<LinkLeftNoTrace>();
        const std::string text = llvm::toString(std::move(err));
        const std::vector<size_t> implicated = implicatedHits(text, entries);
        auto purge = [&](const std::vector<HeldCacheEntry> &cached) {
            for (size_t k : implicated)
                cache->loadFailed(cached[k].key, oneLine(text));
        };
        requests_[unit].cache.store(2, std::memory_order_relaxed);
        if (!relink) {
            purge(entries);
            return llvm::createStringError(std::errc::invalid_argument, "%s", text.c_str());
        }
        auto fresh = produce(unit, nullptr, CacheUse::KeyOnly);
        if (!fresh) {
            purge(entries);
            return fresh.takeError();
        }
        if (!fresh->lowered.diagnostics.empty()) {
            std::fwrite(fresh->lowered.diagnostics.data(), 1, fresh->lowered.diagnostics.size(),
                        stderr);
            std::fflush(stderr);
        }
        std::vector<HeldCacheEntry> cached = std::move(entries);
        entries = std::move(fresh->cached);
        copies = storeCopies(fresh->lowered, entries);
        err = linkAndPublish(unit, std::move(fresh->lowered));
        if (err) {
            const bool noTrace = err.isA<LinkLeftNoTrace>();
            std::string again = llvm::toString(std::move(err));
            if (again != text)
                purge(cached);
            if (noTrace)
                return llvm::make_error<LinkLeftNoTrace>(std::move(again));
            return llvm::createStringError(std::errc::invalid_argument, "%s", again.c_str());
        }
        purge(cached);
    }
    if (err)
        return err;
    // Committed only after the unit linked and was published (JITC_003).
    const LowerReason why = currentLoweringReason();
    for (size_t k = 0; k < entries.size(); ++k)
        cache->linked(entries[k].key, why, std::move(copies[k]));
    return llvm::Error::success();
}

UnitRequest LazyEngine::request(uint32_t unit) const {
    if (unit == dataUnitId())
        return dataUnitRequest(lowering_);
    return unitRequestFor(plan_, unit, lowering_);
}

uint64_t LazyEngine::address(llvm::StringRef n) const {
    auto it = plan_.index.byName.find(n);
    if (it == plan_.index.byName.end() || !stubs_)
        return 0;
    return stubs_->stubAddress(it->second);
}

llvm::Error LazyEngine::start() {
#if ECO_FP_WALK
    // HEAP_101: where the frame-record walk is built, a JIT host steps host frames with the private libunwind copy,
    // whose FDE cache never holds the JIT's FDEs. A host that lacks it (built without eco::private_unwind, or whose
    // weak ecopu_* references bind where the copy is not visible) would fall back to the public copy and scan every
    // JIT FDE at each host frame of each collection: correct but the cost HEAP_101 removes, with no sign. Refuse it.
    if (!Elm::StackUnwind::privateUnwinderLinked())
        return llvm::make_error<LoweringError>(
            LoweringStage::Symbols,
            "this JIT host does not link the private libunwind copy (eco::private_unwind, "
            "cmake/EcoPrivateUnwind.cmake) that the GC stack walk over JIT frames needs (HEAP_101)");
#endif
    const uint32_t units = (uint32_t)plan_.units.size();
    const auto &fns = plan_.index.functions;
    const int64_t tid = currentTid();

    if (log_) {
        const std::string hash = planHash(plan_);
        log_->text(UnitLog::Functions, "index,name,unit,ops\n");
        for (uint32_t i = 0; i < fns.size(); ++i)
            log_->row(UnitLog::Functions, "%u,%s,%u,%u\n", i, fns[i].name.c_str(), fns[i].unit,
                      fns[i].ops);
        log_->row(UnitLog::Plan,
                  "# eco-run unit plan v1 plan_hash=%s units=%u functions=%zu max_ops=%u\n",
                  hash.c_str(), units, fns.size(), plan_.maxOps);
        log_->text(UnitLog::Plan, "unit,ops,members,refs\n");
        std::vector<std::vector<uint32_t>> refs = buildUnitRefs(*facts_, plan_);
        for (uint32_t u = 0; u < units; ++u) {
            std::string line = std::to_string(u) + "," + std::to_string(plan_.units[u].ops) + ",";
            for (size_t k = 0; k < plan_.units[u].members.size(); ++k)
                line += (k ? " " : "") + std::to_string(plan_.units[u].members[k]);
            line += ",";
            for (size_t k = 0; k < refs[u].size(); ++k)
                line += (k ? " " : "") + std::to_string(refs[u][k]);
            line += "\n";
            log_->text(UnitLog::Plan, line);
        }
        log_->row(UnitLog::Events,
                  "# eco-run unit events v1 epoch_monotonic_ns=%" PRId64
                  " level=%u mode=%s threads=%u plan_hash=%s speculate=%s spec_threads=%u\n",
                  log_->epochNs(), lowering_.optLevel, options_.eager ? "eager" : "lazy",
                  scheduler_->threads(), hash.c_str(), speculatePolicyName(options_.speculate),
                  speculativeThreads());
        log_->text(UnitLog::Events, "unit,trigger,requester_tid,request_s,start_s,lowered_s,"
                                    "published_s,released_s,thread,object_bytes,cache,spec\n");
        log_->text(UnitLog::Code, "function,start,size\n");
        log_->text(UnitLog::Objects,
                   "object,unit,code_start,code_size,data_start,data_size,link_s,sha256\n");
    }

    // 6. The stub block.
    {
        auto stubs = StubBlock::create(jit_->codeSlab(), fns, 0, (uint32_t)fns.size(),
                                       reinterpret_cast<const void *>(&__eco_jit_resolver));
        if (!stubs)
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(stubs.takeError()));
        stubs_ = std::move(*stubs);
        std::vector<std::pair<std::string, uint64_t>> stubSyms, slotSyms;
        stubSyms.reserve(fns.size());
        slotSyms.reserve(fns.size());
        for (uint32_t i = 0; i < fns.size(); ++i) {
            stubSyms.push_back({fns[i].name, stubs_->stubAddress(i)});
            slotSyms.push_back({"__eco_slot." + fns[i].name, stubs_->slotAddress(i)});
        }
        if (llvm::Error err = jit_->defineAbsolute(stubSyms, /*callable=*/true))
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(std::move(err)));
        if (llvm::Error err = jit_->defineAbsolute(slotSyms, /*callable=*/false))
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(std::move(err)));
        JitObject stubObject = stubs_->describe(fns);
        jit_->announceObject(stubObject);

        // HEAP_101: what a pc is, for the GC stack walk: the slab (every unit), the stub block's code (stubs and lazy
        // entries, which have no frame) and the resolver (whose frame never meets a collection, HEAP_102). Here, on
        // the loading thread before any program runs and before any unit is linked (JitCode's contract (1), (3));
        // ~LazyEngine removes them. Units published later lie inside the slab and add no range.
        {
            namespace JitCode = Elm::StackUnwind::JitCode;
            const auto [slabLo, slabHi] = jit_->codeSlabRange();
            jitCodeIds_.push_back(JitCode::add(slabLo, slabHi, JitCode::Kind::Code));
            const auto [stubLo, stubHi] = stubs_->codeRange();
            jitCodeIds_.push_back(JitCode::add(stubLo, stubHi, JitCode::Kind::Stubs));
#if defined(__x86_64__) && defined(__ELF__)
            // The resolver written for lazy use (M33c); elsewhere no resolver frame can exist.
            jitCodeIds_.push_back(JitCode::add(reinterpret_cast<uintptr_t>(&__eco_jit_resolver),
                                               reinterpret_cast<uintptr_t>(&__eco_jit_resolver_end),
                                               JitCode::Kind::Resolver));
#endif
        }
        if (log_) {
            auto [cs, ce] = stubs_->codeRange();
            log_->row(UnitLog::Code, "-2,%" PRIx64 ",%" PRIu64 "\n", cs, ce - cs);
            auto [ds, dsize] = span(stubObject.data);
            log_->row(UnitLog::Objects, "stub,-2,%" PRIx64 ",%" PRIu64 ",%" PRIx64 ",%" PRIu64 ",%.6f,\n",
                      cs, ce - cs, ds, dsize, log_->seconds(monotonicNs()));
        }
    }
    LazyEngine *expected = nullptr;
    if (!gRunning.compare_exchange_strong(expected, this) || !setResolveTarget(this)) {
        gRunning.compare_exchange_strong(expected = this, nullptr);
        return llvm::make_error<LoweringError>(LoweringStage::Symbols,
                                               "another JIT program is running in this process");
    }
    // Every exit through std::exit stops the compile threads first (Design 9).
    eco_set_before_exit_hook(&stopEngineBeforeExit);

    // 7. The data unit first: units reference its globals by PC32.
    {
        const uint32_t d = dataUnitId();
        requests_[d].requestNs = monotonicNs();
        requests_[d].tid = tid;
        uint32_t one[] = {d};
        if (!scheduler_->runAll(one)) {
            std::lock_guard<std::mutex> lock(startErrorMutex_);
            return llvm::make_error<LoweringError>(startErrorStage_, startError_);
        }
    }
    // Then the start-up and pinned units (every unit in eager mode), in
    // parallel on the compile threads.
    std::vector<uint32_t> before;
    if (options_.eager) {
        for (uint32_t u = 0; u < units; ++u)
            before.push_back(u);
    } else {
        std::vector<char> want(units, 0);
        for (const char *root : {"__eco_init_globals", "eco_main"})
            if (auto it = plan_.index.byName.find(root); it != plan_.index.byName.end())
                want[fns[it->second].unit] = 1;
        for (uint32_t u = 0; u < units; ++u)
            if (want[u] || plan_.units[u].pinned)
                before.push_back(u);
    }
    const int64_t now = monotonicNs();
    for (uint32_t u : before) {
        requests_[u].requestNs = now;
        requests_[u].tid = tid;
    }
    if (options_.verbose && pinnedUnits_ > 0)
        std::fprintf(stderr, "%spinned units: %u\n", options_.fatalPrefix.c_str(), pinnedUnits_);
    if (!scheduler_->runAll(before)) {
        std::lock_guard<std::mutex> lock(startErrorMutex_);
        return llvm::make_error<LoweringError>(startErrorStage_, startError_);
    }
    loaded_ = true;
    return llvm::Error::success();
}

const std::string &LazyEngine::requesterName(uint32_t unit, uint32_t requester) const {
    static const std::string dataUnitName = "<data unit>";
    if (requester != kNoRequester && requester < plan_.index.functions.size())
        return plan_.index.functions[requester].name;
    if (unit == dataUnitId())
        return dataUnitName;
    return plan_.index.functions[plan_.units[unit].members[0]].name;
}

const char *LazyEngine::headName(uint32_t unit) const {
    return unit == dataUnitId() ? "<data unit>"
                                : plan_.index.functions[plan_.units[unit].members[0]].name.c_str();
}

void LazyEngine::logSpecRow(uint32_t unit, const char *outcome, uint64_t objectBytes) {
    if (!log_)
        return;
    const Request &r = requests_[unit];
    const int64_t lowered = r.loweredNs.load(std::memory_order_relaxed);
    char loweredText[32] = "";
    if (lowered)
        std::snprintf(loweredText, sizeof loweredText, "%.6f", log_->seconds(lowered));
    // A speculative job starts as soon as its thread takes it: request_s is
    // start_s.
    const double start = log_->seconds(r.startNs.load(std::memory_order_relaxed));
    log_->row(UnitLog::Events, "%u,spec,,%.6f,%.6f,%s,,,%d,%" PRIu64 ",%s,%s\n", unit, start,
              start, loweredText, UnitScheduler::currentThreadNumber(), objectBytes,
              cacheColumn(r.cache.load(std::memory_order_relaxed)), outcome);
}

LowerOutcome LazyEngine::lowerUnit(uint32_t unit, uint32_t requester, LowerReason why,
                                   const std::atomic<bool> *cancel) {
    const bool speculative = why == LowerReason::Speculative;
    if (!speculative)
        why = requester != kNoRequester ? LowerReason::Demand
              : options_.eager          ? LowerReason::Eager
                                        : LowerReason::Start;
    Request &r = requests_[unit];
    if (speculative)
        r.loweredNs.store(0, std::memory_order_relaxed);
    setOnCompileThread(true);
    tlLoweringFunction = requesterName(unit, requester);
    tlLoweringReason = why;
    tlInUnit = true;
    if (options_.compileThreadHooks.unitBegins)
        options_.compileThreadHooks.unitBegins(headName(unit));
    const int64_t startNs = monotonicNs();
    r.startNs.store(startNs, std::memory_order_relaxed);
    auto finish = [&](LowerOutcome outcome) {
        // A lowered demand unit stays "in the unit" until it is published.
        if (speculative || outcome.result != LowerResult::Lowered) {
            if (options_.compileThreadHooks.unitEnds)
                options_.compileThreadHooks.unitEnds();
            tlInUnit = false;
            tlLoweringFunction = llvm::StringRef();
            tlLoweringReason = LowerReason::Start;
            setOnCompileThread(false);
        }
        return outcome;
    };
    auto held = produceHeld(unit, cancel);
    const int64_t loweredNs = monotonicNs();
    if (!held) {
        llvm::Error err = held.takeError();
        if (err.isA<LoweringCancelled>()) {
            llvm::consumeError(std::move(err));
            logSpecRow(unit, "cancelled", 0);
            return finish({LowerResult::Cancelled, 0});
        }
        if (speculative) {
            // Never reported: the unit is lowered again on its first call.
            llvm::consumeError(std::move(err));
            r.loweredNs.store(loweredNs, std::memory_order_relaxed);
            logSpecRow(unit, "failed", 0);
            return finish({LowerResult::Failed, 0});
        }
        reportFailure(unit, requester, LoweringStage::Backend, llvm::toString(std::move(err)));
        return finish({LowerResult::Failed, 0});
    }
    r.loweredNs.store(loweredNs, std::memory_order_relaxed);
    uint64_t objectBytes = held->lowered.object->getBufferSize();
    for (const auto &more : held->lowered.moreObjects)
        objectBytes += more->getBufferSize();
    r.objectBytes.store(objectBytes, std::memory_order_relaxed);
    const uint64_t bytes = held->bytes;
    held_[unit] = std::move(*held);
    if (speculative)
        logSpecRow(unit, "held", objectBytes);
    return finish({LowerResult::Lowered, bytes});
}

bool LazyEngine::publishUnit(uint32_t unit, uint32_t requester) {
    const bool isData = unit == dataUnitId();
    if (!tlInUnit) {
        // A held unit: its own unit of work on this thread.
        setOnCompileThread(true);
        tlLoweringFunction = requesterName(unit, requester);
        tlLoweringReason = LowerReason::Demand;
        tlInUnit = true;
        if (options_.compileThreadHooks.unitBegins)
            options_.compileThreadHooks.unitBegins(headName(unit));
    }
    const int64_t publishStartNs = monotonicNs();
    std::string error;
    if (!held_[unit]) {
        error = "no lowered object to publish";
    } else {
        HeldUnit held = std::move(*held_[unit]);
        held_[unit].reset();
        if (llvm::Error err = publishHeld(unit, std::move(held)))
            error = llvm::toString(std::move(err));
    }
    const bool ok = error.empty();
    const int64_t publishedNs = monotonicNs();
    // The tail (05 Design 9 step 9): everything of the unit is recorded before
    // the scheduler marks it Published and releases the mutator.
    if (ok && !isData) {
        const Request &r = requests_[unit];
        const int64_t startNs = r.startNs.load(std::memory_order_relaxed);
        const int64_t loweredNs = r.loweredNs.load(std::memory_order_relaxed);
        const Unit &u = plan_.units[unit];
        scheduler_->recordUnit(
            u.members.size(), u.ops,
            std::chrono::nanoseconds((loweredNs - startNs) + (publishedNs - publishStartNs)));
        if (log_) {
            const char *trigger = options_.eager ? "eager" : "start";
            char call[32];
            const char *spec = "none";
            if (requester != kNoRequester) {
                std::snprintf(call, sizeof call, "call:%u", requester);
                trigger = call;
                switch (scheduler_->speculationNote(unit)) {
                case SpeculationNote::None: spec = "none"; break;
                case SpeculationNote::Held: spec = "held"; break;
                case SpeculationNote::Joined: spec = "joined"; break;
                case SpeculationNote::Failed: spec = "failed"; break;
                }
            }
            log_->row(UnitLog::Events,
                      "%u,%s,%" PRId64 ",%.6f,%.6f,%.6f,%.6f,%.6f,%d,%" PRIu64 ",%s,%s\n", unit,
                      trigger, (int64_t)r.tid.load(std::memory_order_relaxed),
                      log_->seconds(r.requestNs.load(std::memory_order_relaxed)),
                      log_->seconds(startNs), log_->seconds(loweredNs), log_->seconds(publishedNs),
                      log_->seconds(monotonicNs()), UnitScheduler::currentThreadNumber(),
                      r.objectBytes.load(std::memory_order_relaxed),
                      cacheColumn(r.cache.load(std::memory_order_relaxed)), spec);
        }
    }
    if (!ok)
        reportFailure(unit, requester, LoweringStage::Link, error);
    if (options_.compileThreadHooks.unitEnds)
        options_.compileThreadHooks.unitEnds();
    tlInUnit = false;
    tlLoweringFunction = llvm::StringRef();
    tlLoweringReason = LowerReason::Start;
    setOnCompileThread(false);
    return ok;
}

void LazyEngine::reportFailure(uint32_t unit, uint32_t requester, LoweringStage stage,
                               const std::string &text) {
    const std::string &function = requesterName(unit, requester);
    if (!loaded_) {
        std::lock_guard<std::mutex> lock(startErrorMutex_);
        if (startError_.empty()) {
            startError_ = "cannot lower or link " + function + ": " + oneLine(text);
            startErrorStage_ = stage;
        }
        return;
    }
    reportFatal(function, oneLine(text));
}

void LazyEngine::reportFatal(const std::string &function, const std::string &line) {
    // One reporter; any other failing thread waits for the end.
    if (gLateReporter.test_and_set())
        blockForever();
    if (options_.lateFailure) {
        options_.lateFailure(function, line);
    } else {
        // The guest's buffered output first: `_Exit` does not flush it.
        std::cout.flush();
        std::fflush(nullptr);
        std::fprintf(stderr, "%scannot lower or link %s: %s\n", options_.fatalPrefix.c_str(),
                     function.c_str(), line.c_str());
    }
    std::cout.flush();
    std::fflush(nullptr);
    std::_Exit(125);
}

llvm::Error LazyEngine::linkAndPublish(uint32_t unit, LoweredUnit lowered) {
    // The packed slab's premise (CodeSlab.h, HEAP_102): no JIT code runs while
    // a unit links, so before start() returned (the loading thread waits) or
    // while the mutator is parked.
    if (loaded_.load() && parked_.load() == 0) {
        std::fprintf(stderr,
                     "%sinternal error: unit %u would be linked while JIT code may run "
                     "(the mutator is not parked, HEAP_102)\n",
                     options_.fatalPrefix.c_str(), unit);
        std::fflush(nullptr);
        std::abort();
    }
    std::lock_guard<std::mutex> lock(linkMutex_);
    const auto t0 = std::chrono::steady_clock::now();
    const bool isData = unit == dataUnitId();
    // The object's hash for the unit log (objects.csv), before the link
    // takes the buffer.
    // Keyed by the object's name, which the linked object carries (the data
    // slices come back in input order, but a slice that defines nothing is
    // not linked: 11 review L7).
    llvm::StringMap<std::string> shas;
    if (log_) {
        shas[lowered.object->getBufferIdentifier()] = objectHash(lowered.object->getBuffer());
        for (const auto &more : lowered.moreObjects)
            shas[more->getBufferIdentifier()] = objectHash(more->getBuffer());
    }
    // 6. 03's per-unit check (names outside the program must be in the
    // table; a unit's slot calls name `__eco_slot.n` of program functions,
    // which the stub block defines) and the GC-leaf ledger, before anything
    // is linked.
    std::vector<std::string> outside;
    // No object references a body it does not define (CGEN_106: every other
    // unit's function is reached through its stub or slot; review finding F4).
    for (const std::string &n : lowered.externalNames)
        if (llvm::StringRef(n).starts_with("__eco_body."))
            return llvm::make_error<LinkLeftNoTrace>(
                "the unit references " + n + ", the body of a function of another unit (CGEN_106)");
    for (const std::string &n : lowered.externalNames)
        if (!programNames_.contains(n) &&
            !(llvm::StringRef(n).starts_with("__eco_slot.") &&
              plan_.index.byName.contains(llvm::StringRef(n).drop_front(11))))
            outside.push_back(n);
    if (llvm::Error err = jit_->checkUnitSymbols(outside))
        return llvm::make_error<LinkLeftNoTrace>(llvm::toString(std::move(err)));
    if (llvm::Error err = ledger_.check(lowered.gcReport))
        return llvm::make_error<LinkLeftNoTrace>(llvm::toString(std::move(err)));
    const auto tLink = std::chrono::steady_clock::now();
    // One object, or the data unit's slices together (JITLink only).
    std::vector<JitObject> linked;
    if (lowered.moreObjects.empty()) {
        auto one = jit_->linkObject(std::move(lowered.object), lowered.bodies);
        if (!one)
            return llvm::make_error<LinkLeftNoTrace>(llvm::toString(one.takeError()));
        linked.push_back(std::move(*one));
    } else {
        std::vector<std::unique_ptr<llvm::MemoryBuffer>> objects;
        objects.push_back(std::move(lowered.object));
        for (auto &more : lowered.moreObjects)
            objects.push_back(std::move(more));
        auto all = jit_->linkDataObjects(std::move(objects));
        if (!all)
            return llvm::make_error<LinkLeftNoTrace>(llvm::toString(all.takeError()));
        linked = std::move(*all);
        if (linked.empty())
            linked.emplace_back();   // the slices defined nothing
    }
    const auto tLinked = std::chrono::steady_clock::now();
    const JitObject *object = &linked[0];
    ledger_.commit(lowered.gcReport);
    // The unit's initialisers, in order, on this compile thread (Design 5):
    // they must not touch the Elm heap; one that reaches a stub fails the run.
    // With inline TLS (CGEN_104) an initialiser that pushed a root range or
    // allocated would use this compile thread's own TLS words, which are null
    // (the 12 review's T7): one more reason for the rule. Today the only
    // initialiser is the call census's registration.
    for (uint64_t p = object->initArray.first; p + 8 <= object->initArray.second; p += 8) {
        auto fn = *reinterpret_cast<void (**)()>(p);
        if (fn)
            fn();
    }
    // The body addresses, from the linked object's symbols.
    std::vector<uint64_t> bodies(lowered.bodies.size(), 0);
    if (!isData) {
        llvm::StringMap<uint64_t> where;
        for (const JitSymbol &s : object->symbols)
            where[s.name] = s.address;
        for (size_t k = 0; k < lowered.bodies.size(); ++k) {
            auto it = where.find(lowered.bodies[k]);
            if (it == where.end() || it->second == 0) {
                // Linked, but a body cannot be found: nothing points into the
                // unit, and it cannot be relinked (its symbols are defined).
                return llvm::createStringError(std::errc::invalid_argument,
                                               "unit %u: no address for %s", unit,
                                               lowered.bodies[k].c_str());
            }
            bodies[k] = it->second;
        }
    }
    // 7. The unit log's code and object rows.
    if (log_) {
        const int64_t now = monotonicNs();
        if (!isData) {
            llvm::StringMap<uint64_t> sizes;
            for (const JitSymbol &s : object->symbols)
                sizes[s.name] = s.size;
            const Unit &u = plan_.units[unit];
            for (size_t k = 0; k < u.members.size(); ++k)
                log_->row(UnitLog::Code, "%u,%" PRIx64 ",%" PRIu64 "\n", u.members[k], bodies[k],
                          sizes.lookup(lowered.bodies[k]));
        }
        for (size_t k = 0; k < linked.size(); ++k) {
            auto [cs, csize] = span(linked[k].code);
            auto [ds, dsize] = span(linked[k].data);
            log_->row(UnitLog::Objects,
                      "%s,%d,%" PRIx64 ",%" PRIu64 ",%" PRIx64 ",%" PRIu64 ",%.6f,%s\n",
                      isData ? "data" : "unit", isData ? -3 : (int)unit, cs, csize, ds, dsize,
                      log_->seconds(now), shas.lookup(linked[k].name).c_str());
        }
    }
    // 8. One release store per slot, in member order.
    if (!isData) {
        const Unit &u = plan_.units[unit];
        for (size_t k = 0; k < u.members.size(); ++k)
            stubs_->publish(u.members[k], bodies[k]);
    }
    if (options_.stats) {
        const auto t1 = std::chrono::steady_clock::now();
        options_.stats->record("JIT link + load", t1 - t0);
        options_.stats->record(jit_->linker() == JITLinkerKind::JITLink ? "  JIT link (JITLink)"
                                                                         : "  JIT link (RuntimeDyld)",
                               tLinked - tLink);
        options_.stats->record("  JIT publish", t1 - tLinked);
    }
    return llvm::Error::success();
}

void *LazyEngine::resolve(uint32_t i) {
    LoweringStats::timelineMark("lazy pause", true);
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t unit = plan_.index.functions[i].unit;
    if (scheduler_->state(unit) != UnitState::Published) {
        // Who asked, for the unit log; the scheduler's queue orders these
        // writes before the compile thread reads them.
        requests_[unit].requestNs = monotonicNs();
        requests_[unit].tid = currentTid();
    }
    {
        MutatorParked parked(*this);
        scheduler_->demand(unit, i);
    }
    scheduler_->recordPause(std::chrono::steady_clock::now() - t0);
    LoweringStats::timelineMark("lazy pause", false);
    serializeInstructionStream();
    return reinterpret_cast<void *>(stubs_->slotValue(i));
}

void LazyEngine::failFromInitialiser(uint32_t i) {
    // An initialiser runs under the link lock, so waiting for another unit
    // would never end, and it cannot return an error: the run ends, before or
    // after main alike.
    const std::string &n = plan_.index.functions[i].name;
    llvm::StringRef requesting = tlLoweringFunction;
    reportFatal(requesting.empty() ? n : requesting.str(),
                "a unit initialiser called " + n + " through its stub");
}

void LazyEngine::markMainStarted() {
    scheduler_->markMainStarted();
    if (log_) {
        const double now = log_->seconds(monotonicNs());
        log_->row(UnitLog::Events, "-1,main,%" PRId64 ",%.6f,,,,%.6f,,,,none\n", currentTid(), now,
                  now);
    }
}

bool LazyEngine::stackMapsComplete() {
    serializeInstructionStream();
    // CGEN_104 decided the TLS offsets on the loading thread; the program thread, which runs every
    // unit, must see its words at the same offsets (the 12 review's T3). Nothing has run JIT code
    // yet, and the lowered units cannot be changed to the call form now: a mismatch ends the run.
    if (const auto &tls = jit_->hostTls()) {
        if (llvm::Error err = checkHostTlsOffsets(*tls)) {
            std::fprintf(stderr, "%sinline TLS: %s on the program thread (CGEN_104)\n",
                         options_.fatalPrefix.c_str(), llvm::toString(std::move(err)).c_str());
            std::fflush(nullptr);
            std::_Exit(125);
        }
    }
    std::string error;
    if (!jit_->stackMap().verifySections(&error)) {
        std::fprintf(stderr, "%sthe JIT's stack maps do not verify: %s\n",
                     options_.fatalPrefix.c_str(), error.c_str());
        return false;
    }
    return true;
}

LazyTotals LazyEngine::totals() const { return scheduler_->totals(); }

SpeculationNote LazyEngine::speculationNote(uint32_t unit) const {
    return scheduler_->speculationNote(unit);
}

void LazyEngine::finishForExit() {
    if (!scheduler_)
        return;
    const int64_t startNs = monotonicNs();
    const ExitWait w = scheduler_->finishForExit();
    if (log_ && w.first && options_.speculate != SpeculatePolicy::Off) {
        const int64_t endNs = startNs + std::chrono::duration_cast<std::chrono::nanoseconds>(w.wait).count();
        log_->row(UnitLog::Events, "-4,exit,%" PRId64 ",%.6f,,,,%.6f,%u,%" PRIu64 ",none,exit\n",
                  currentTid(), log_->seconds(startNs), log_->seconds(endNs), w.jobsWaited,
                  w.heldBytesDropped);
    }
}

void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason)) {
    if (tlLoweringReason != LowerReason::Speculative || !onCompileThread())
        return;
    // Only inside the backend stage: before it (cloning from, or translating
    // out of, the shared MLIR context) the fatal error may have left a shared
    // lock held, and a parked thread holding it would hang the run and its
    // exit; there the run ends as for a demand job (06 review S1).
    if (!inUnitBackendStage())
        return;
    LazyEngine *e = LazyEngine::running();
    if (!e || !e->scheduler_)
        return;
    // Find the unit for the log: the head this thread announced.
    const int number = UnitScheduler::currentThreadNumber();
    if (e->log_) {
        auto it = e->plan_.index.byName.find(tlLoweringFunction);
        if (it != e->plan_.index.byName.end())
            e->log_->row(UnitLog::Events, "%u,spec,,,,,,,%d,0,none,fatal\n",
                         e->plan_.index.functions[it->second].unit, number);
    }
    e->scheduler_->absorbFatalOnThisThread(beforePark, reason);   // never returns on a speculative job
}

namespace {

std::string *gFatalPrefix = nullptr;   // installDefaultFatalHandlers' prefix, leaked

// The default LLVM fatal-error and bad-alloc handler (installDefaultFatalHandlers).
void defaultFatalHandler(void *, const char *reason, bool) {
    absorbSpeculativeFatal(reason);
    std::cout.flush();
    std::fflush(nullptr);
    llvm::StringRef function = currentLoweringFunction();
    if (onCompileThread() && !function.empty())
        std::fprintf(stderr, "%scannot lower or link %.*s: LLVM error: %s\n", gFatalPrefix->c_str(),
                     (int)function.size(), function.data(), reason);
    else
        std::fprintf(stderr, "%sLLVM error: %s\n", gFatalPrefix->c_str(), reason);
    std::fflush(nullptr);
    std::_Exit(125);
}

} // namespace

void installDefaultFatalHandlers(llvm::StringRef prefix) {
    static std::once_flag once;
    std::call_once(once, [&] {
        gFatalPrefix = new std::string(prefix.str());
        llvm::install_fatal_error_handler(&defaultFatalHandler, nullptr);
        llvm::install_bad_alloc_error_handler(&defaultFatalHandler, nullptr);
    });
}

unsigned LazyEngine::compileThreads() const { return scheduler_->threads(); }

} // namespace eco::jit
