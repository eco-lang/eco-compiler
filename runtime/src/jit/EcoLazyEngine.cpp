//===- EcoLazyEngine.cpp - The lazy JIT engine ----------------------------===//

#include "EcoLazyEngine.h"
#include "EcoLoopSwap.h"

#include "EcoJitTls.h"
#include "EcoTiering.h"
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
#include "llvm/Support/Process.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <unordered_map>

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

namespace rp = eco::run::cache;

/**
 * The run profile's state for one run (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md
 * Design 2, 5, 6). Per unit: the key and first publication, written once by the publishing thread
 * before the release store of `ready`; the low-bar vote. The monitor builds snapshots and joins;
 * no lock but `snapMu` (the monitor against a test host's last snapshot).
 */
struct LazyEngine::RunProf {
    struct KeyHash {
        size_t operator()(const rp::ProfileKey &k) const {
            size_t h;
            std::memcpy(&h, k.data(), sizeof h);
            return h;
        }
    };
    using Votes = std::unordered_map<rp::ProfileKey, uint8_t, KeyHash>;   // value: 1 predicted

    rp::RunProfileMode mode = rp::RunProfileMode::Off;
    bool lb = false, sd = false;   // in use (mode On, after Design 13)
    std::string dropped;           // techniques asked for but off, and why
    uint32_t units = 0;
    std::unique_ptr<rp::ProfileKey[]> key;
    std::unique_ptr<std::atomic<uint8_t>[]> ready;      // 1: key, ord and firstNs written
    std::unique_ptr<uint32_t[]> ord;
    std::unique_ptr<int64_t[]> firstNs;                 // hotMonotonicNs of the publication
    std::unique_ptr<std::atomic<uint8_t>[]> predicted;  // 1: the vote predicts it (LB)
    std::atomic<uint32_t> nextOrd{0};
    std::unique_ptr<Votes> votesOwner;
    std::atomic<const Votes *> votes{nullptr};
    // The monitor's (and runProfileFlush's, under snapMu).
    std::mutex snapMu;
    bool joined = false;
    int64_t lastSnapNs = 0;
    size_t lastHot = SIZE_MAX, lastSeen = SIZE_MAX;
    // Totals (any thread reads).
    std::atomic<uint32_t> records{0}, runs{0}, predictedCount{0}, seeded{0}, snapshots{0},
        published{0};
    std::atomic<int64_t> joinNs{0};
};

char LinkLeftNoTrace::ID = 0;

namespace {

thread_local llvm::StringRef tlLoweringFunction;
thread_local LowerReason tlLoweringReason = LowerReason::Start;
// Inside a unit's work on this compile thread: `unitBegins` was called and
// `unitEnds` is still owed (a Demand item lowers and publishes in one go).
thread_local bool tlInUnit = false;
// The site id of the lazy loop entry this compile thread lowers or links
// (HEAP_108), UINT32_MAX otherwise: an absorbed fatal error's log row.
thread_local uint32_t tlLoweringSite = UINT32_MAX;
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
        // `<prefix>.hot.csv` is written only at the end of a run that
        // detected hot units (`writeHot`): one left by an earlier run goes
        // now, so the files of a prefix are always of one run.
        log->hotPath_ = prefix + ".hot.csv";
        std::remove(log->hotPath_.c_str());
        log->prefix_ = prefix;
        std::remove((prefix + ".profile.csv").c_str());   // CGEN_112, likewise
        std::remove((prefix + ".feedback.txt").c_str());  // P3.5, likewise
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
    // Writes `<prefix>.hot.csv` with `s` as its whole content. Returns false
    // after a message on stderr when the file cannot be created.
    // Writes `<prefix>.<name>` (a file written once, at the end of a run)
    // with `s` as its whole content. Returns false after a message on
    // stderr when the file cannot be created.
    bool writeExtra(const std::string &name, const std::string &s) {
        const std::string saved = hotPath_;
        hotPath_ = prefix_ + "." + name;
        const bool ok = writeHot(s);
        hotPath_ = saved;
        return ok;
    }
    bool writeHot(const std::string &s) {
#if defined(_WIN32)
        int fd = _open(hotPath_.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0644);
#else
        int fd = ::open(hotPath_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
#endif
        if (fd < 0) {
            std::fprintf(stderr, "eco JIT: cannot write the unit log %s\n", hotPath_.c_str());
            return false;
        }
        writeFd(fd, s.data(), s.size());
#if defined(_WIN32)
        _close(fd);
#else
        ::close(fd);
#endif
        return true;
    }
    // Seconds since the epoch, for a monotonic time `ns`.
    double seconds(int64_t ns) const { return (double)(ns - epochNs_) / 1e9; }
    int64_t epochNs() const { return epochNs_; }

private:
    UnitLog() = default;
    void writeAll(File file, const char *p, size_t n) { writeFd(fd_[file], p, n); }
    // Writes all `n` bytes at `p` to `fd`: a write a signal interrupted is
    // made again and a short one continued (rows are written on the mutator
    // too, which takes the sample signal, SYS_013). Any other error ends the
    // row there.
    static void writeFd(int fd, const char *p, size_t n) {
        while (n > 0) {
#if defined(_WIN32)
            int w = _write(fd, p, (unsigned)n);
#else
            ssize_t w = ::write(fd, p, n);
            if (w < 0 && errno == EINTR)
                continue;
#endif
            if (w <= 0)
                return;
            p += w;
            n -= (size_t)w;
        }
    }
    int fd_[5] = {-1, -1, -1, -1, -1};
    int64_t epochNs_ = 0;
    std::string hotPath_;
    std::string prefix_;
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

// Returns the lowest start and the highest end of `ranges` ({0, 0} for none):
// what a publication hook is told an object's code is.
std::pair<uint64_t, uint64_t> bounds(const std::vector<std::pair<uint64_t, uint64_t>> &ranges) {
    if (ranges.empty())
        return {0, 0};
    uint64_t lo = UINT64_MAX, hi = 0;
    for (auto [a, b] : ranges) {
        lo = std::min(lo, a);
        hi = std::max(hi, b);
    }
    return {lo, hi};
}

// The slot symbol of a function `f` is `__eco_slot.f` (HEAP_101).
constexpr char kSlotPrefix[] = "__eco_slot.";

// A start-up row of the lowering report (tiering 12, S0), or nothing without a report.
std::unique_ptr<LoweringStats::Scope> startScope(LoweringStats *stats, const char *name) {
    return stats ? std::make_unique<LoweringStats::Scope>(*stats, name)
                 : std::unique_ptr<LoweringStats::Scope>();
}

} // namespace

llvm::Expected<std::unique_ptr<LazyEngine>>
LazyEngine::create(std::unique_ptr<mlir::MLIRContext> context,
                   mlir::OwningOpRef<mlir::ModuleOp> frozen, UnitPlan plan,
                   ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
                   LazyEngineOptions options) {
    // The engine; declared before `beforeFailure`, so that on a failure the
    // engine (which owns the context, module and JIT once they are moved in)
    // is destroyed only after `beforeFailure` ran.
    std::unique_ptr<LazyEngine> e;
    // Tiering 12, B4: runs on every failure, before the engine and the
    // module, context and JIT it was given are destroyed: the loader's
    // background external-name check reads all of them (and, R-B39, runs on
    // the context's thread pool), so it is joined here.
    struct BeforeFailure {
        std::function<void()> fn;
        bool succeeded = false;
        ~BeforeFailure() {
            if (!succeeded && fn)
                fn();
        }
    } beforeFailure{options.beforeCreateFails};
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
    e.reset(new LazyEngine());
    e->context_ = std::move(context);
    e->module_ = std::move(frozen);
    e->plan_ = std::move(plan);
    e->lowering_ = lowering;
    e->options_ = std::move(options);
    e->jit_ = std::move(jit);

    if (!e->module_ && !(e->options_.moduleLoad && e->options_.prebuiltFacts))
        return llvm::make_error<LoweringError>(
            LoweringStage::Plan, "the engine needs a module, or a background load and its facts");
    if (e->options_.prebuiltFacts) {   // tiering 12: loaded from the program cache
        e->facts_ = std::move(e->options_.prebuiltFacts);
    } else {
        auto factsScope = startScope(e->options_.stats, "  start: split facts (base)");
        SplitFactsParams fp = splitFactsParamsForLevel(lowering.optLevel);
        auto facts = buildSplitFacts(*e->module_, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        factsScope.reset();
        if (!facts)
            return llvm::make_error<LoweringError>(LoweringStage::Plan,
                                                   llvm::toString(facts.takeError()));
        e->facts_ = std::move(*facts);
    }
    auto tablesScope = startScope(e->options_.stats, "  start: engine tables");
    installUnitDiagnosticRouting(*e->context_);

    for (const IndexedFunction &f : e->plan_.index.functions) {
        e->programNames_.insert(f.name);
        e->programNames_.insert(f.mlirName);
    }
    // Every global's name, from the facts (the same names as the module's globals: the facts'
    // nodes are its symbols), so no module is needed here (A5).
    forEachSplitFactsGlobal(*e->facts_, [&](llvm::StringRef name) { e->programNames_.insert(name); });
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
    e->hot_.assign(units, 0);
    // The compile threads, the speculative ones among them (S) and the tier
    // threads (k), all known before anything is lowered.
    const unsigned threads = effectiveJitThreads(e->options_.threads, availableCpuCount());
    SpeculationOptions spec;
    // Sync mode tiers inside the first call's pause: every unit published
    // after main is then a demand publication.
    spec.policy = e->options_.tierSync && e->options_.tier == TierPolicy::On
                      ? SpeculatePolicy::Off
                      : e->options_.speculate;
    spec.speculativeThreads = speculativeThreadCount(threads, !e->options_.eager, spec.policy);
    if (spec.speculativeThreads == 0)
        spec.policy = SpeculatePolicy::Off;
    e->options_.speculate = spec.policy;
    // Tier-up (HEAP_106): which units may ever be lowered again, the policy
    // as the load resolved it, and what this engine itself rules out.
    e->tierEligible_.assign(units + 1, 0);
    for (uint32_t u = 0; u < units; ++u)
        if (eco::jit::tierEligible(e->plan_.units[u].ops, e->plan_.units[u].pinned, /*isData=*/false)) {
            e->tierEligible_[u] = 1;
            e->tierEligibleCount_ += 1;
        }
    e->tierZeroAbiStable_.assign(units + 1, 0);
    e->tierLowered_.resize(units + 1);
    e->tierLookupNotes_.resize(units + 1);
    e->tierRecords_ = std::make_unique<TierRecord[]>(units + 1);
    e->tierOn_ = e->options_.tier == TierPolicy::On;
    e->tierOff_ = e->tierOn_ ? TierOff::None
                             : e->options_.tierOff == TierOff::None ? TierOff::Default
                                                                    : e->options_.tierOff;
    unsigned tierK = 0;
    bool tierFallback = false;
    if (e->tierOn_) {
        tierK = tierThreadCount(threads, spec.speculativeThreads, availableCpuCount());
        tierFallback = tierK == 0 && spec.speculativeThreads > 0;
        const TierOff why = e->options_.eager                           ? TierOff::Eager
                            : lowering.optLevel >= kTierUpLevel         ? TierOff::Level
                            : threads < 2 || (tierK == 0 && !tierFallback) ? TierOff::OneThread
                                                                           : TierOff::None;
        if (why != TierOff::None) {
            e->tierOn_ = false;
            e->tierOff_ = why;
            e->options_.tier = TierPolicy::Off;
        }
    }
    if (e->tierOn_) {
        e->tierThreads_ = tierFallback ? 1 : tierK;
        e->options_.coreSync = true;   // the barrier is registered in `start`
        e->hotBody_ = std::make_unique<std::atomic<uint64_t>[]>(e->plan_.index.functions.size());
        for (size_t i = 0; i < e->plan_.index.functions.size(); ++i)
            e->hotBody_[i].store(0, std::memory_order_relaxed);
        // The selection, by unit.
        const TierSelection &sel = e->options_.tierSelect;
        if (sel.kind == TierSelection::Kind::Half) {
            e->tierSelected_.assign(units + 1, 0);
            bool take = true;
            for (uint32_t u = 0; u < units; ++u)
                if (e->tierEligible_[u]) {
                    e->tierSelected_[u] = take ? 1 : 0;
                    take = !take;
                }
        } else if (sel.kind == TierSelection::Kind::Heads) {
            e->tierSelected_.assign(units + 1, 0);
            for (const std::string &head : sel.heads) {
                auto it = e->plan_.index.byName.find(head);
                const uint32_t u =
                    it == e->plan_.index.byName.end() ? units : e->plan_.index.functions[it->second].unit;
                if (u >= units || e->plan_.index.functions[e->plan_.units[u].members[0]].name != head)
                    return llvm::make_error<LoweringError>(
                        LoweringStage::Plan, "the tier selection names " + head +
                                                 ", which is not the head of a unit");
                e->tierSelected_[u] = 1;
            }
        }
    }
    // The counting detector (CGEN_108, test hosts only): which units count,
    // fixed here for the run, so `request(unit)` gives the same answer for
    // every lowering of a unit. Only with tiering on, and only units that may
    // tier. A stop of tiering later (membarrier, facts) leaves them counting.
    if (e->options_.tierHotCalls == 0)
        e->options_.tierHotCalls = kTierHotCalls;
    if (e->tierOn_ && tierDetectCounts(e->options_.tierDetect)) {
        const UnitCounting form = tierDetectCountsLoops(e->options_.tierDetect)
                                      ? UnitCounting::EntriesAndLoops
                                      : UnitCounting::Entries;
        e->counting_.assign(units + 1, (uint8_t)UnitCounting::None);
        for (uint32_t u = 0; u < units; ++u)
            if (e->tierEligible_[u])
                e->counting_[u] = (uint8_t)form;
    }
    // The tier-0 profile (CGEN_112; on by default in eco-run, user ruling
    // U20): which units record, fixed here for the run as the counting form
    // is. Only with tiering on, at base level 0 (at another level partition
    // opt runs before the probes and may rewrite or remove the numbered
    // sites: Design 2), and only units that may tier.
    if (e->tierOn_ && e->options_.tierProfile != UnitProfiling::None && lowering.optLevel == 0) {
        e->profiling_.assign(units + 1, (uint8_t)UnitProfiling::None);
        for (uint32_t u = 0; u < units; ++u)
            if (e->tierEligible_[u])
                e->profiling_[u] = (uint8_t)e->options_.tierProfile;
        e->profileBlocks_ = std::make_unique<std::atomic<uint64_t>[]>(units + 1);
        for (uint32_t u = 0; u <= units; ++u)
            e->profileBlocks_[u].store(0, std::memory_order_relaxed);
        e->profileRecords_.resize(units + 1);
    }
    // The run profile (JitRunProfile, JITC_007): only with the cache and tiering on. LB needs
    // the counting detector; it runs beside the tier-0 profile (Design 13's rule retired by
    // the user's OD11 ruling, 2026-12-21).
    if (e->options_.runProfile == rp::RunProfileMode::Off) {
        e->runProfOff_ = "off";
    } else if (!e->options_.unitCache) {
        e->runProfOff_ = "no cache";
    } else if (!e->tierOn_) {
        e->runProfOff_ = "tiering off";
    } else {
        auto r = std::make_unique<RunProf>();
        r->mode = e->options_.runProfile;
        r->units = units;
        r->key = std::make_unique<rp::ProfileKey[]>(units + 1);
        r->ready = std::make_unique<std::atomic<uint8_t>[]>(units + 1);
        r->ord = std::make_unique<uint32_t[]>(units + 1);
        r->firstNs = std::make_unique<int64_t[]>(units + 1);
        r->predicted = std::make_unique<std::atomic<uint8_t>[]>(units + 1);
        for (uint32_t u = 0; u <= units; ++u) {
            r->ready[u].store(0, std::memory_order_relaxed);
            r->predicted[u].store(0, std::memory_order_relaxed);
        }
        if (r->mode == rp::RunProfileMode::On) {
            const uint8_t use = e->options_.runProfileUse;
            r->lb = (use & rp::kRunProfileLB) != 0;
            r->sd = (use & rp::kRunProfileSD) != 0;
            auto drop = [&](const char *what) {
                r->dropped += r->dropped.empty() ? "" : "; ";
                r->dropped += what;
            };
            if (r->lb && e->counting_.empty()) {
                r->lb = false;
                drop("lb off: no counting detector");
            }
            if (use & rp::kRunProfilePT)
                drop("pt not built");
        }
        e->runProf_ = std::move(r);
    }
    // Loop swapping (CGEN_109, test hosts only): which units' tier-0 objects
    // carry swap sites, fixed here for the run as the counting form is. Only
    // with tiering on, at base level 0 (at another level the optimiser would
    // run over the sites), and only units that may tier.
    if (e->tierOn_ && e->options_.tierSwap != TierSwap::Off && lowering.optLevel == 0) {
        e->swapSites_.assign(units + 1, 0);
        for (uint32_t u = 0; u < units; ++u)
            e->swapSites_[u] = e->tierEligible_[u];
        e->swapFacts_.resize(units + 1);
        e->swapTables_.resize(units + 1);
        // The lazy modes (HEAP_108): each sited unit's site ids, at most
        // kSwapMaxLoops per member (what `planLoopSwaps` can admit).
        if (tierSwapLazy(e->options_.tierSwap)) {
            e->siteBase_.assign(units + 1, 0);
            uint64_t next = 0;
            for (uint32_t u = 0; u < units; ++u) {
                e->siteBase_[u] = (uint32_t)next;
                if (e->swapSites_[u])
                    next += (uint64_t)kSwapMaxLoops * e->plan_.units[u].members.size();
            }
            e->siteBase_[units] = (uint32_t)next;
            e->loopSites_ = (uint32_t)std::min<uint64_t>(next, UINT32_MAX - 1);
            e->loopWait_ = e->options_.tierSwap == TierSwap::LazyOnly;
            e->loopRequestAfter_ = e->options_.tierLoopRequestAfter
                                       ? std::min(e->options_.tierLoopRequestAfter, kTierLoopRequestAfterMax)
                                       : e->loopWait_ ? 1 : kTierLoopRequestAfter;
        }
    }
    // Hot detection (SYS_014). The index's hook is the engine's own and comes
    // first, so it sees every publication `start` makes. This is the one
    // place that names the kind of hot source.
    if (e->tierOn_) {
        HotMonitor::Config mc;
        std::unique_ptr<HotSource> sampler;
        std::unique_ptr<CountSource> counter;
        if (e->counting_.empty() || tierDetectSamples(e->options_.tierDetect)) {
            e->codeIndex_ = std::make_unique<UnitCodeIndex>();
            UnitCodeIndex *index = e->codeIndex_.get();
            e->addPublishHook([index](uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi) {
                index->add(codeLo, codeHi, unit, tier);
            });
            HotSampler::Config sc;
            sc.units = units;
            sc.hotNs = e->options_.tierHotNs;
            sampler = std::make_unique<HotSampler>(*index, sc);
        }
        if (!e->counting_.empty()) {
            // The count source reads the counter page `start` makes. Alone it
            // needs no index, no hook, no signal and no timer.
            CountSource::Config cc;
            cc.counted.assign(e->counting_.begin(), e->counting_.begin() + units);
            cc.hotCalls = e->options_.tierHotCalls;
            cc.loops = tierDetectCountsLoops(e->options_.tierDetect);
            counter = std::make_unique<CountSource>(std::move(cc));
            e->countSource_ = counter.get();
            if (e->options_.tierCountScanNs)
                mc.period = std::chrono::nanoseconds(e->options_.tierCountScanNs);
        }
        if (sampler && counter) {
            // Either detector (`both`, `both-loops`): one source over the two,
            // so the monitor and its one listener call stay as they are.
            auto either = std::make_unique<EitherSource>(std::move(sampler), std::move(counter), units);
            e->eitherSource_ = either.get();
            e->hotSource_ = std::move(either);
        } else if (counter) {
            e->hotSource_ = std::move(counter);
        } else {
            e->hotSource_ = std::move(sampler);
        }
        mc.units = units;
        // Registered with the host like a compile thread; it lowers nothing,
        // so the unit hooks are never called on it.
        mc.threadStarted = e->options_.compileThreadHooks.threadStarted;
        mc.threadEnding = e->options_.compileThreadHooks.threadEnding;
        // The lazy request path (HEAP_108): after each round the monitor
        // reads the wanted sites' loop words and queues the requested ones.
        // The run profile's join and snapshots (JitRunProfile, Design 5-6) follow it.
        if (e->loopSites_ || e->runProf_) {
            LazyEngine *engine = e.get();
            mc.afterPoll = [engine](int64_t now, bool last) {
                if (engine->loopSites_)
                    (void)engine->scanLoopRequests(/*forward=*/true);
                if (engine->runProf_)
                    engine->runProfileTick(now, last);
            };
        }
        e->hotMonitor_ = std::make_unique<HotMonitor>(*e->hotSource_, mc);
    }
    for (const PublishHook &hook : e->options_.publishHooks)
        e->addPublishHook(hook);
    LazyEngine *self = e.get();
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
    if (spec.policy != SpeculatePolicy::Off || e->tierOn_) {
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
    // Tier-up (HEAP_106): the scheduler's callbacks. Admission reads the same
    // cached value as speculation's, and each counts the other's jobs.
    TierOptions tier;
    if (e->tierOn_) {
        tier.policy = TierPolicy::On;
        tier.threads = tierK;
        tier.fallback = tierFallback;
        tier.eligible = e->tierEligible_;
        tier.select = e->tierSelected_;
        tier.forced = e->options_.tierHotNs == 0 || e->options_.tierSync;
        tier.sync = e->options_.tierSync;
        tier.admit = [reading](unsigned running, uint64_t bytes) {
            const uint64_t need = kSpeculationMemoryFloor + (uint64_t)running * kTierJobBytes + bytes;
            return reading->bytes.load(std::memory_order_relaxed) >= need;
        };
        tier.refreshAdmission = spec.refreshAdmission;
        tier.enterTierRole = [] { setSpeculativePriority(); };
        tier.prepare = [self](const std::atomic<bool> &cancel) { return self->prepareTier(cancel); };
        tier.lower = [self](uint32_t u, std::chrono::steady_clock::time_point queuedAt,
                            const std::atomic<bool> *cancel) {
            return self->lowerHot(u, queuedAt, cancel);
        };
        tier.publish = [self](uint32_t u) { return self->publishHotUnit(u); };
        // U21 (warm-run tier stall): with the program manifest a tier job taken before the tier
        // facts are prepared looks its unit up without the module, and a miss is parked holding
        // no thread; with the module loading in the background the facts are built only once it
        // is there (their build would wait for it, holding a tier thread).
        if (e->options_.unitCache && e->options_.manifest)
            tier.lookup = [self](uint32_t u, std::chrono::steady_clock::time_point queuedAt,
                                 const std::atomic<bool> *cancel) { return self->lookupHot(u, queuedAt, cancel); };
        if (!e->module_ && e->options_.moduleLoad) {
            std::shared_ptr<ProgramModuleLoad> load = e->options_.moduleLoad;
            tier.moduleReady = [load] { return load->ended(); };
        }
        // A lowered object nobody will link (the exit, or a stop): freed, and
        // its row written. Under the scheduler's mutex.
        tier.dropped = [self](uint32_t u, TierState state) {
            self->tierLowered_[u].reset();
            self->logTierRow(u, state == TierState::Cancelled ? "cancelled" : "abandoned");
        };
        // Lazy loop entries (HEAP_108): entry jobs beside the unit jobs.
        if (e->loopSites_) {
            tier.entrySites = e->loopSites_;
            tier.lowerEntry = [self](uint32_t u, uint32_t site, std::chrono::steady_clock::time_point queuedAt,
                                     const std::atomic<bool> *cancel) {
                return self->lowerLoopEntry(u, site, queuedAt, cancel);
            };
            tier.publishEntry = [self](uint32_t u, uint32_t site) { return self->publishLoopEntry(u, site); };
            // Under the scheduler's mutex: frees a lowered object, writes the
            // row, ends a wait.
            tier.droppedEntry = [self](uint32_t, uint32_t site, EntryState state) {
                {
                    std::lock_guard<std::mutex> lock(self->entryMutex_);
                    if (auto it = self->entryJobs_.find(site); it != self->entryJobs_.end())
                        it->second.lowered.reset();
                }
                self->logLoopRow(site, state == EntryState::Failed ? "fatal" : entryStateName(state));
                self->endLoopWait(site);
            };
        }
    }
    e->scheduler_ = std::make_unique<UnitScheduler>(
        units + 1, threads, kCompileThreadStackBytes, e->options_.compileThreadHooks,
        [self](uint32_t u, uint32_t requester, LowerReason why, const std::atomic<bool> *cancel) {
            return self->lowerUnit(u, requester, why, cancel);
        },
        [self](uint32_t u, uint32_t requester) { return self->publishUnit(u, requester); },
        std::move(spec), std::move(tier));
    e->scheduler_->setPlanTotals(e->plan_.index.functions.size(), units, ops);
    // Detection reaches the scheduler through this one call (HEAP_106): the
    // monitor's listener runs on the monitor thread with no lock held. A
    // profiled unit's block is read first, in the poll that gives the
    // verdict (CGEN_112; P3.5, Design 5a (e), kept for the sites by U20): the snapshot point is then
    // the detector's threshold plus at most one poll period, in every run,
    // and not wherever the tier queue reaches the unit. The tier job finds
    // the block read and takes its feedback.
    if (e->hotMonitor_) {
        UnitScheduler *scheduler = e->scheduler_.get();
        e->hotMonitor_->setOverListener([self, scheduler](uint32_t unit, uint64_t) {
            if (!self->profiling_.empty())   // fixed once `start` returned
                self->readProfile(unit, /*byTier=*/true);
            // A verdict at the run profile's low bar goes to class B (JitRunProfile, Design 7).
            const bool lowBar = self->countSource_ && self->countSource_->lowBarVerdict(unit);
            (void)scheduler->requestTierUp(unit, lowBar);
        });
    }
    beforeFailure.succeeded = true;
    return std::move(e);
}

LazyEngine::~LazyEngine() {
    // A host that never called `finishForExit` (a failed run, a test): the
    // timer and the monitor end here, before the index they read is freed.
    stopHotDetection(/*writeLog=*/false);
    // A5: no compile thread may still wait on a held module load when the scheduler joins them.
    if (options_.moduleLoad)
        options_.moduleLoad->stopForExit();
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
    tierLowered_.clear();
    stubs_.reset();
    jit_.reset();
    log_.reset();
    hotMonitor_.reset();
    hotSource_.reset();
    codeIndex_.reset();
}

LazyEngine *LazyEngine::running() { return gRunning.load(); }

llvm::Expected<mlir::ModuleOp> LazyEngine::sourceModule() {
    if (module_)
        return *module_;
    if (!options_.moduleLoad)
        return llvm::createStringError("the engine has no module");
    return options_.moduleLoad->wait();
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> LazyEngine::buildUnitModule(uint32_t unit) {
    auto mod = sourceModule();
    if (!mod)
        return mod.takeError();
    // A code unit's clone from the frozen module, without the wait for a background load.
    const auto t0 = std::chrono::steady_clock::now();
    auto m = buildUnitModuleFor(*mod, *facts_, plan_, unit);
    if (options_.stats)
        options_.stats->record("  unit module clone", std::chrono::steady_clock::now() - t0);
    return m;
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
LazyEngine::buildDataUnitModule(unsigned maxGlobalsPerObject, unsigned part,
                                uint64_t *definitions) {
    auto mod = sourceModule();
    if (!mod)
        return mod.takeError();
    return buildDataUnitModuleFor(*mod, *facts_, maxGlobalsPerObject, part, definitions);
}

unsigned LazyEngine::speculativeThreads() const { return scheduler_->totals().specThreads; }

void LazyEngine::seedSpeculation(std::span<const uint32_t> units) {
    scheduler_->seedSpeculation(units);
}

namespace {

// U21: a feedback digest (64 hex digits, UnitFeedback::digest) as the manifest's 32 bytes and back.
bool digestFromHex(llvm::StringRef hex, Digest &out) {
    if (hex.size() != 64)
        return false;
    for (size_t i = 0; i < 32; ++i) {
        unsigned v = 0;
        if (hex.substr(2 * i, 2).getAsInteger(16, v))
            return false;
        out[i] = (uint8_t)v;
    }
    return true;
}
std::string hexOfDigest(const Digest &d) {
    static const char hex[] = "0123456789abcdef";
    std::string s;
    for (uint8_t b : d) {
        s += hex[b >> 4];
        s += hex[b & 15];
    }
    return s;
}

const char *cacheColumn(uint8_t v) { return v == 1 ? "hit" : v == 2 ? "miss" : v == 3 ? "fallback" : "none"; }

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
llvm::Error preLinkCheck(const LoweredUnit &l, CachedKind kind, const UnitRequest &request,
                         mlir::ModuleOp module, const std::vector<std::string> *dataNames = nullptr) {
    const bool isData = kind == CachedKind::DataUnit;
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(why);
    };
    std::vector<std::string> want;
    if (isData && dataNames) {   // a manifest hit (A4): the names from the facts
        if (!l.bodies.empty())
            return bad("the data unit's facts name bodies");
        want = *dataNames;
    } else if (isData) {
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
            if (l.bodies[k] != request.bodyPrefix + request.owned[k])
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
    // A tier-1 entry never passed `lowerUnitModule` in this run, where a fresh
    // tier-1 object is checked: the same check, on the facts' bodies (CGEN_107).
    if (kind == CachedKind::HotUnit)
        if (const std::string refusal = eco::hotObjectRefusal(l.object->getMemBufferRef(), l.bodies);
            !refusal.empty())
            return bad(refusal);
    return llvm::Error::success();
}

} // namespace

bool LazyEngine::manifestLookup(uint32_t unit, uint32_t manifestId, CachedKind kind,
                                const UnitRequest &request,
                                const std::vector<std::string> *dataNames, HeldCacheEntry &entry,
                                LoweredUnit &out, std::optional<UnitCacheKey> *absent, bool count) {
    ProgramManifest *manifest = options_.manifest.get();
    if (!manifest || !options_.unitCache)
        return false;
    UnitObjectCache &cache = *options_.unitCache;
    const bool isData = kind == CachedKind::DataUnit;
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    std::string lines;
    appendUnitRequestKey(request, lines);
    const std::optional<Digest> key = manifest->find(kind, manifestId, manifestRequestDigest(lines));
    if (!key) {
        if (count)
            manifest->noteMiss();
        return false;
    }
    entry.key.digest = *key;
    entry.key.kind = kind;
    entry.key.head = isData ? request.moduleName : std::string(headName(unit));
    entry.key.why = currentLoweringReason();
    entry.key.objectName = request.moduleName;
    std::optional<CachedUnit> hit = cache.lookup(entry.key);
    const auto t1 = Clock::now();
    bool ok = false;
    if (hit) {
        LoweredUnit l;
        l.object = std::move(hit->object);
        llvm::Error err = decodeUnitFacts(hit->facts, l);
        if (!err)
            err = preLinkCheck(l, kind, request, mlir::ModuleOp(), dataNames);
        if (err) {
            cache.loadFailed(entry.key, oneLine(llvm::toString(std::move(err))));
        } else {
            entry.hit = true;
            out = std::move(l);
            ok = true;
        }
    }
    if (count)
        (ok ? manifest->noteHit() : manifest->noteMiss());
    if (!hit && absent)   // R-B37: the key stands; only the object is missing
        *absent = entry.key;
    if (options_.stats && kind != CachedKind::HotUnit) {
        const char *suffix = isData ? " (data)" : "";
        options_.stats->record(std::string("  cache manifest lookup") + suffix, Clock::now() - t0);
        options_.stats->record("JIT link + load", t1 - t0);
    }
    if (!ok)
        entry = HeldCacheEntry();
    return ok;
}

bool LazyEngine::cacheLookup(uint32_t unit, CachedKind kind, mlir::ModuleOp module,
                             const UnitRequest &request, bool lookup, bool recordStats,
                             HeldCacheEntry &entry, LoweredUnit &out, uint32_t manifestId,
                             const UnitCacheKey *known) {
    UnitObjectCache &cache = *options_.unitCache;
    const bool isData = kind == CachedKind::DataUnit;
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    if (known && options_.manifest && !options_.manifestVerifyKeys) {
        // R-B37: the manifest's key, whose entry manifestLookup found absent: no digest, no
        // second lookup; the object lowered below is stored under it.
        entry.key = *known;
        options_.manifest->reused.fetch_add(1, std::memory_order_relaxed);
        if (options_.stats && recordStats)
            options_.stats->record("JIT link + load", Clock::now() - t0);
        return false;
    }
    const Digest content = unitContentDigest(module);
    std::string lines;
    appendUnitRequestKey(request, lines);
    entry.key = cache.key(kind,
                          isData ? llvm::StringRef(request.moduleName) : llvm::StringRef(headName(unit)),
                          currentLoweringReason(), content, lines);
    entry.key.objectName = request.moduleName;
    if (known && options_.manifest) {   // R-B37's check (test hosts)
        options_.manifest->keysChecked.fetch_add(1, std::memory_order_relaxed);
        if (known->digest != entry.key.digest)
            options_.manifest->keysDiffer.fetch_add(1, std::memory_order_relaxed);
    }
    if (options_.manifest && manifestId != UINT32_MAX) {   // tiering 12, A4
        // U21: a tier-1 entry records its request's feedback, from which the fallback lookup of
        // a later run rebuilds this request's key lines.
        std::optional<ProgramManifest::HotFeedback> fb;
        if (kind == CachedKind::HotUnit) {
            fb.emplace();
            if (request.feedback)
                fb->present = digestFromHex(request.feedback->digest, fb->digest);
        }
        options_.manifest->record(kind, manifestId, manifestRequestDigest(lines), entry.key.digest, fb);
    }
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
            err = preLinkCheck(l, kind, request, module);
        if (err) {
            cache.loadFailed(entry.key, oneLine(llvm::toString(std::move(err))));
        } else {
            entry.hit = true;
            out = std::move(l);
            ok = true;
        }
    }
    const auto t3 = Clock::now();
    if (options_.stats && recordStats) {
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
    // Tiering 12, A4: a code unit's entry through the manifest, with no unit module built.
    std::optional<UnitCacheKey> absentKey;   // R-B37
    if (use == CacheUse::Lookup && unit != dataUnitId() && options_.manifest) {
        HeldUnit held;
        HeldCacheEntry entry;
        if (manifestLookup(unit, unit, CachedKind::CodeUnit, request(unit), nullptr, entry,
                           held.lowered, &absentKey)) {
            held.cached.push_back(std::move(entry));
            requests_[unit].cache.store(1, std::memory_order_relaxed);
            held.bytes = held.lowered.object->getBufferSize() + held.lowered.diagnostics.size();
            for (const std::string &n : held.lowered.bodies)
                held.bytes += n.size();
            for (const std::string &n : held.lowered.externalNames)
                held.bytes += n.size();
            return std::move(held);
        }
    }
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
                     cacheLookup(unit, unit == dataUnitId() ? CachedKind::DataUnit : CachedKind::CodeUnit,
                                 **m, req, use == CacheUse::Lookup, /*recordStats=*/true, entry,
                                 held.lowered, unit == dataUnitId() ? UINT32_MAX : unit,
                                 absentKey ? &*absentKey : nullptr);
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
    // Tiering 12, B1: the slices built directly from their own globals
    // (cloneDataSliceModule, the same modules as the serial path's) and built,
    // looked up and lowered in parallel on the compile threads, which are all
    // idle before main; then assembled in slice order exactly as the serial
    // path assembles them. (EcoSplit's fault hook, ECO_SPLIT_FAULT_DROP_COVERED, acts in
    // buildModuleFromRoles, which both paths use.)
    if (options_.startupEager)
        return produceDataSlicesSerial(cancel, use);
    const unsigned n = lowering_.dataSliceGlobals;
    // Tiering 12, A5: the slice count from the facts alone; the full plan (roles and uses, read
    // from the module's operations) only once a slice misses, after the module's latch. Every
    // global definition is in the slice its name hashes to (dataSliceOf, B8a), so the manifest's
    // slice entries, the exported names and both paths agree on which slice holds a global.
    const unsigned slices = dataSliceCount(splitFactsGlobalDefinitions(*facts_), n);
    std::once_flag planOnce;
    std::optional<DataSlicePlan> plan;
    std::string planError;
    auto fullPlan = [&]() -> const DataSlicePlan * {
        std::call_once(planOnce, [&] {
            auto mod = sourceModule();
            if (!mod) {
                planError = llvm::toString(mod.takeError());
                return;
            }
            const auto tp = std::chrono::steady_clock::now();
            auto pl = planDataSlices(*mod, *facts_, n);
            if (options_.stats)
                options_.stats->record("  data: slice plan", std::chrono::steady_clock::now() - tp);
            if (!pl)
                planError = llvm::toString(pl.takeError());
            else if (pl->slices() != slices)
                planError = "the data slice plan has another slice count than the facts";
            else
                plan = std::move(*pl);
        });
        return plan ? &*plan : nullptr;
    };
    struct Part {
        LoweredUnit slice;
        HeldCacheEntry entry;
        bool hit = false;
        std::optional<llvm::Error> error;
    };
    std::vector<Part> parts(slices);
    // The caller's unit state, for parts that run on other compile threads:
    // the crash report's mark (SYS_011; the name lives for the run) and the
    // lowering reason the cache key reads.
    const LowerReason reason = tlLoweringReason;
    const llvm::StringRef function = tlLoweringFunction;
    auto one = [&](uint32_t part) {
        const bool own = !tlInUnit;
        if (own) {
            setOnCompileThread(true);
            tlLoweringFunction = function;
            tlLoweringReason = reason;
            tlInUnit = true;
            if (options_.compileThreadHooks.unitBegins)
                options_.compileThreadHooks.unitBegins(headName(dataUnitId()));
        }
        Part &p = parts[part];
        [&] {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                p.error = llvm::make_error<LoweringCancelled>();
                return;
            }
            UnitRequest r = request(dataUnitId());
            r.moduleName += "." + std::to_string(part);
            // Tiering 12, A4: the slice's entry through the manifest, with no slice module.
            std::optional<UnitCacheKey> absentKey;   // R-B37
            if (use == CacheUse::Lookup && options_.manifest) {
                const auto tm = std::chrono::steady_clock::now();
                const std::vector<std::string> names = dataSliceExportedNames(*facts_, n, part);
                p.hit = manifestLookup(dataUnitId(), part, CachedKind::DataUnit, r, &names, p.entry,
                                       p.slice, &absentKey);
                if (options_.stats)
                    options_.stats->record("  data: cache", std::chrono::steady_clock::now() - tm);
                if (p.hit)
                    return;
            }
            const DataSlicePlan *pl = fullPlan();
            if (!pl) {
                p.error = llvm::createStringError(planError);
                return;
            }
            const auto tb = std::chrono::steady_clock::now();
            auto m = cloneDataSliceModule(*sourceModule(), *facts_, *pl, part);
            if (options_.stats)
                options_.stats->record("  data: slice modules", std::chrono::steady_clock::now() - tb);
            if (!m) {
                p.error = m.takeError();
                return;
            }
            const auto tc = std::chrono::steady_clock::now();
            p.hit = use != CacheUse::None &&
                    cacheLookup(dataUnitId(), CachedKind::DataUnit, **m, r, use == CacheUse::Lookup,
                                /*recordStats=*/true, p.entry, p.slice, part,
                                absentKey ? &*absentKey : nullptr);
            if (options_.stats && use != CacheUse::None)
                options_.stats->record("  data: cache", std::chrono::steady_clock::now() - tc);
            if (!p.hit) {
                const auto tl = std::chrono::steady_clock::now();
                auto lowered = lowerUnitModule(**m, r, options_.stats, cancel);
                if (options_.stats)
                    options_.stats->record("  data: lower slices", std::chrono::steady_clock::now() - tl);
                if (!lowered) {
                    m->release()->erase();
                    p.error = lowered.takeError();
                    return;
                }
                p.slice = std::move(*lowered);
                if (use != CacheUse::None)
                    p.entry.facts = encodeUnitFacts(p.slice);   // before the slices' facts are merged
            }
            m->release()->erase();
        }();
        if (own) {
            if (options_.compileThreadHooks.unitEnds)
                options_.compileThreadHooks.unitEnds();
            tlInUnit = false;
            tlLoweringFunction = llvm::StringRef();
            tlLoweringReason = LowerReason::Start;
            setOnCompileThread(false);
        }
    };
    if (!scheduler_->runPartsBeforeMain(slices, one))
        for (uint32_t k = 0; k < slices; ++k)   // not before main: on this thread
            one(k);
    // The first failing slice in slice order decides, as in the serial path.
    for (Part &p : parts)
        if (p.error) {
            llvm::Error err = std::move(*p.error);
            for (Part &q : parts)
                if (q.error && &q != &p)
                    llvm::consumeError(std::move(*q.error));
            return std::move(err);
        }
    bool allHit = true;
    HeldUnit held;
    for (unsigned part = 0; part < slices; ++part) {
        Part &p = parts[part];
        allHit &= p.hit;
        if (use != CacheUse::None)
            held.cached.push_back(std::move(p.entry));
        held.bytes += p.slice.object->getBufferSize() + p.slice.diagnostics.size();
        if (part == 0) {
            held.lowered = std::move(p.slice);
            continue;
        }
        held.lowered.moreObjects.push_back(std::move(p.slice.object));
        held.lowered.diagnostics += p.slice.diagnostics;
        held.lowered.externalNames.insert(held.lowered.externalNames.end(),
                                          p.slice.externalNames.begin(), p.slice.externalNames.end());
    }
    for (const std::string &name : held.lowered.externalNames)
        held.bytes += name.size();
    requests_[dataUnitId()].cache.store(use == CacheUse::None ? 0 : allHit ? 1 : 2,
                                        std::memory_order_relaxed);
    return std::move(held);
}

llvm::Expected<HeldUnit> LazyEngine::produceDataSlicesSerial(const std::atomic<bool> *cancel,
                                                             CacheUse use) {
    // The data unit in hash slices of `dataSliceGlobals` global definitions on
    // average, each definition in the slice its name hashes to
    // (buildDataUnitModuleFor, B8a), each slice lowered as an object of its
    // own: slice 0 is the held unit's object, the others its `moreObjects`.
    // The number of slices (dataSliceCount, a power of two) comes from the
    // definitions the slicer indexes (of its clone, 11 review L9), known once
    // slice 0 is built. With a cache each slice is an entry of its own (kind
    // data, object name `eco-data.<k>`).
    const unsigned n = lowering_.dataSliceGlobals;
    unsigned slices = 1;
    bool allHit = true;
    HeldUnit held;
    for (unsigned part = 0; part < slices; ++part) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return llvm::make_error<LoweringCancelled>();
        uint64_t defined = 0;
        const auto tb = std::chrono::steady_clock::now();
        auto m = buildDataUnitModule(n, part, part == 0 ? &defined : nullptr);
        if (options_.stats)
            options_.stats->record("  data: slice modules", std::chrono::steady_clock::now() - tb);
        if (!m)
            return m.takeError();
        if (part == 0)
            slices = dataSliceCount(defined, n);
        UnitRequest r = request(dataUnitId());
        r.moduleName += "." + std::to_string(part);
        LoweredUnit slice;
        HeldCacheEntry entry;
        const auto tc = std::chrono::steady_clock::now();
        const bool hit = use != CacheUse::None &&
                         cacheLookup(dataUnitId(), CachedKind::DataUnit, **m, r,
                                     use == CacheUse::Lookup, /*recordStats=*/true, entry, slice,
                                     part);
        if (options_.stats && use != CacheUse::None)
            options_.stats->record("  data: cache", std::chrono::steady_clock::now() - tc);
        if (!hit) {
            const auto tl = std::chrono::steady_clock::now();
            auto lowered = lowerUnitModule(**m, r, options_.stats, cancel);
            if (options_.stats)
                options_.stats->record("  data: lower slices", std::chrono::steady_clock::now() - tl);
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
    TierZeroAbi abi;
    return publishHeldWith(unit, std::move(held), abi);
}

llvm::Error LazyEngine::publishHeldWith(uint32_t unit, HeldUnit held, TierZeroAbi &abi) {
    if (!held.lowered.diagnostics.empty()) {
        std::fwrite(held.lowered.diagnostics.data(), 1, held.lowered.diagnostics.size(), stderr);
        std::fflush(stderr);
    }
    // The tier-0 ABI rule (CGEN_107, HEAP_106): a fresh lowering says whether
    // every member kept its ABI; a cached object does, because an object
    // whose lowering did not is never stored (below, JITC_003).
    const bool isCode = unit != dataUnitId();
    const bool firstHit = !held.cached.empty() && held.cached[0].hit;
    abi.stable = !isCode || firstHit || held.lowered.abiStable;
    abi.changed = abi.stable ? std::vector<std::string>() : held.lowered.abiChanged;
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
        abi.stable = !isCode || fresh->lowered.abiStable;
        abi.changed = abi.stable ? std::vector<std::string>() : fresh->lowered.abiChanged;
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
    // A code unit's object whose lowering changed a member's ABI is linked but
    // never stored, so every tier-0 cache hit is abiStable.
    const LowerReason why = currentLoweringReason();
    for (size_t k = 0; k < entries.size(); ++k)
        cache->linked(entries[k].key, why,
                      abi.stable ? std::move(copies[k]) : std::optional<CachedUnit>());
    // The run profile (JitRunProfile, Design 2): the unit's tier-0 entry key, as published.
    if (runProf_ && isCode)
        runProfilePublished(unit, entries[0].key);
    return llvm::Error::success();
}

UnitRequest LazyEngine::request(uint32_t unit) const {
    if (unit == dataUnitId())
        return dataUnitRequest(lowering_);
    UnitRequest r = unitRequestFor(plan_, unit, lowering_);
    r.counting = unitCounting(unit);   // CGEN_108: None unless a test host's detector counts
    r.profiling = unitProfiling(unit);   // CGEN_112: Targets by default in eco-run (U20)
    if (unitSwapSites(unit))           // CGEN_109: only with a test host's loop swapping
        r.loopSwap = loopSites_ ? LoopSwap::LazySites : LoopSwap::Sites;   // CGEN_110: lazy
    return r;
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
    // From here on the publication hooks are fixed (HEAP_105).
    started_ = true;
    // Whether this engine can publish tier-1 objects. Never a failure of the
    // load: the host reads `hotPublication()` and runs without tiering.
#if defined(__linux__) && defined(__x86_64__)
    if (!CoreSync::publicUnwinderLocked())
        hotPublication_ = HotPublication::UnwinderUnlocked;
    else if (options_.coreSync)
        hotPublication_ = CoreSync::registerProcess() ? HotPublication::Ready
                                                      : HotPublication::NoMembarrier;
    else
        hotPublication_ = HotPublication::Off;
#else
    hotPublication_ = HotPublication::Platform;
#endif
    // Tiering needs it: without the barrier (or off the platform) the run
    // goes on at tier 0.
    if (tierOn_.load() && hotPublication_.load() != HotPublication::Ready)
        stopTiering(hotPublication_.load() == HotPublication::NoMembarrier ? TierOff::CoreSync
                                                                          : TierOff::Platform);

    LoweringStats *stats = options_.stats;
    auto logScope = log_ ? startScope(stats, "start: unit log tables") : nullptr;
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
                  " level=%u mode=%s threads=%u plan_hash=%s speculate=%s spec_threads=%u"
                  " tier=%s tier_hot_ms=%.6g tier_level=%u tier_threads=%u tier_eligible=%u%s\n",
                  log_->epochNs(), lowering_.optLevel, options_.eager ? "eager" : "lazy",
                  scheduler_->threads(), hash.c_str(), speculatePolicyName(options_.speculate),
                  speculativeThreads(), tierPolicyName(tierPolicy()),
                  (double)options_.tierHotNs / 1e6, kTierUpLevel, tierThreads_,
                  tierEligibleCount_,
                  // Only under a counting detector (CGEN_108): the sampler's line is unchanged.
                  ((counting_.empty()
                        ? std::string()
                        : std::string(" tier_detect=") + tierDetectName(options_.tierDetect) +
                              " tier_hot_calls=" + std::to_string(options_.tierHotCalls)) +
                   // Only with loop swapping (CGEN_109).
                   (swapSites_.empty() ? std::string()
                                       : std::string(" tier_swap=") + tierSwapName(options_.tierSwap)) +
                   // Only with the tier-0 profile (CGEN_112).
                   (profiling_.empty() ? std::string()
                                       : std::string(" tier_profile=") +
                                             unitProfilingName(options_.tierProfile)) +
                   // Only with the run profile (JitRunProfile): its mode and the techniques used.
                   (!runProf_ ? std::string()
                              : std::string(" runprof=") + rp::runProfileModeName(runProf_->mode) +
                                    " runprof_use=" + rp::runProfileUseName(runProfileUse())))
                      .c_str());
        log_->text(UnitLog::Events, "unit,trigger,requester_tid,request_s,start_s,lowered_s,"
                                    "published_s,released_s,thread,object_bytes,cache,spec\n");
        log_->text(UnitLog::Code, "function,start,size,tier\n");
        log_->text(UnitLog::Objects,
                   "object,unit,code_start,code_size,data_start,data_size,link_s,sha256\n");
    }
    logScope.reset();

    // 6. The stub block.
    {
        auto blockScope = startScope(stats, "start: stub block");
        auto stubs = StubBlock::create(jit_->codeSlab(), fns, 0, (uint32_t)fns.size(),
                                       reinterpret_cast<const void *>(&__eco_jit_resolver));
        blockScope.reset();
        if (!stubs)
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(stubs.takeError()));
        stubs_ = std::move(*stubs);
        // Tiering 12, B2: the stubs' and slots' symbols are defined when a link first asks for
        // them (the generator below, after the pages); eagerly only under the start-up of before.
        auto symScope = options_.startupEager ? startScope(stats, "start: stub symbols") : nullptr;
        std::vector<std::pair<std::string, uint64_t>> stubSyms, slotSyms;
        if (options_.startupEager) {
            stubSyms.reserve(fns.size());
            slotSyms.reserve(fns.size());
            for (uint32_t i = 0; i < fns.size(); ++i) {
                stubSyms.push_back({fns[i].name, stubs_->stubAddress(i)});
                slotSyms.push_back({kSlotPrefix + fns[i].name, stubs_->slotAddress(i)});
            }
            if (llvm::Error err = jit_->defineAbsolute(stubSyms, /*callable=*/true))
                return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                       llvm::toString(std::move(err)));
            if (llvm::Error err = jit_->defineAbsolute(slotSyms, /*callable=*/false))
                return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                       llvm::toString(std::move(err)));
        }
        symScope.reset();
        auto announceScope = startScope(stats, "start: stub announce");
        JitObject stubObject = stubs_->describe(fns);
        jit_->announceObject(stubObject);
        announceScope.reset();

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
            // SYS_014: a sample in a stub or a lazy entry is the engine's.
            // No unit is linked yet, so this is the index's first record.
            if (codeIndex_)
                codeIndex_->add(stubLo, stubHi, kEngineUnit, 0);
#if defined(__x86_64__) && defined(__ELF__)
            // The resolver written for lazy use (M33c); elsewhere no resolver frame can exist.
            jitCodeIds_.push_back(JitCode::add(reinterpret_cast<uintptr_t>(&__eco_jit_resolver),
                                               reinterpret_cast<uintptr_t>(&__eco_jit_resolver_end),
                                               JitCode::Kind::Resolver));
#endif
        }
        if (log_) {
            auto [cs, ce] = stubs_->codeRange();
            log_->row(UnitLog::Code, "-2,%" PRIx64 ",%" PRIu64 ",0\n", cs, ce - cs);
            auto [ds, dsize] = span(stubObject.data);
            log_->row(UnitLog::Objects, "stub,-2,%" PRIx64 ",%" PRIu64 ",%" PRIx64 ",%" PRIu64 ",%.6f,\n",
                      cs, ce - cs, ds, dsize, log_->seconds(monotonicNs()));
        }
    }
    // The counter page (CGEN_108), only under a counting detector: one word
    // per unit, taken from the slab here, after the stub block and before any
    // unit is linked, so that no link ever re-protects its pages and every
    // unit reaches its word with a 32-bit pc-relative displacement. Each
    // counting unit's word is an absolute symbol, as a slot is. The pages
    // hold integers only: never a root, and no pc is ever inside them.
    if (!counting_.empty()) {
        auto pageScope = startScope(stats, "start: counter page");
        std::string error;
        counterPage_ = CounterPage::create(jit_->codeSlab(), units, error);
        if (!counterPage_)
            return llvm::make_error<LoweringError>(LoweringStage::Link, error);
        if (options_.startupEager) {   // else the generator below (B2)
            auto symScope = startScope(stats, "  start: counter symbols");
            std::vector<std::pair<std::string, uint64_t>> counterSyms;
            for (uint32_t u = 0; u < units; ++u)
                if (counting_[u])
                    counterSyms.push_back({std::string(kUnitCounterPrefix) + fns[plan_.units[u].members[0]].name,
                                           counterPage_->address(u)});
            if (llvm::Error err = jit_->defineAbsolute(counterSyms, /*callable=*/false))
                return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                       llvm::toString(std::move(err)));
        }
        if (countSource_)
            countSource_->attach(counterPage_->words());
        if (log_)
            log_->row(UnitLog::Objects, "counters,-4,%" PRIx64 ",0,%" PRIx64 ",%" PRIu64 ",%.6f,\n",
                      counterPage_->start(), counterPage_->start(), counterPage_->bytes(),
                      log_->seconds(monotonicNs()));
    }
    // The profile arena (CGEN_112), only with the tier-0 profile: taken from
    // the slab here for the reasons the counter page is. Each profiled
    // unit's block is defined by the generator below once its first tier-0
    // object is about to link. A slab too small for it turns profiling off
    // for the run (no unit is lowered yet), never fails it.
    if (!profiling_.empty()) {
        auto arenaScope = startScope(stats, "start: profile arena");
        const uint64_t bytes = profileArenaBytes(jit_->codeSlab().size(),
                                                 llvm::sys::Process::getPageSizeEstimate());
        std::string error;
        if (bytes)
            profileArena_ = ProfileArena::create(jit_->codeSlab(), bytes, error);
        if (!profileArena_) {
            profileOff_ = bytes ? "slab: " + error : std::string("slab");
            profiling_.clear();
            if (options_.verbose)
                std::fprintf(stderr, "%sprofile off (%s)\n", options_.fatalPrefix.c_str(),
                             profileOff_.c_str());
        } else {
            std::atomic<uint64_t> *blocks = profileBlocks_.get();
            const UnitPlan *plan = &plan_;
            const std::vector<uint8_t> *profiling = &profiling_;
            jit_->addAbsoluteGenerator([blocks, plan, profiling](llvm::StringRef name, uint64_t &address,
                                                                 bool &callable) {
                if (!name.consume_front(kUnitProfilePrefix))
                    return false;
                auto it = plan->index.byName.find(name);
                if (it == plan->index.byName.end())
                    return false;
                const uint32_t u = plan->index.functions[it->second].unit;
                if (u >= profiling->size() || !(*profiling)[u] || plan->units[u].members[0] != it->second)
                    return false;
                const uint64_t at = blocks[u].load(std::memory_order_acquire);
                if (!at)
                    return false;
                address = at;
                callable = false;
                return true;
            });
            if (log_)
                log_->row(UnitLog::Objects, "profile,-7,%" PRIx64 ",0,%" PRIx64 ",%" PRIu64 ",%.6f,\n",
                          profileArena_->start(), profileArena_->start(), profileArena_->bytes(),
                          log_->seconds(monotonicNs()));
        }
    }
    // The swap page (CGEN_109, HEAP_107), only with loop swapping: the
    // transfer area and two words per unit, taken from the slab here for the
    // reasons the counter page is. The area and each sited unit's word are
    // absolute symbols. Never a root: nothing can collect while the area
    // holds a value that is still to be read.
    if (!swapSites_.empty()) {
        auto pageScope = startScope(stats, "start: swap page");
        std::string error;
        // Under the lazy modes (HEAP_108) the page has the requests and wait
        // words and, per sited unit, a region: its transfers word and its
        // loop words; the unit's symbol names the region.
        if (loopSites_) {
            std::vector<uint32_t> words(units, 0);
            for (uint32_t u = 0; u < units; ++u)
                words[u] = siteBase_[u + 1] - siteBase_[u];
            swapPage_ = SwapPage::createLazy(jit_->codeSlab(), kSwapAreaWords, words, error);
            if (swapPage_)
                loopScanner_ = std::make_unique<LoopRequestScanner>(*swapPage_);
        } else {
            swapPage_ = SwapPage::create(jit_->codeSlab(), units, kSwapAreaWords, error);
        }
        if (!swapPage_)
            return llvm::make_error<LoweringError>(LoweringStage::Link, error);
        auto symScope = startScope(stats, "  start: swap symbols");
        std::vector<std::pair<std::string, uint64_t>> swapSyms;
        swapSyms.push_back({kSwapAreaName, swapPage_->areaAddress()});
        if (loopSites_) {
            swapSyms.push_back({kSwapRequestsName, swapPage_->requestsAddress()});
            swapSyms.push_back({kSwapWaitName, swapPage_->waitAddress()});
        }
        // Each sited unit's word: here only under the start-up of before step 12; otherwise
        // defined by B2's generator (below) when a link first asks for it.
        if (options_.startupEager)
            for (uint32_t u = 0; u < units; ++u)
                if (swapSites_[u])
                    swapSyms.push_back({std::string(kSwapWordPrefix) + fns[plan_.units[u].members[0]].name,
                                        loopSites_ ? swapPage_->regionAddress(u) : swapPage_->wordAddress(u)});
        if (llvm::Error err = jit_->defineAbsolute(swapSyms, /*callable=*/false))
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(std::move(err)));
        symScope.reset();
        if (log_)
            log_->row(UnitLog::Objects, "swap,-6,%" PRIx64 ",0,%" PRIx64 ",%" PRIu64 ",%.6f,\n",
                      swapPage_->start(), swapPage_->start(), swapPage_->bytes(),
                      log_->seconds(monotonicNs()));
    }
    // Tiering 12, B2: the stub, slot and counter symbols, defined by a generator when a link
    // first asks for each. A program name that is also defined eagerly (the runtime table, the
    // inline-TLS words, the swap page's names) failed the eager `defineAbsolute` with a duplicate
    // definition; a generator would let the eager one win in silence, so the same failure is
    // checked for here, with the message of before. So is a generated name that is also a program
    // function (a function named `__eco_slot.<f>`), which collided the same way.
    if (!options_.startupEager) {
        auto symScope = startScope(stats, "start: stub symbols");
        const auto &byName = plan_.index.byName;
        auto isCounted = [&](uint32_t i) {
            const uint32_t u = fns[i].unit;
            return counterPage_ && u < counting_.size() && counting_[u] &&
                   plan_.units[u].members[0] == i;
        };
        auto isSwapSited = [&](uint32_t i) {
            const uint32_t u = fns[i].unit;
            return swapPage_ && u < swapSites_.size() && swapSites_[u] && plan_.units[u].members[0] == i;
        };
        std::string generatedCollision;
        std::string collision = jit_->firstEagerlyDefined([&](llvm::function_ref<bool(llvm::StringRef)> eager) {
            std::string scratch;
            for (uint32_t i = 0; i < fns.size(); ++i) {
                if (eager(fns[i].name))
                    return;
                scratch.assign(kSlotPrefix).append(fns[i].name);
                if (eager(scratch))
                    return;
                if (generatedCollision.empty() && byName.count(scratch))
                    generatedCollision = scratch;
                if (isCounted(i)) {
                    scratch.assign(kUnitCounterPrefix).append(fns[i].name);
                    if (eager(scratch))
                        return;
                    if (generatedCollision.empty() && byName.count(scratch))
                        generatedCollision = scratch;
                }
                if (isSwapSited(i)) {
                    scratch.assign(kSwapWordPrefix).append(fns[i].name);
                    if (eager(scratch))
                        return;
                    if (generatedCollision.empty() && byName.count(scratch))
                        generatedCollision = scratch;
                }
            }
        });
        if (collision.empty() && !generatedCollision.empty()) {
            const char prefix = jit_->globalPrefix();
            collision = (prefix ? std::string(1, prefix) : std::string()) + generatedCollision;
        }
        if (!collision.empty())
            return llvm::make_error<LoweringError>(
                LoweringStage::Link,
                "In <Absolute Symbols>, duplicate definition of symbol '" + collision + "'");
        StubBlock *stubs = stubs_.get();
        CounterPage *counters = counterPage_.get();
        const UnitPlan *plan = &plan_;
        const std::vector<uint8_t> *counting = &counting_;
        SwapPage *swap = swapPage_.get();
        const auto *swapSites = &swapSites_;
        const bool regions = loopSites_;
        jit_->addAbsoluteGenerator([stubs, counters, plan, counting, swap, swapSites,
                                    regions](llvm::StringRef name, uint64_t &address, bool &callable) {
            const auto &index = plan->index.byName;
            if (auto it = index.find(name); it != index.end()) {
                address = stubs->stubAddress(it->second);
                callable = true;
                return true;
            }
            callable = false;
            if (name.consume_front(kSlotPrefix)) {
                auto it = index.find(name);
                if (it == index.end())
                    return false;
                address = stubs->slotAddress(it->second);
                return true;
            }
            if (counters && name.consume_front(kUnitCounterPrefix)) {
                auto it = index.find(name);
                if (it == index.end())
                    return false;
                const uint32_t u = plan->index.functions[it->second].unit;
                if (u >= counting->size() || !(*counting)[u] || plan->units[u].members[0] != it->second)
                    return false;
                address = counters->address(u);
                return true;
            }
            if (swap && name.consume_front(kSwapWordPrefix)) {   // a sited unit's swap word
                auto it = index.find(name);
                if (it == index.end())
                    return false;
                const uint32_t u = plan->index.functions[it->second].unit;
                if (u >= swapSites->size() || !(*swapSites)[u] || plan->units[u].members[0] != it->second)
                    return false;
                address = regions ? swap->regionAddress(u) : swap->wordAddress(u);
                return true;
            }
            return false;
        });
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
        auto dataScope = startScope(stats, "start: data unit");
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
    auto unitsScope = startScope(stats, "start: start-up units");
    if (!scheduler_->runAll(before)) {
        std::lock_guard<std::mutex> lock(startErrorMutex_);
        return llvm::make_error<LoweringError>(startErrorStage_, startError_);
    }
    unitsScope.reset();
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
    if (options_.tierSeam && unit != dataUnitId() && !(held->cached.size() && held->cached[0].hit))
        (void)options_.tierSeam(TierSeam::TierZeroLowered, unit, &held->lowered);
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
        TierZeroAbi abi;
        if (llvm::Error err = publishHeldWith(unit, std::move(held), abi))
            error = llvm::toString(std::move(err));
        else if (!isData) {
            // Before the scheduler marks the unit Published: a unit whose
            // tier-0 lowering changed an ABI is never tiered (HEAP_106), since
            // a redirect is sound only between two lowerings that kept it.
            tierZeroAbiStable_[unit] = abi.stable ? 1 : 0;
            if (!abi.stable && scheduler_->abandonTier(unit) && options_.verbose) {
                std::string names;
                for (const std::string &n : abi.changed)
                    names += (names.empty() ? "" : " ") + n;
                std::fprintf(stderr, "%stier: not tiering %s: tier-0 ABI changed: %s\n",
                             options_.fatalPrefix.c_str(), headName(unit), names.c_str());
            }
        }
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
    // No object references a body, of either tier, that it does not define
    // (CGEN_106, CGEN_107: every other unit's function is reached through its
    // stub or slot; review finding F4).
    for (const std::string &n : lowered.externalNames)
        if (llvm::StringRef(n).starts_with(kLazyBodyPrefix) ||
            llvm::StringRef(n).starts_with(kHotBodyPrefix))
            return llvm::make_error<LinkLeftNoTrace>(
                "the unit references " + n +
                ", the body of a function of another unit (CGEN_106, CGEN_107)");
    // A unit names no counter but its own, and only when its request counts
    // (CGEN_108): an object lowered for another request (a cached entry used
    // where it must not be) fails here with no trace and is lowered afresh.
    const std::string ownCounter =
        !isData && unitCounting(unit) != UnitCounting::None
            ? std::string(kUnitCounterPrefix) + plan_.index.functions[plan_.units[unit].members[0]].name
            : std::string();
    // The same for loop swapping (CGEN_109): only a unit whose request has
    // swap sites names the transfer area and a swap word, and only its own;
    // its facts say sites exactly when it names them.
    const bool sited = !isData && unitSwapSites(unit);
    const std::string ownSwapWord =
        sited ? std::string(kSwapWordPrefix) + plan_.index.functions[plan_.units[unit].members[0]].name
              : std::string();
    if (!sited && !lowered.swap.empty())
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit has swap facts and its request no swap sites (CGEN_109)");
    // Lazy sites (CGEN_110): one site digest per site, and no more sites than
    // the unit's region has loop words.
    if (sited && loopSites_ && !lowered.swap.empty() &&
        (lowered.swap.siteDigests.size() != lowered.swap.entries.size() ||
         lowered.swap.entries.size() > siteBase_[unit + 1] - siteBase_[unit]))
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit's lazy swap facts do not fit its region (CGEN_110)");
    // The tier-0 profile (CGEN_112): a unit names no block but its own, and
    // only when its request profiles; its facts have a layout exactly then.
    const bool profiled = !isData && unitProfiling(unit) != UnitProfiling::None && profileArena_;
    const std::string ownProfile =
        profiled ? std::string(kUnitProfilePrefix) + plan_.index.functions[plan_.units[unit].members[0]].name
                 : std::string();
    if (!profiled && !lowered.profile.empty())
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit has a profile layout and its request no profiling form (CGEN_112)");
    bool namesProfile = false;
    for (const std::string &n : lowered.externalNames) {
        if (llvm::StringRef(n).starts_with(kUnitProfilePrefix)) {
            if (n != ownProfile || lowered.profile.words == 0)
                return llvm::make_error<LinkLeftNoTrace>(
                    "the unit references the profile block " + n + ", which is not its own (CGEN_112)");
            namesProfile = true;
            continue;
        }
        if (llvm::StringRef(n).starts_with(kUnitCounterPrefix)) {
            if (n != ownCounter)
                return llvm::make_error<LinkLeftNoTrace>(
                    "the unit references the counter " + n + ", which is not its own (CGEN_108)");
            continue;
        }
        // The lazy page-wide words (CGEN_110): only a lazy-sited unit's.
        if (n == kSwapRequestsName || n == kSwapWaitName) {
            if (lowered.swap.empty() || !loopSites_)
                return llvm::make_error<LinkLeftNoTrace>(
                    "the unit references " + n + " and has no lazy swap sites (CGEN_110)");
            continue;
        }
        if (n == kSwapAreaName || llvm::StringRef(n).starts_with(kSwapWordPrefix)) {
            if (lowered.swap.empty() || (n != kSwapAreaName && n != ownSwapWord))
                return llvm::make_error<LinkLeftNoTrace>(
                    "the unit references " + n +
                    ", which is not its own swap word or the transfer area of a unit with swap "
                    "sites (CGEN_109)");
            continue;
        }
        if (llvm::StringRef(n).starts_with(kLoopEntryPrefix))
            return llvm::make_error<LinkLeftNoTrace>(
                "the unit references the loop entry " + n + " (CGEN_109)");
        if (!programNames_.contains(n) &&
            !(llvm::StringRef(n).starts_with("__eco_slot.") &&
              plan_.index.byName.contains(llvm::StringRef(n).drop_front(11))))
            outside.push_back(n);
    }
    if (lowered.profile.words != 0 && !namesProfile)
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit's profile layout has words and the object names no block (CGEN_112)");
    if (llvm::Error err = jit_->checkUnitSymbols(outside))
        return llvm::make_error<LinkLeftNoTrace>(llvm::toString(std::move(err)));
    if (llvm::Error err = ledger_.check(lowered.gcReport))
        return llvm::make_error<LinkLeftNoTrace>(llvm::toString(std::move(err)));
    // The unit's block, before the link that names it (the generator gives
    // its address): from the arena, or the sink when it is full. A unit has
    // one block for the run, so a later tier-0 object must have its layout.
    if (profiled && !lowered.profile.empty()) {
        std::lock_guard<std::mutex> plock(profileMutex_);
        ProfileRecord &rec = profileRecords_[unit];
        if (rec.linked && !(rec.layout == lowered.profile))
            return llvm::make_error<LinkLeftNoTrace>(
                "the unit's profile layout differs from its block's (CGEN_112)");
        if (!rec.linked && namesProfile) {
            uint64_t at = profileArena_->allocate(lowered.profile.words);
            if (!at) {
                at = profileArena_->sink();
                rec.isVoid = true;
            }
            profileBlocks_[unit].store(at, std::memory_order_release);
        }
        rec.layout = lowered.profile;
        rec.linked = true;
    }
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
    // Target feedback (P4, Design 5): the data unit's descriptors by address,
    // on this thread before main, sealed once; read without a lock afterwards.
    if (isData && !descNamesReady_.load(std::memory_order_relaxed) &&
        options_.tierProfile == UnitProfiling::Targets && !profiling_.empty()) {
        for (const JitObject &o : linked)
            for (const JitSymbol &sym : o.symbols)
                if (llvm::StringRef(sym.name).starts_with("__eco_evaldesc_") && sym.address)
                    descNames_.add(sym.address, sym.name);
        descNames_.seal();
        descNamesReady_.store(true, std::memory_order_release);
    }
    // The unit's swap facts, for the comparison when its tier-1 object is
    // published (HEAP_107).
    if (sited) {
        swapFacts_[unit] = lowered.swap;
        if (!lowered.swap.empty()) {
            swapSitesLinked_.fetch_add(lowered.swap.entries.size(), std::memory_order_relaxed);
            swapUnitsLinked_.fetch_add(1, std::memory_order_relaxed);
        }
    }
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
                log_->row(UnitLog::Code, "%u,%" PRIx64 ",%" PRIu64 ",0\n", u.members[k], bodies[k],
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
    // The publication hooks (HEAP_105): the object is linked and described,
    // and no slot points at it yet.
    if (!isData && !publishHooks_.empty()) {
        const auto [codeLo, codeHi] = bounds(object->code);
        for (const PublishHook &hook : publishHooks_)
            hook(unit, 0, codeLo, codeHi);
    }
    // 8. One release store per slot, in member order.
    if (!isData) {
        const Unit &u = plan_.units[unit];
        for (size_t k = 0; k < u.members.size(); ++k)
            stubs_->publish(u.members[k], bodies[k]);
    }
    if (options_.stats) {
        const auto t1 = std::chrono::steady_clock::now();
        if (isData && !loaded_.load())
            options_.stats->record("  data: link", t1 - t0);
        options_.stats->record("JIT link + load", t1 - t0);
        options_.stats->record(jit_->linker() == JITLinkerKind::JITLink ? "  JIT link (JITLink)"
                                                                         : "  JIT link (RuntimeDyld)",
                               tLinked - tLink);
        options_.stats->record("  JIT publish", t1 - tLinked);
    }
    return llvm::Error::success();
}

void LazyEngine::addPublishHook(PublishHook hook) {
    if (started_.load()) {
        std::fprintf(stderr,
                     "%sinternal error: a publication hook was added after start() began "
                     "(the hook list is read without a lock, HEAP_105)\n",
                     options_.fatalPrefix.c_str());
        std::fflush(nullptr);
        std::abort();
    }
    if (hook)
        publishHooks_.push_back(std::move(hook));
}

llvm::Error LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered) {
    auto refuse = [unit](const std::string &why) {
        return llvm::createStringError(std::errc::invalid_argument,
                                       "tier-1 object of unit %u refused: %s (HEAP_105)", unit,
                                       why.c_str());
    };
    // Before start() returned nothing is tiered: the loading thread links
    // packed, and the stub block may not exist yet.
    if (!loaded_.load())
        return refuse("the engine has not started");
    std::lock_guard<std::mutex> lock(linkMutex_);
    // Whether this engine can publish hot at all. Without the option the
    // barrier is registered here, late: it is needed only before the first
    // redirect.
    if (hotPublication_.load() == HotPublication::Off)
        hotPublication_ = CoreSync::registerProcess() ? HotPublication::Ready
                                                      : HotPublication::NoMembarrier;
    switch (hotPublication_.load()) {
    case HotPublication::Ready:
        break;
    case HotPublication::NoMembarrier:
        return refuse("membarrier SYNC_CORE is not available, so no core can be made to see the new "
                      "code before a slot names it");
    case HotPublication::UnwinderUnlocked:
        return refuse("the public libunwind has no FDE-cache lock (ECO_PUBLIC_UNWIND_LOCKED), so "
                      "unwind data cannot be registered beside a stack walk");
    case HotPublication::Platform:
    case HotPublication::Off:
        return refuse("hot publication is built for Linux x86-64 only");
    }
    if (unit == dataUnitId())
        return refuse("the data unit has no tier 1");
    if (unit >= plan_.units.size())
        return refuse("no such unit");
    const Unit &u = plan_.units[unit];
    if (u.pinned)
        return refuse("a pinned unit is never lowered again (CGEN_107)");
    // Exact under the link lock: tier-0 publication holds it too.
    for (uint32_t member : u.members)
        if (stubs_->slotValue(member) == stubs_->lazyEntryAddress(member))
            return refuse("the unit is not published (the slot of " +
                          plan_.index.functions[member].name + " holds its lazy entry)");
    if (hot_[unit])
        return refuse("the unit was already published hot");
    if (!lowered.object)
        return refuse("the lowering has no object");
    if (!lowered.abiStable)
        return refuse("the lowering is not abiStable (CGEN_107)");
    if (!lowered.moreObjects.empty())
        return refuse("a tier-1 lowering is one object");
    if (lowered.bodies.size() != u.members.size())
        return refuse("the lowering has " + std::to_string(lowered.bodies.size()) +
                      " bodies and the unit " + std::to_string(u.members.size()) + " members");
    for (size_t k = 0; k < u.members.size(); ++k)
        if (lowered.bodies[k] != kHotBodyPrefix + plan_.index.functions[u.members[k]].name)
            return refuse("body " + lowered.bodies[k] + " is not " + kHotBodyPrefix +
                          plan_.index.functions[u.members[k]].name);
    // No object references a body, of either tier, that it does not define
    // (CGEN_106, CGEN_107), then the per-unit symbol check and the GC-leaf
    // ledger, as `linkAndPublish`.
    std::vector<std::string> outside;
    for (const std::string &n : lowered.externalNames) {
        if (llvm::StringRef(n).starts_with(kLazyBodyPrefix) ||
            llvm::StringRef(n).starts_with(kHotBodyPrefix))
            return refuse("the object references " + n +
                          ", a body it does not define (CGEN_106, CGEN_107)");
        // Tier-1 code never counts (CGEN_108).
        if (llvm::StringRef(n).starts_with(kUnitCounterPrefix))
            return refuse("the object references the counter " + n +
                          ": a tier-1 object carries no counter (CGEN_108)");
        // And carries no swap check; it names the transfer area only when it
        // has loop entries, in a run with loop swapping (CGEN_109).
        if (llvm::StringRef(n).starts_with(kSwapWordPrefix) ||
            llvm::StringRef(n).starts_with(kLoopEntryPrefix) || n == kSwapRequestsName ||
            n == kSwapWaitName)
            return refuse("the object references " + n +
                          ": a tier-1 object carries no swap check and references no loop entry "
                          "(CGEN_109)");
        if (n == kSwapAreaName) {
            if (lowered.swap.empty() || !swapPage_)
                return refuse("the object references the transfer area and has no loop entries "
                              "(CGEN_109)");
            continue;
        }
        if (!programNames_.contains(n) &&
            !(llvm::StringRef(n).starts_with("__eco_slot.") &&
              plan_.index.byName.contains(llvm::StringRef(n).drop_front(11))))
            outside.push_back(n);
    }
    if (llvm::Error err = jit_->checkUnitSymbols(outside))
        return refuse(oneLine(llvm::toString(std::move(err))));
    // A leaf declaration of an unstamped owner would skip a safepoint, and so
    // would a tier-1 body that can collect where its tier-0 body could not:
    // units linked since may call it without one.
    if (llvm::Error err = ledger_.check(lowered.gcReport))
        return refuse(oneLine(llvm::toString(std::move(err))));
    if (llvm::Error err = ledger_.checkRelower(lowered.gcReport))
        return refuse(oneLine(llvm::toString(std::move(err))));
    // The slab's reserve. Exact under the link lock: only links take slab.
    auto need = jit_->slabNeed(*lowered.object, LinkPlacement::FreshPages);
    if (!need)
        return refuse(oneLine(llvm::toString(need.takeError())));
    if (const uint64_t freeBytes = jit_->codeSlab().freeBytes(); freeBytes < *need + kTierSlabReserve)
        return refuse(std::string(kTierSlabReserveRefusal) + "the code slab has " +
                      std::to_string(freeBytes) + " bytes free, and the link of up to " +
                      std::to_string(*need) + " bytes must leave " + std::to_string(kTierSlabReserve) +
                      " (kTierSlabReserve)");

    // The object's hash for the unit log, before the link takes the buffer.
    const std::string sha = log_ ? objectHash(lowered.object->getBuffer()) : std::string();
    if (options_.tierSeam)
        (void)options_.tierSeam(TierSeam::HotBeforeLink, unit, &lowered);
    // Loop swapping (HEAP_107): the unit is armed only when its tier-1
    // object has loop entries and its swap facts equal those of its tier-0
    // object (the same loops, numbered the same, with the same live-ins).
    // Otherwise the object is published as any tier-1 object and its
    // entries, if any, are dead code. After the seam, which a test uses to
    // alter the facts.
    // Under the lazy modes (HEAP_108) a unit object has no entries and
    // nothing of this applies: its loops are wanted after the stores.
    const bool swapKnown = unit < swapFacts_.size() && !loopSites_;
    const bool swapAny = !lowered.swap.empty() || (swapKnown && !swapFacts_[unit].empty());
    bool arm = swapKnown && swapPage_ && !lowered.swap.empty() && lowered.swap == swapFacts_[unit];

    // From here on the order is HEAP_105's. Running out of memory is not a
    // refusal any more: an exception would skip the returns that close the
    // slab's link window, so it ends the run as a late failure does.
    try {
        // 1. The link on fresh pages: relocation, unwind registration, the
        // stack map section, the object listeners. A failure leaves no
        // definition and the window closed.
        auto object = jit_->linkObject(std::move(lowered.object), lowered.bodies,
                                       LinkPlacement::FreshPages);
        if (!object)
            return refuse("the link failed: " + oneLine(llvm::toString(object.takeError())));
        if (options_.tierSeam)
            (void)options_.tierSeam(TierSeam::HotAfterLink, unit, &lowered);
        // 2. The ledger: the unit's leaf declarations (its definitions are tier 0's).
        ledger_.commitRelower(lowered.gcReport);
        // 3. Every member's tier-1 body address, before any store.
        llvm::StringMap<uint64_t> where;
        for (const JitSymbol &s : object->symbols)
            where[s.name] = s.address;
        std::vector<uint64_t> bodies(u.members.size(), 0);
        for (size_t k = 0; k < u.members.size(); ++k) {
            auto it = where.find(lowered.bodies[k]);
            if (it == where.end() || !jit_->codeSlab().contains(it->second))
                // Linked, but a body cannot be found: the object stays in
                // the slab and nothing points into it.
                return refuse("the linked object has no address for " + lowered.bodies[k]);
            bodies[k] = it->second;
        }
        // The swap table (HEAP_107): every entry's address, by site number,
        // complete before the unit's swap word names it.
        std::unique_ptr<uint64_t[]> swapTable;
        if (arm) {
            swapTable = std::make_unique<uint64_t[]>(lowered.swap.entries.size());
            for (size_t k = 0; k < lowered.swap.entries.size() && arm; ++k) {
                auto it = where.find(lowered.swap.entries[k]);
                arm = it != where.end() && jit_->codeSlab().contains(it->second);
                if (arm)
                    swapTable[k] = it->second;
            }
        }
        if (swapAny && !arm) {
            swapRefused_.fetch_add(1, std::memory_order_relaxed);
            if (options_.verbose && options_.tierSwap != TierSwap::Check)
                std::fprintf(stderr, "%stier: swap: %s not armed: its tier-0 and tier-1 loop plans differ\n",
                             options_.fatalPrefix.c_str(), headName(unit));
        }
        // The unit log's rows of the tier-1 object (HEAP_106): its members'
        // bodies with tier 1, repeating the function indices, and the object
        // as kind `hot`.
        if (log_) {
            llvm::StringMap<uint64_t> sizes;
            for (const JitSymbol &s : object->symbols)
                sizes[s.name] = s.size;
            for (size_t k = 0; k < u.members.size(); ++k)
                log_->row(UnitLog::Code, "%u,%" PRIx64 ",%" PRIu64 ",1\n", u.members[k], bodies[k],
                          sizes.lookup(lowered.bodies[k]));
            auto [cs, csize] = span(object->code);
            auto [ds, dsize] = span(object->data);
            log_->row(UnitLog::Objects,
                      "hot,%u,%" PRIx64 ",%" PRIu64 ",%" PRIx64 ",%" PRIu64 ",%.6f,%s\n", unit, cs,
                      csize, ds, dsize, log_->seconds(monotonicNs()), sha.c_str());
        }
        // 4. The publication hooks.
        if (!publishHooks_.empty()) {
            const auto [codeLo, codeHi] = bounds(object->code);
            for (const PublishHook &hook : publishHooks_)
                hook(unit, 1, codeLo, codeHi);
        }
        if (hotBody_)
            for (size_t k = 0; k < u.members.size(); ++k)
                hotBody_[u.members[k]].store(bodies[k], std::memory_order_release);
        if (options_.tierSeam && options_.tierSeam(TierSeam::HotBeforeStores, unit, &lowered))
            return llvm::Error::success();
        // 5. The barrier: every core passes a point after all the writes
        // above before a slot can lead the mutator to the new code.
        CoreSync::beforeRedirect();
        // 6. The stores. Nothing from here on can fail. Under the swap mode
        // `Only` (a test leg) the slots keep their tier-0 bodies.
        hot_[unit] = 1;
        if (!slotsKept())
            for (size_t k = 0; k < u.members.size(); ++k)
                stubs_->redirect(u.members[k], bodies[k]);
        // The lazy modes (HEAP_108): the want, once per loop word of the
        // unit's tier-0 sites (not under `LazyCheck`), then the site joins the
        // monitor's list.
        if (loopScanner_ && options_.tierSwap != TierSwap::LazyCheck && unit < swapFacts_.size()) {
            const size_t n = swapFacts_[unit].entries.size();
            for (uint32_t k = 0; k < n; ++k) {
                swapPage_->wantLoop(unit, k, loopRequestAfter_);
                loopScanner_->add({unit, k, siteBase_[unit] + k});
            }
            loopWanted_.fetch_add(n, std::memory_order_relaxed);
        }
        // 7. The swap word (HEAP_107): one release store, after everything a
        // swap site reaches is linked, registered and past the barrier. The
        // table lives until the engine is destroyed.
        if (arm) {
            const uint64_t *table = swapTable.get();
            swapTables_[unit] = std::move(swapTable);
            swapPage_->arm(unit, table);
            swapArmed_.fetch_add(1, std::memory_order_relaxed);
        }
    } catch (const std::bad_alloc &) {
        reportFatal(plan_.index.functions[u.members[0]].name,
                    "out of memory while linking its unit's tier-1 object");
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
    const uint64_t body = stubs_->slotValue(i);
    // The evidence that tier-1 code runs (HEAP_106): a first call after main
    // that enters a tier-1 body; in sync mode every first call of a unit of
    // the set must.
    if (hotBody_ && mainStartedFlag_.load(std::memory_order_relaxed)) {
        if (body != 0 && body == hotBody_[i].load(std::memory_order_acquire))
            tierEntries_.fetch_add(1, std::memory_order_relaxed);
        else if (options_.tierSync && tierEligible_[unit] &&
                 // Under the swap modes `Only` and `LazyOnly` every first call enters tier 0.
                 !slotsKept() &&
                 (tierSelected_.empty() || tierSelected_[unit]) &&
                 scheduler_->tierState(unit) != TierState::Abandoned)
            tierFirstCallsTier0_.fetch_add(1, std::memory_order_relaxed);
    }
    return reinterpret_cast<void *>(body);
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
    if (options_.moduleLoad)   // a test host's hold (A5) opens once main has started
        options_.moduleLoad->mainStarted();
    // Hot detection first (SYS_014), on the mutator: whether the source runs
    // is known before the scheduler queues anything for after main.
    if (hotMonitor_ && tierOn_.load()) {
        std::string why;
        if (hotMonitor_->start(why)) {
            mainNs_ = hotMonitor_->startedNs();
            // Either detector: a sampler that cannot start leaves the run on
            // counting alone (CGEN_108).
            if (eitherSource_ && !eitherSource_->sampling()) {
                tierSamplingOffDetail_ = eitherSource_->sampleOff();
                if (options_.verbose)
                    std::fprintf(stderr, "%stier: sampling off (%s), counting alone\n",
                                 options_.fatalPrefix.c_str(), tierSamplingOffDetail_.c_str());
            }
        } else {
            tierOffDetail_ = why;
            // Forced mode needs no detection: tiering goes on without it.
            if (options_.tierHotNs != 0 && !options_.tierSync)
                stopTiering(TierOff::Timer);
            else if (options_.verbose)
                std::fprintf(stderr, "%stier: sampling off (timer)\n", options_.fatalPrefix.c_str());
        }
    }
    // From here on a tier job may use the cache (JITC_001): before the
    // scheduler is told, because sync mode tiers the units published before
    // main inside that call.
    tierLookupsOpen_.store(true, std::memory_order_release);
    // The wait mode (HEAP_108): a requesting back edge waits for its entry
    // only when the monitor runs to see the request.
    if (loopWait_ && swapPage_ && hotMonitor_ && hotMonitor_->startedNs() != 0) {
        swapPage_->setWait(true);
        loopWaitOn_ = true;
    }
    scheduler_->markMainStarted();
    mainStartedFlag_.store(true, std::memory_order_relaxed);
    // The host enters main through eco_main's stub: when its unit is already
    // hot (sync mode), main itself starts in tier-1 code.
    if (hotBody_ && !slotsKept())
        if (auto it = plan_.index.byName.find("eco_main"); it != plan_.index.byName.end())
            if (scheduler_->tierState(plan_.index.functions[it->second].unit) == TierState::Hot)
                tierEntries_.fetch_add(1, std::memory_order_relaxed);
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

LazyTotals LazyEngine::totals() const {
    LazyTotals t = scheduler_->totals();
    if (hotSource_) {
        const HotSourceTotals h = hotSource_->totals();
        t.tierSamples = h.samples;
        t.tierSampledNs = h.sampledNs;
        t.tierSamplesDropped = h.dropped;
    }
    t.tierEntries = tierEntries_.load(std::memory_order_relaxed);
    t.tierFirstCallsTier0 = tierFirstCallsTier0_.load(std::memory_order_relaxed);
    t.tierSwapSites = swapSitesLinked_.load(std::memory_order_relaxed);
    t.tierSwapUnits = swapUnitsLinked_.load(std::memory_order_relaxed);
    t.tierSwapArmed = swapArmed_.load(std::memory_order_relaxed);
    t.tierSwapRefused = swapRefused_.load(std::memory_order_relaxed);
    if (swapPage_)
        for (uint32_t u = 0; u < swapPage_->units(); ++u)
            if (swapSites_[u])
                t.tierSwaps += swapPage_->transfers(u);
    t.tierLoopWanted = loopWanted_.load(std::memory_order_relaxed);
    t.tierLoopRequested = loopRequested_.load(std::memory_order_relaxed);
    t.tierLoopTextBytes = loopTextBytes_.load(std::memory_order_relaxed);
    if (runProf_) {
        const RunProf &r = *runProf_;
        t.runProfRecords = r.records.load();
        t.runProfRuns = r.runs.load();
        t.runProfPredicted = r.predictedCount.load();
        t.runProfSeeded = r.seeded.load();
        t.runProfSnapshots = r.snapshots.load();
        t.runProfUnits = r.published.load();
        t.runProfJoinNs = (uint64_t)r.joinNs.load();   // 0: not joined
        if (countSource_)
            t.runProfLowBarVerdicts = countSource_->lowBarVerdicts();
    }
    return t;
}

void LazyEngine::stopHotDetection(bool writeLog) {
    if (!hotMonitor_)
        return;
    std::lock_guard<std::mutex> lock(hotStopMutex_);
    // The timer goes first, then the monitor makes its last round and is
    // joined (HotMonitor::stop). Idempotent.
    const bool ran = hotMonitor_->startedNs() != 0;
    hotMonitor_->stop();
    if (!writeLog || !log_ || !ran || hotLogWritten_)
        return;
    hotLogWritten_ = true;
    HotLog hot;
    hotSource_->describe(hot);
    // The state is the unit's tier state as the run ends (HEAP_106).
    HotMonitor *monitor = hotMonitor_.get();
    UnitScheduler *scheduler = scheduler_.get();
    log_->writeHot(formatHotCsv(hot, *monitor, mainNs_.load(), [scheduler](uint32_t unit) {
        return tierStateName(scheduler->tierState(unit));
    }));
    // The run profile (JitRunProfile, Design 11): one row per unit published with its key.
    if (runProf_) {
        const RunProf &r = *runProf_;
        const int64_t main = mainNs_.load();
        std::string csv = "# eco-run run profile v1 runprof=" + std::string(rp::runProfileModeName(r.mode)) +
                          " runprof_use=" + rp::runProfileUseName(runProfileUse()) +
                          " runprof_runs=" + std::to_string(r.runs.load()) +
                          " runprof_records=" + std::to_string(r.records.load()) +
                          " runprof_predicted=" + std::to_string(r.votesOwner ? r.votesOwner->size() : 0) +
                          " runprof_seeded=" + std::to_string(r.seeded.load()) +
                          " runprof_snapshots=" + std::to_string(r.snapshots.load()) +
                          " runprof_join_s=" +
                          (r.joinNs.load() ? std::to_string((double)r.joinNs.load() / 1e9) : std::string("-")) + "\n";
        csv += "unit,predicted,verdict,class,first_s,hot_s,tier_state\n";
        for (uint32_t u = 0; u < r.units; ++u) {
            if (!r.ready[u].load(std::memory_order_acquire))
                continue;
            const int64_t over = monitor->overAt(u);
            const bool low = countSource_ && countSource_->lowBarVerdict(u);
            char buf[160];
            std::snprintf(buf, sizeof buf, "%u,%d,%s,%s,%.6f,", u, (int)r.predicted[u].load(),
                          over ? "hot" : "-", over ? (low ? "B" : "A") : "",
                          r.firstNs[u] > main ? (double)(r.firstNs[u] - main) / 1e9 : 0.0);
            csv += buf;
            if (over)
                csv += std::to_string((double)(over - main) / 1e9);
            csv += std::string(",") + tierStateName(scheduler->tierState(u)) + "\n";
        }
        log_->writeExtra("runprof.csv", csv);
    }
    // The tier-0 profile (CGEN_112): one row per unit with a layout, from its
    // tier job's snapshot (`read` tier) or, for a unit that never tiered,
    // from one taken now (`read` exit).
    if (!profiling_.empty() && profileArena_) {
        std::string csv = "unit,functions,matched,mismatch,sites,armed,arms,emitted,inlined,fallback,void,read\n";
        for (uint32_t u = 0; u < profileRecords_.size(); ++u) {
            bool atExit = false;
            {
                std::lock_guard<std::mutex> plock(profileMutex_);
                if (!profileRecords_[u].linked)
                    continue;
                atExit = !profileRecords_[u].read;
            }
            if (atExit)
                readProfile(u, /*byTier=*/false);
            std::lock_guard<std::mutex> plock(profileMutex_);
            const ProfileRecord &rec = profileRecords_[u];
            const ProfileStats &st = rec.stats;
            csv += std::to_string(u) + "," + std::to_string(st.functions) + "," + std::to_string(rec.applied.matched) +
                   "," + std::to_string(rec.applied.mismatch) + "," + std::to_string(st.sites) + "," +
                   std::to_string(st.sitesArmed) + "," + std::to_string(st.arms) + "," +
                   std::to_string(rec.applied.armsEmitted) + "," + std::to_string(rec.applied.armsInlined) +
                   "," + (rec.fallbackHit ? "hit" : rec.fallbackLooked ? "miss" : "none") + "," +
                   (rec.isVoid ? "1" : "0") + "," + (atExit ? "exit" : "tier") + "\n";
        }
        log_->writeExtra("profile.csv", csv);
        log_->writeExtra("feedback.txt", feedbackDump());
    }
}

std::string LazyEngine::feedbackDump() const {
    // One block per unit whose profile was read (P3.5's diagnosis, Design
    // 5a): `unit <u> <head> read <tier|exit> count <counter word at the
    // snapshot> over_ns <verdict - main> snap_ns <snapshot - main>`, the
    // layout as `l <line>` (the facts' `profile` lines), `w <words>`, the
    // canonical text as `t <line>` and `d <digest|->`, then `end`.
    std::string out = "# eco-run feedback v2 min=" +   // v2 (U20): sites only, no edges
                      std::to_string(options_.tierProfileMin < 0 ? (int64_t)kTierSiteSamplesMin
                                                                 : options_.tierProfileMin) +
                      "\n";
    const int64_t mainNs = mainNs_.load();
    std::lock_guard<std::mutex> plock(profileMutex_);
    for (uint32_t u = 0; u < profileRecords_.size(); ++u) {
        const ProfileRecord &rec = profileRecords_[u];
        if (!rec.linked || !rec.read)
            continue;
        const int64_t over = hotMonitor_ ? hotMonitor_->overAt(u) : 0;
        out += "unit " + std::to_string(u) + " " + plan_.index.functions[plan_.units[u].members[0]].name +
               " read " + (rec.byTier ? "tier" : "exit") + " count " + std::to_string(rec.snapCount) +
               " over_ns " + std::to_string(over ? over - mainNs : -1) + " snap_ns " +
               std::to_string(rec.snapNs ? rec.snapNs - mainNs : -1) + " void " + (rec.isVoid ? "1" : "0") +
               "\n";
        out += "l words " + std::to_string(rec.layout.words) + " skipped " + std::to_string(rec.layout.skipped) +
               "\n";
        for (const ProfileFunction &f : rec.layout.functions) {
            out += "l f " + std::to_string(f.member) + " " + f.hash + " " + std::to_string(f.blocks) + " " +
                   (f.lost ? "1" : "0") + "\nl e";
            for (const ProfileSite &site : f.sites) {   // as the facts write them
                out += " s" + std::to_string(site.ordinal) + ":" + std::to_string(site.n);
                if (site.word >= 0)
                    out += "@" + std::to_string(site.word);
                if (site.lost)
                    out += "!";
            }
            out += "\n";
        }
        out += "w";
        for (uint64_t w : rec.snapWords)
            out += " " + std::to_string(w);
        out += "\n";
        if (rec.feedback) {
            llvm::StringRef text = rec.feedback->text;
            while (!text.empty()) {
                auto [line, rest] = text.split('\n');
                out += "t " + line.str() + "\n";
                text = rest;
            }
        }
        out += "d " + (rec.feedback ? rec.feedback->digest : std::string("-")) + "\nend\n";
    }
    return out;
}

ProfileSummary LazyEngine::profileSummary() const {
    ProfileSummary out;
    std::lock_guard<std::mutex> plock(profileMutex_);
    for (const ProfileRecord &rec : profileRecords_) {
        if (!rec.linked)
            continue;
        ++out.units;
        out.voidUnits += rec.isVoid;
        if (!rec.read || !rec.byTier)   // the tier job's read, not the unit log's at exit
            continue;
        ++out.read;
        out.functions += rec.stats.functions;
        out.withFeedback += rec.feedback != nullptr;
        out.tierHits += rec.feedback && rec.tierHit;
        out.matched += rec.applied.matched;
        out.mismatch += rec.applied.mismatch;
        out.sites += rec.stats.sites;
        out.sitesFed += rec.stats.sitesFed;
        out.sitesArmed += rec.stats.sitesArmed;
        out.arms += rec.stats.arms;
        out.armsEmitted += rec.applied.armsEmitted;
        out.armsInlined += rec.applied.armsInlined;
        out.fallbackLookups += rec.fallbackLooked;
        out.fallbackHits += rec.fallbackHit;
    }
    return out;
}

uint64_t LazyEngine::profileBlock(uint32_t unit) const {
    return profileBlocks_ && unit < profiling_.size() ? profileBlocks_[unit].load(std::memory_order_acquire) : 0;
}

ProfileLayout LazyEngine::profileLayout(uint32_t unit) const {
    std::lock_guard<std::mutex> plock(profileMutex_);
    return unit < profileRecords_.size() ? profileRecords_[unit].layout : ProfileLayout();
}

std::shared_ptr<const UnitFeedback> LazyEngine::profileFeedback(uint32_t unit) const {
    std::lock_guard<std::mutex> plock(profileMutex_);
    return unit < profileRecords_.size() ? profileRecords_[unit].feedback : nullptr;
}

void LazyEngine::readProfile(uint32_t unit, bool byTier) {
    std::lock_guard<std::mutex> plock(profileMutex_);
    if (unit >= profileRecords_.size())
        return;
    ProfileRecord &rec = profileRecords_[unit];
    if (!rec.linked || rec.read)
        return;
    rec.read = true;
    rec.byTier = byTier;
    const uint64_t block = profileBlocks_[unit].load(std::memory_order_acquire);
    if (!rec.isVoid && rec.layout.words == 0) {   // every site lost: counted, no feedback
        (void)quantiseProfile(rec.layout, {}, 1, &rec.stats);
        return;
    }
    if (rec.isVoid || !block)
        return;
    const uint64_t count = counterPage_ ? counterPage_->read(unit) : 0;
    const std::vector<uint64_t> words = snapshotProfile(block, rec.layout.words);
    const uint64_t min = options_.tierProfileMin < 0 ? kTierSiteSamplesMin : (uint64_t)options_.tierProfileMin;
    const DescriptorNames *names =
        descNamesReady_.load(std::memory_order_acquire) ? &descNames_ : nullptr;
    rec.feedback = quantiseProfile(rec.layout, words, min, &rec.stats, names);
    if (log_) {   // the unit log's feedback.txt (P3.5, Design 5a)
        rec.snapWords = words;
        rec.snapCount = count;
        rec.snapNs = monotonicNs();
    }
}

SpeculationNote LazyEngine::speculationNote(uint32_t unit) const {
    return scheduler_->speculationNote(unit);
}

void LazyEngine::finishForExit() {
    // A5 (JITC_003's exit rule): a background load not started never runs; a parse in progress
    // ends first. Before anything waits for work that may wait on the module's latch.
    if (options_.moduleLoad)
        options_.moduleLoad->stopForExit();
    if (!scheduler_)
        return;
    // A test host's drain (HEAP_106): the tier queues empty before anything
    // is cancelled, so the exit path sees every tier-up land.
    bool drainTimedOut = false;
    const bool firstCall = !exitNoted_.exchange(true);
    // Under a counting detector (CGEN_108) a drain first takes the counts as
    // the program left them: the monitor makes its last round here, so every
    // unit at or above the threshold at exit has its verdict and is queued
    // before the drain waits, however short the program was. (The sampler
    // alone keeps its order: it stops after the drain, below. With either
    // detector the sample timer stops here too, which is before the
    // scheduler closes, as SYS_014 asks.)
    if (firstCall && options_.tierDrainLimit.count() > 0 && !counting_.empty())
        stopHotDetection(/*writeLog=*/false);
    if (firstCall && options_.tierDrainLimit.count() > 0 &&
        !scheduler_->waitTierIdle(options_.tierDrainLimit)) {
        drainTimedOut = true;
        std::fprintf(stderr, "%stier test: drain timed out\n", options_.fatalPrefix.c_str());
    }
    // SYS_014: the sample timer and then the monitor stop before anything
    // else, so no unit is queued while the scheduler closes.
    stopHotDetection(/*writeLog=*/false);
    const int64_t startNs = monotonicNs();
    const ExitWait w = scheduler_->finishForExit();
    // Then the unit log gets its `hot.csv`, with each unit's final tier state.
    stopHotDetection(/*writeLog=*/true);
    if (log_ && w.first && options_.speculate != SpeculatePolicy::Off) {
        const int64_t endNs = startNs + std::chrono::duration_cast<std::chrono::nanoseconds>(w.wait).count();
        log_->row(UnitLog::Events, "-4,exit,%" PRId64 ",%.6f,,,,%.6f,%u,%" PRIu64 ",none,exit\n",
                  currentTid(), log_->seconds(startNs), log_->seconds(endNs), w.jobsWaited,
                  w.heldBytesDropped);
    }
    if (!w.first)
        return;
    // What tiering came to: the unit log's `tier-check` row when tiering ran,
    // and the process-wide record a host's check reads after the engine is
    // gone.
    const LazyTotals t = totals();
    if (log_ && t.tierPolicy)
        log_->row(UnitLog::Events,
                  "-5,tier-check,,%.6f,,,,,,,none,entries=%" PRIu64 " first_calls_tier0=%" PRIu64
                  " published=%u\n",
                  log_->seconds(monotonicNs()), t.tierEntries, t.tierFirstCallsTier0,
                  t.tierPublished);
    // Only with loop swapping (CGEN_109): what it came to; under the lazy
    // modes (HEAP_108) also what the loop entries came to.
    if (log_ && t.tierPolicy && !swapSites_.empty()) {
        char loops[512] = "";
        if (loopSites_)
            std::snprintf(loops, sizeof loops,
                          " wanted=%" PRIu64 " requested=%" PRIu64 " queued=%u lowered=%u loop_armed=%u"
                          " loop_refused=%u loop_failed=%u loop_cancelled=%u loop_abandoned=%u loop_ns=%" PRIu64
                          " latency_ns_sum=%" PRIu64 " latency_ns_max=%" PRIu64 " loop_text=%" PRIu64,
                          t.tierLoopWanted, t.tierLoopRequested, t.tierLoopQueued, t.tierLoopLowered,
                          t.tierLoopArmed, t.tierLoopRefused, t.tierLoopFailed, t.tierLoopCancelled,
                          t.tierLoopAbandoned, t.tierLoopNs, t.tierLoopLatencyNsSum, t.tierLoopLatencyNsMax,
                          t.tierLoopTextBytes);
        log_->row(UnitLog::Events,
                  "-6,tier-swap,,%.6f,,,,,,,none,mode=%s swap_sites=%" PRIu64
                  " swap_units=%u armed=%u refused=%u swaps=%" PRIu64 "%s\n",
                  log_->seconds(monotonicNs()), tierSwapName(options_.tierSwap), t.tierSwapSites,
                  t.tierSwapUnits, t.tierSwapArmed, t.tierSwapRefused, t.tierSwaps, loops);
        // Per unit with an armed entry: its transfers and armed entries
        // (the measurement's waste: entries armed in a unit that never
        // transferred).
        if (loopSites_ && swapPage_) {
            std::vector<uint32_t> armedIn(plan_.units.size(), 0);
            {
                std::lock_guard<std::mutex> lock(entryMutex_);
                for (const auto &[site, job] : entryJobs_)
                    if (job.armedNs)
                        if (const uint32_t u = siteOf(site).first; u < armedIn.size())
                            ++armedIn[u];
            }
            for (uint32_t u = 0; u < armedIn.size(); ++u)
                if (armedIn[u])
                    log_->row(UnitLog::Events,
                              "%u,tier-transfers,,%.6f,,,,,,,none,transfers=%" PRIu64 " armed=%u\n", u,
                              log_->seconds(monotonicNs()), swapPage_->transfers(u), armedIn[u]);
        }
    }
    TierTestSnapshot snap;
    snap.filled = true;
    snap.ran = t.tierPolicy != 0;
    snap.mainStarted = mainStartedFlag_.load();
    snap.sync = options_.tierSync;
    snap.drained = options_.tierDrainLimit.count() > 0;
    snap.drainTimedOut = drainTimedOut;
    snap.selection = options_.tierSelect.kind != TierSelection::Kind::All;
    snap.eligible = tierEligibleCount_;
    snap.queued = t.tierQueued;
    snap.published = t.tierPublished;
    snap.abandoned = t.tierAbandoned;
    snap.cancelled = t.tierCancelled;
    snap.entries = t.tierEntries;
    snap.firstCallsTier0 = t.tierFirstCallsTier0;
    snap.swap = tierSwap();
    snap.swapSites = t.tierSwapSites;
    snap.swapUnits = t.tierSwapUnits;
    snap.swapArmed = t.tierSwapArmed;
    snap.swapRefused = t.tierSwapRefused;
    snap.swaps = t.tierSwaps;
    snap.loopWanted = t.tierLoopWanted;
    snap.loopRequested = t.tierLoopRequested;
    snap.loopLowered = t.tierLoopLowered;
    snap.loopArmed = t.tierLoopArmed;
    snap.loopRefused = t.tierLoopRefused;
    snap.loopFailed = t.tierLoopFailed;
    snap.loopWait = loopWaitOn_;
    snap.loopNotArmed = t.tierLoopRequested - std::min<uint64_t>(t.tierLoopRequested, t.tierLoopArmed);
    setTierTestSnapshot(snap);
}

TierState LazyEngine::tierState(uint32_t unit) const { return scheduler_->tierState(unit); }

void LazyEngine::stopTiering(TierOff why) {
    tierOff_ = why;
    tierOn_ = false;
    if (scheduler_)
        scheduler_->stopTiering();
}

void LazyEngine::logTierRow(uint32_t unit, const char *outcome) {
    if (!log_)
        return;
    const TierRecord &r = tierRecords_[unit];
    auto cell = [&](const std::atomic<int64_t> &ns, char *buf, size_t size) {
        const int64_t v = ns.load(std::memory_order_relaxed);
        if (v)
            std::snprintf(buf, size, "%.6f", log_->seconds(v));
        else
            buf[0] = 0;
    };
    char hot[32], start[32], lowered[32], published[32], thread[16] = "";
    cell(r.hotNs, hot, sizeof hot);
    cell(r.startNs, start, sizeof start);
    cell(r.loweredNs, lowered, sizeof lowered);
    cell(r.publishedNs, published, sizeof published);
    if (const int n = r.thread.load(std::memory_order_relaxed); n >= 0)
        std::snprintf(thread, sizeof thread, "%d", n);
    log_->row(UnitLog::Events, "%u,tier,,%s,%s,%s,%s,,%s,%" PRIu64 ",%s,%s\n", unit, hot, start,
              lowered, published, thread, r.objectBytes.load(std::memory_order_relaxed),
              cacheColumn(r.cache.load(std::memory_order_relaxed)), outcome);
}

void LazyEngine::noteTierAbandoned(uint32_t unit, const std::string &reason) {
    if (options_.verbose)
        std::fprintf(stderr, "%stier: abandoned %s: %s\n", options_.fatalPrefix.c_str(),
                     headName(unit), reason.c_str());
}

namespace {
// Whether two levels' split facts are the same set.
bool sameFactsParams(const SplitFactsParams &a, const SplitFactsParams &b) {
    return a.imports == b.imports && a.leafMaxOps == b.leafMaxOps && a.soloThreshold == b.soloThreshold;
}
} // namespace

const char *tierFactsSourceName(TierFactsSource s) {
    switch (s) {
    case TierFactsSource::None: return "none";
    case TierFactsSource::Base: return "base";
    case TierFactsSource::Built: return "built";
    case TierFactsSource::Loaded: return "loaded";
    }
    return "?";
}

void LazyEngine::setTierFactsSink(std::function<void(std::string)> sink) {
    std::lock_guard<std::mutex> lock(tierFactsSinkMutex_);
    tierFactsSink_ = std::move(sink);
    if (tierFactsSink_ && !tierFactsPending_.empty())
        tierFactsSink_(std::move(tierFactsPending_));
    tierFactsPending_.clear();
}

bool LazyEngine::prepareTier(const std::atomic<bool> &cancel) {
    const SplitFactsParams tp = splitFactsParamsForLevel(kTierUpLevel);
    if (sameFactsParams(tp, splitFactsParamsForLevel(lowering_.optLevel))) {
        tierFactsUsed_ = facts_.get();
        tierFactsSource_.store(TierFactsSource::Base, std::memory_order_release);
        return true;
    }
    // Serial, on this (tier) thread at its priority, and cancellable: the
    // build reads the frozen module beside the units other threads clone.
    // It is no unit's work, so it is named for the host's crash report
    // (SYS_011) the way a tier job is; the mark ends on every path.
    struct FactsMark {
        const CompileThreadHooks &hooks;
        explicit FactsMark(const CompileThreadHooks &h) : hooks(h) {
            tlLoweringReason = LowerReason::TierUp;
            if (hooks.unitBegins)
                hooks.unitBegins(kTierSplitFactsName);
        }
        ~FactsMark() {
            if (hooks.unitEnds)
                hooks.unitEnds();
            tlLoweringReason = LowerReason::Start;
        }
    } mark(options_.compileThreadHooks);
    std::string why;
    try {
        // A5: after the background load's latch, on this tier thread.
        auto mod = sourceModule();
        if (!mod) {
            if (options_.verbose)
                std::fprintf(stderr, "%stier: stopped (tier split facts: %s)\n",
                             options_.fatalPrefix.c_str(), oneLine(llvm::toString(mod.takeError())).c_str());
            return false;
        }
        // Tiering 12, A5 (S9): the program set's item, decoded only now that a unit is hot in
        // this run (HEAP_106). A bad item is reported (the cache removes it) and the facts are
        // built as without it.
        const uint64_t workStart = monotonicNs();
        if (std::unique_ptr<llvm::MemoryBuffer> item = std::move(options_.cachedTierFacts)) {
            auto loaded = decodeSplitFacts(*mod, item->getBuffer());
            if (loaded) {
                tierFactsWorkNs_.store(monotonicNs() - workStart, std::memory_order_relaxed);
                tierFacts_ = std::move(*loaded);
                tierFactsUsed_ = tierFacts_.get();
                tierFactsSource_.store(TierFactsSource::Loaded, std::memory_order_release);
                return true;
            }
            std::string bad = llvm::toString(loaded.takeError());
            if (options_.tierFactsBad)
                options_.tierFactsBad(bad);
            if (cancel.load(std::memory_order_relaxed))
                return false;
        }
        auto facts = buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold, &cancel,
                                     /*serial=*/true);
        if (facts) {
            tierFacts_ = std::move(*facts);
            tierFactsUsed_ = tierFacts_.get();
            tierFactsWorkNs_.store(monotonicNs() - workStart, std::memory_order_relaxed);
            tierFactsSource_.store(TierFactsSource::Built, std::memory_order_release);
            if (options_.storeTierFacts) {
                std::string bytes = encodeSplitFacts(*tierFacts_);
                std::lock_guard<std::mutex> lock(tierFactsSinkMutex_);
                if (tierFactsSink_)
                    tierFactsSink_(std::move(bytes));
                else
                    tierFactsPending_ = std::move(bytes);
            }
            return true;
        }
        llvm::Error err = facts.takeError();
        if (err.isA<LoweringCancelled>()) {
            llvm::consumeError(std::move(err));
            return false;
        }
        why = oneLine(llvm::toString(std::move(err)));
    } catch (const std::bad_alloc &) {
        why = "out of memory";
    }
    if (options_.verbose)
        std::fprintf(stderr, "%stier: stopped (tier split facts: %s)\n",
                     options_.fatalPrefix.c_str(), why.c_str());
    return false;
}

TierLowerResult LazyEngine::lowerHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                     const std::atomic<bool> *cancel) {
    return tierJob(unit, queuedAt, cancel, /*lookupOnly=*/false);
}

TierLowerResult LazyEngine::lookupHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                      const std::atomic<bool> *cancel) {
    return tierJob(unit, queuedAt, cancel, /*lookupOnly=*/true);
}

bool LazyEngine::fallbackLookup(uint32_t unit, const UnitRequest &request, HeldCacheEntry &entry,
                                LoweredUnit &out) {
    // Only where this run's request may carry feedback at all: ECO_RUN_TIER_PROFILE=off (the
    // profile, and so every arm, off) takes no object built from feedback (CGEN_113).
    if (!options_.tierFeedbackFallback || profiling_.empty() || !options_.manifest)
        return false;
    const std::optional<ProgramManifest::HotFeedback> recorded = options_.manifest->hotFeedback(unit);
    if (!recorded)
        return false;
    // The recorded request's feedback: its key line names the digest only, so a feedback holding
    // just the digest rebuilds the request's key lines exactly. Never lowered: a miss below
    // lowers this run's own request.
    std::shared_ptr<UnitFeedback> fb;
    if (recorded->present) {
        fb = std::make_shared<UnitFeedback>();
        fb->digest = hexOfDigest(recorded->digest);
    }
    if ((fb ? fb->digest : std::string()) == (request.feedback ? request.feedback->digest : std::string()))
        return false;   // this run's own request, whose lookup just missed
    UnitRequest previous = request;
    previous.feedback = std::move(fb);
    // The manifest's entry is used only when the rebuilt request's digest equals the recorded
    // one: the request differs from this run's in its feedback alone.
    const bool hit = manifestLookup(unit, unit, CachedKind::HotUnit, previous, nullptr, entry, out,
                                    /*absent=*/nullptr, /*count=*/false);
    std::lock_guard<std::mutex> plock(profileMutex_);
    if (unit < profileRecords_.size()) {
        profileRecords_[unit].fallbackLooked = true;
        profileRecords_[unit].fallbackHit = hit;
    }
    return hit;
}

TierLowerResult LazyEngine::tierJob(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                    const std::atomic<bool> *cancel, bool lookupOnly) {
    TierRecord &rec = tierRecords_[unit];
    // The scheduler's clock is the log's (CLOCK_MONOTONIC), as the driver's
    // epoch assumes.
    rec.hotNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(queuedAt.time_since_epoch())
                        .count(),
                    std::memory_order_relaxed);
    rec.thread.store(UnitScheduler::currentThreadNumber(), std::memory_order_relaxed);
    setOnCompileThread(true);
    tlLoweringFunction = plan_.index.functions[plan_.units[unit].members[0]].name;
    tlLoweringReason = LowerReason::TierUp;
    tlInUnit = true;
    if (options_.compileThreadHooks.unitBegins)
        options_.compileThreadHooks.unitBegins(headName(unit));
    rec.startNs.store(monotonicNs(), std::memory_order_relaxed);
    // Every path ends here. A job that ends without an object writes its row
    // now; a lowered one when it is linked or dropped.
    auto finish = [&](TierLowerResult result, const std::string &why) {
        if (result != TierLowerResult::Deferred)   // a parked job writes its row when it ends
            rec.loweredNs.store(monotonicNs(), std::memory_order_relaxed);
        if (result == TierLowerResult::Abandoned) {
            logTierRow(unit, "abandoned");
            noteTierAbandoned(unit, why);
        } else if (result == TierLowerResult::Cancelled) {
            logTierRow(unit, "cancelled");
        }
        if (options_.compileThreadHooks.unitEnds)
            options_.compileThreadHooks.unitEnds();
        tlInUnit = false;
        tlLoweringFunction = llvm::StringRef();
        tlLoweringReason = LowerReason::Start;
        setOnCompileThread(false);
        return result;
    };
    auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    // A test's latch: the job stays in flight until the exit cancels it.
    if (options_.tierHoldLower && cancel) {
        while (!cancelled())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return finish(TierLowerResult::Cancelled, "");
    }
    if (cancelled())
        return finish(TierLowerResult::Cancelled, "");
    // Only after the facts were prepared (the scheduler's mutex orders their write before this
    // read); a lookup-only job (U21) never reads them.
    if (!lookupOnly && !tierFactsUsed_)
        return finish(TierLowerResult::Abandoned, "lowering: the tier split facts were not built");
    // Stage 1 with the tier facts, then the cache (kind hot, JITC_001) or
    // stage 2 at the tier level with hot bodies. No statistics (the shared
    // phase rows stay tier 0's). Running out of memory here abandons the
    // unit: no link was begun.
    // The unit's tier-0 profile, read once, before stage 1 (CGEN_112, Design
    // 5), and its feedback attached to the request: keyed (`feedback=`) and
    // applied by the lowering as arms (CGEN_113).
    std::shared_ptr<const UnitFeedback> feedback;
    if (!profiling_.empty()) {
        readProfile(unit, /*byTier=*/true);
        feedback = profileFeedback(unit);
    }
    try {
        UnitRequest req = hotUnitRequestFor(plan_, unit, lowering_);
        req.feedback = feedback;
        // Loop entries (CGEN_109), for a unit whose tier-0 object has swap
        // sites, unless the mode only measures the check.
        // Under the lazy modes (CGEN_110) a unit object carries no form: it is
        // the switch-off object, and entries are lowered one by one.
        if (unitSwapSites(unit) && options_.tierSwap != TierSwap::Check && !loopSites_)
            req.loopSwap = LoopSwap::Entries;
        TierJob job;
        // The module digested is the module lowered. Only after main: a tier
        // job exists only for a unit found hot in this run, and the flag
        // turns a scheduling bug into a miss rather than an early hit.
        const bool looked =
            options_.unitCache && tierLookupsOpen_.load(std::memory_order_acquire);
        // Tiering 12, A4: the entry through the manifest first, in this job (the hot rule of
        // JITC_001 unchanged), with no tier-1 unit module built. U21: then, on a miss, the
        // entry of the request the manifest recorded for the unit (the fallback). A unit parked
        // by its lookup-only job made both lookups then: they are not repeated.
        std::optional<UnitCacheKey> absentKey;   // R-B37
        TierLookupNote &note = tierLookupNotes_[unit];
        bool hit = false, viaFallback = false;
        if (looked && !note.done) {
            hit = manifestLookup(unit, unit, CachedKind::HotUnit, req, nullptr, job.entry, job.lowered,
                                 &absentKey);
            if (!hit)
                hit = viaFallback = fallbackLookup(unit, req, job.entry, job.lowered);
        } else if (note.done) {
            absentKey = note.absent;
        }
        if (!hit && lookupOnly) {
            // U21: the unit needs the module and the facts; the scheduler parks it.
            note.done = looked;
            note.absent = absentKey;
            return finish(TierLowerResult::Deferred, "");
        }
        std::optional<mlir::OwningOpRef<mlir::ModuleOp>> m;
        if (!hit) {
            auto mod = sourceModule();   // A5: after the module's latch
            if (!mod)
                return finish(TierLowerResult::Abandoned,
                              "lowering: " + oneLine(llvm::toString(mod.takeError())));
            // Feedback arms (CGEN_113): each descriptor's sat[n] entry from its
            // initializer, and the symbols the arms need in the module (the
            // key is unchanged: the text names the descriptors).
            req.feedback = resolveFeedbackArms(*tierFactsUsed_, req.feedback);
            const std::vector<std::string> extra =
                req.feedback ? armImportNames(*tierFactsUsed_, *req.feedback) : std::vector<std::string>();
            auto built = buildUnitModuleFor(*mod, *tierFactsUsed_, plan_, unit, extra);
            if (!built)
                return finish(TierLowerResult::Abandoned,
                              "lowering: " + oneLine(llvm::toString(built.takeError())));
            m = std::move(*built);
            // An entry whose facts or pre-link check fail is deleted in there,
            // and the unit is lowered afresh below, in this job.
            hit = looked && cacheLookup(unit, CachedKind::HotUnit, **m, req, /*lookup=*/true,
                                        /*recordStats=*/false, job.entry, job.lowered, unit,
                                        absentKey ? &*absentKey : nullptr);
        }
        if (hit) {
            // Only abiStable tier-1 objects are stored (below), and the key
            // fixes the module and every lowering input.
            job.lowered.abiStable = true;
            job.lowered.abiChanged.clear();
        } else {
            auto lowered = lowerUnitModule(**m, req, /*stats=*/nullptr, cancel);
            if (!lowered) {
                m->release()->erase();
                llvm::Error err = lowered.takeError();
                if (err.isA<LoweringCancelled>()) {
                    llvm::consumeError(std::move(err));
                    return finish(TierLowerResult::Cancelled, "");
                }
                return finish(TierLowerResult::Abandoned,
                              "lowering: " + oneLine(llvm::toString(std::move(err))));
            }
            job.lowered = std::move(*lowered);
        }
        if (feedback) {   // CGEN_112: what the feedback did (a hit reports nothing)
            std::lock_guard<std::mutex> plock(profileMutex_);
            ProfileRecord &pr = profileRecords_[unit];
            pr.tierHit = hit && !viaFallback;   // a fallback hit is counted apart (U21)
            pr.applied = hit ? ProfileApplied() : job.lowered.profileApplied;
        }
        if (m)
            m->release()->erase();
        if (!job.lowered.abiStable) {
            std::string names;
            for (const std::string &n : job.lowered.abiChanged)
                names += (names.empty() ? "" : " ") + n;
            return finish(TierLowerResult::Abandoned, "ABI changed: " + names);
        }
        // The copy for the cache's writer, taken before the link consumes
        // the object and queued only once the unit is published
        // (`publishHotUnit`, JITC_003). Its facts keep the warnings, as a
        // tier-0 entry's do.
        if (looked && !hit) {
            CachedUnit copy;
            copy.object = llvm::MemoryBuffer::getMemBufferCopy(
                job.lowered.object->getBuffer(), job.lowered.object->getBufferIdentifier());
            copy.facts = encodeUnitFacts(job.lowered);
            job.copy = std::move(copy);
        }
        job.lowered.diagnostics.clear();   // the unit printed its own at tier 0
        job.cache = !looked ? 0 : viaFallback ? 3 : hit ? 1 : 2;
        rec.cache.store(job.cache, std::memory_order_relaxed);
        rec.objectBytes.store(job.lowered.object->getBufferSize(), std::memory_order_relaxed);
        tierLowered_[unit] = std::move(job);
    } catch (const std::bad_alloc &) {
        return finish(TierLowerResult::Abandoned, "lowering: out of memory");
    }
    return finish(TierLowerResult::Lowered, "");
}

bool LazyEngine::publishHotUnit(uint32_t unit) {
    TierRecord &rec = tierRecords_[unit];
    setOnCompileThread(true);
    tlLoweringFunction = plan_.index.functions[plan_.units[unit].members[0]].name;
    tlLoweringReason = LowerReason::TierUp;
    tlInUnit = true;
    if (options_.compileThreadHooks.unitBegins)
        options_.compileThreadHooks.unitBegins(headName(unit));
    std::string error;
    if (!tierLowered_[unit]) {
        error = "no lowered object";
    } else {
        TierJob job = std::move(*tierLowered_[unit]);
        tierLowered_[unit].reset();
        bool objectAtFault = true;
        try {
            if (llvm::Error err = publishHot(unit, std::move(job.lowered)))
                error = oneLine(llvm::toString(std::move(err)));
        } catch (const std::bad_alloc &) {
            // Before the link began (publishHot ends the run itself once it
            // has): nothing of the object is linked.
            error = "out of memory before the link";
            objectAtFault = false;
        }
        if (UnitObjectCache *cache = options_.unitCache; cache && job.cache != 0) {
            if (error.empty()) {
                // Committed only after the unit's slots were redirected
                // (JITC_003): the copy of a miss, nothing after a hit.
                cache->linked(job.entry.key, LowerReason::TierUp, std::move(job.copy));
            } else if (job.entry.hit && objectAtFault &&
                       !llvm::StringRef(error).contains(CodeSlab::kExhaustedPrefix) &&
                       !llvm::StringRef(error).contains(kTierSlabReserveRefusal)) {
                // A cached object that publishHot refused (JITC_001): the
                // entry goes, unless the slab or its tier reserve was full.
                // No second link: the unit stays at tier 0 for this run.
                cache->loadFailed(job.entry.key, error);
            }
        }
    }
    const bool ok = error.empty();
    rec.publishedNs.store(ok ? monotonicNs() : 0, std::memory_order_relaxed);
    logTierRow(unit, ok ? "hot" : "abandoned");
    if (!ok)
        noteTierAbandoned(unit, "link: " + error);
    if (options_.compileThreadHooks.unitEnds)
        options_.compileThreadHooks.unitEnds();
    tlInUnit = false;
    tlLoweringFunction = llvm::StringRef();
    tlLoweringReason = LowerReason::Start;
    setOnCompileThread(false);
    return ok;
}

// --- Lazy loop entries (CGEN_110, HEAP_108) ---

static_assert(kTierLoopRequestAfterMax < kLoopWordNever && kLoopWordNever + 1 == kLoopWordLimit,
              "the countdown stays below the loop word's other states (HEAP_108)");

std::pair<uint32_t, uint32_t> LazyEngine::siteOf(uint32_t site) const {
    if (siteBase_.empty() || site >= loopSites_)
        return {UINT32_MAX, UINT32_MAX};
    // The last unit whose first site id is at most `site` (units without
    // sites share their successor's).
    const auto it = std::upper_bound(siteBase_.begin(), siteBase_.end(), site);
    const uint32_t unit = (uint32_t)(it - siteBase_.begin()) - 1;
    return {unit, site - siteBase_[unit]};
}

uint32_t LazyEngine::loopSiteId(uint32_t unit, uint32_t k) const {
    if (unit + 1 >= siteBase_.size() || k >= siteBase_[unit + 1] - siteBase_[unit])
        return UINT32_MAX;
    return siteBase_[unit] + k;
}

void LazyEngine::logLoopRow(uint32_t site, const char *outcome) {
    if (!log_)
        return;
    LoopEntryJob j;
    {
        std::lock_guard<std::mutex> lock(entryMutex_);
        LoopEntryJob &job = entryJobs_[site];
        if (job.logged)
            return;
        job.logged = true;
        j.seenNs = job.seenNs, j.startNs = job.startNs, j.loweredNs = job.loweredNs;
        j.armedNs = job.armedNs, j.thread = job.thread, j.objectBytes = job.objectBytes;
    }
    auto cell = [&](int64_t ns, char *buf, size_t size) {
        if (ns)
            std::snprintf(buf, size, "%.6f", log_->seconds(ns));
        else
            buf[0] = 0;
    };
    char seen[32], start[32], lowered[32], armed[32], thread[16] = "";
    cell(j.seenNs, seen, sizeof seen);
    cell(j.startNs, start, sizeof start);
    cell(j.loweredNs, lowered, sizeof lowered);
    cell(j.armedNs, armed, sizeof armed);
    if (j.thread >= 0)
        std::snprintf(thread, sizeof thread, "%d", j.thread);
    const auto [unit, k] = siteOf(site);
    log_->row(UnitLog::Events, "%u,tier-loop,%u,%s,%s,%s,%s,,%s,%" PRIu64 ",none,%s\n", unit, k, seen,
              start, lowered, armed, thread, j.objectBytes, outcome);
}

void LazyEngine::endLoopWait(uint32_t site) {
    // Wait mode only: the requesting back edge spins until its word is not 0;
    // `never` sends it on in tier-0 code (HEAP_108).
    if (!loopWait_ || !swapPage_)
        return;
    const auto [unit, k] = siteOf(site);
    if (unit != UINT32_MAX)
        swapPage_->neverLoop(unit, k);
}

EntryState LazyEngine::loopEntryState(uint32_t site) const { return scheduler_->entryState(site); }

std::vector<uint32_t> LazyEngine::scanLoopRequests(bool forward) {
    std::vector<uint32_t> seen;
    if (!loopScanner_)
        return seen;
    for (const LoopRequestScanner::Site &s : loopScanner_->scan()) {
        seen.push_back(s.id);
        loopRequested_.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(entryMutex_);
            entryJobs_[s.id].seenNs = monotonicNs();
        }
        if (!forward)
            continue;
        // A request the scheduler does not queue ends here (one it ends
        // itself, at exit or after a stop, has its row and its wait ended).
        if (!scheduler_->requestLoopEntry(s.unit, s.id) &&
            scheduler_->entryState(s.id) == EntryState::None) {
            logLoopRow(s.id, "abandoned");
            endLoopWait(s.id);
        }
    }
    return seen;
}

TierLowerResult LazyEngine::lowerLoopEntry(uint32_t unit, uint32_t site,
                                           std::chrono::steady_clock::time_point queuedAt,
                                           const std::atomic<bool> *cancel) {
    const auto [owner, k] = siteOf(site);
    std::string entry;
    if (owner == unit && unit < swapFacts_.size() && k < swapFacts_[unit].entries.size())
        entry = swapFacts_[unit].entries[k];
    {
        std::lock_guard<std::mutex> lock(entryMutex_);
        LoopEntryJob &j = entryJobs_[site];
        if (!j.seenNs)
            j.seenNs = std::chrono::duration_cast<std::chrono::nanoseconds>(queuedAt.time_since_epoch()).count();
        j.startNs = monotonicNs();
        j.thread = UnitScheduler::currentThreadNumber();
    }
    // Named for the host's crash report by the entry, as a tier-up (SYS_011).
    const auto fn = plan_.index.byName.find(loopEntryFunction(entry));
    setOnCompileThread(true);
    tlLoweringFunction = fn != plan_.index.byName.end() ? llvm::StringRef(plan_.index.functions[fn->second].name)
                                                        : llvm::StringRef(headName(unit));
    tlLoweringReason = LowerReason::TierUp;
    tlLoweringSite = site;
    tlInUnit = true;
    if (options_.compileThreadHooks.unitBegins)
        options_.compileThreadHooks.unitBegins(entry.empty() ? headName(unit) : entry.c_str());
    auto finish = [&](TierLowerResult result, const std::string &why) {
        {
            std::lock_guard<std::mutex> lock(entryMutex_);
            entryJobs_[site].loweredNs = monotonicNs();
        }
        if (result != TierLowerResult::Lowered) {
            logLoopRow(site, result == TierLowerResult::Cancelled ? "cancelled" : "failed");
            endLoopWait(site);
            if (result == TierLowerResult::Abandoned && options_.verbose)
                std::fprintf(stderr, "%stier: loop entry %s failed: %s\n", options_.fatalPrefix.c_str(),
                             entry.empty() ? "?" : entry.c_str(), why.c_str());
        }
        if (options_.compileThreadHooks.unitEnds)
            options_.compileThreadHooks.unitEnds();
        tlInUnit = false;
        tlLoweringFunction = llvm::StringRef();
        tlLoweringReason = LowerReason::Start;
        tlLoweringSite = UINT32_MAX;
        setOnCompileThread(false);
        return result;
    };
    auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    // A test's latch, as `lowerHot`'s: the job stays in flight until the exit cancels it.
    if (options_.tierHoldLower && cancel) {
        while (!cancelled())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return finish(TierLowerResult::Cancelled, "");
    }
    if (cancelled())
        return finish(TierLowerResult::Cancelled, "");
    if (entry.empty())
        return finish(TierLowerResult::Abandoned, "no such site");
    if (!tierFactsUsed_)
        return finish(TierLowerResult::Abandoned, "the tier split facts were not built");
    try {
        auto mod = sourceModule();   // A5: after the module's latch
        if (!mod)
            return finish(TierLowerResult::Abandoned, oneLine(llvm::toString(mod.takeError())));
        UnitRequest req = hotUnitRequestFor(plan_, unit, lowering_);
        // The unit's feedback (CGEN_112): an entry continues its unit's
        // tier-1 code with the same arms (CGEN_113). The read is
        // the unit's one read.
        if (!profiling_.empty()) {
            readProfile(unit, /*byTier=*/true);
            req.feedback = resolveFeedbackArms(*tierFactsUsed_, profileFeedback(unit));
        }
        const std::vector<std::string> extra =
            req.feedback ? armImportNames(*tierFactsUsed_, *req.feedback) : std::vector<std::string>();
        auto m = buildUnitModuleFor(*mod, *tierFactsUsed_, plan_, unit, extra);
        if (!m)
            return finish(TierLowerResult::Abandoned, oneLine(llvm::toString(m.takeError())));
        req.loopSwap = LoopSwap::Entry;
        req.loopEntry = entry;
        req.moduleName = "eco-loop-" + entry.substr(sizeof(kLoopEntryPrefix) - 1);
        // Never cached (CGEN_110): no lookup, no store.
        auto lowered = lowerUnitModule(**m, req, /*stats=*/nullptr, cancel);
        m->release()->erase();
        if (!lowered) {
            llvm::Error err = lowered.takeError();
            if (err.isA<LoweringCancelled>()) {
                llvm::consumeError(std::move(err));
                return finish(TierLowerResult::Cancelled, "");
            }
            return finish(TierLowerResult::Abandoned, oneLine(llvm::toString(std::move(err))));
        }
        if (!lowered->abiStable)
            return finish(TierLowerResult::Abandoned, "ABI changed (CGEN_107)");
        if (options_.tierSeam && options_.tierSeam(TierSeam::EntryLowered, unit, &*lowered))
            return finish(TierLowerResult::Abandoned, "failed by a test seam");
        lowered->diagnostics.clear();   // the unit printed its own at tier 0
        std::lock_guard<std::mutex> lock(entryMutex_);
        LoopEntryJob &j = entryJobs_[site];
        j.objectBytes = lowered->object->getBufferSize();
        j.lowered = std::move(*lowered);
    } catch (const std::bad_alloc &) {
        return finish(TierLowerResult::Abandoned, "out of memory");
    }
    return finish(TierLowerResult::Lowered, "");
}

EntryState LazyEngine::publishLoopEntry(uint32_t unit, uint32_t site) {
    const auto [owner, k] = siteOf(site);
    std::optional<LoweredUnit> taken;
    {
        std::lock_guard<std::mutex> lock(entryMutex_);
        if (auto it = entryJobs_.find(site); it != entryJobs_.end()) {
            taken = std::move(it->second.lowered);
            it->second.lowered.reset();
        }
    }
    const std::string entry = owner == unit && unit < swapFacts_.size() && k < swapFacts_[unit].entries.size()
                                  ? swapFacts_[unit].entries[k]
                                  : std::string();
    setOnCompileThread(true);
    tlLoweringFunction = headName(unit);
    tlLoweringReason = LowerReason::TierUp;
    tlLoweringSite = site;
    tlInUnit = true;
    if (options_.compileThreadHooks.unitBegins)
        options_.compileThreadHooks.unitBegins(entry.empty() ? headName(unit) : entry.c_str());
    // Every path ends here: the row, and for anything but Armed the end of a
    // wait and, under --verbose, the reason.
    auto end = [&](EntryState state, const std::string &why) {
        logLoopRow(site, entryStateName(state));
        if (state != EntryState::Armed) {
            endLoopWait(site);
            if (options_.verbose)
                std::fprintf(stderr, "%stier: swap: %s not armed: %s\n", options_.fatalPrefix.c_str(),
                             entry.empty() ? "?" : entry.c_str(), why.c_str());
        }
        if (options_.compileThreadHooks.unitEnds)
            options_.compileThreadHooks.unitEnds();
        tlInUnit = false;
        tlLoweringFunction = llvm::StringRef();
        tlLoweringReason = LowerReason::Start;
        tlLoweringSite = UINT32_MAX;
        setOnCompileThread(false);
        return state;
    };
    auto failed = [&](const std::string &why) { return end(EntryState::Failed, why + " (HEAP_108)"); };
    if (!loaded_.load())
        return failed("the engine has not started");
    std::lock_guard<std::mutex> lock(linkMutex_);
    if (hotPublication_.load() == HotPublication::Off)
        hotPublication_ = CoreSync::registerProcess() ? HotPublication::Ready : HotPublication::NoMembarrier;
    if (hotPublication_.load() != HotPublication::Ready)
        return failed("this engine cannot publish tier-1 code");
    if (unit >= plan_.units.size())
        return failed("no such unit, or the data unit");
    if (plan_.units[unit].pinned)
        return failed("a pinned unit is never lowered again (CGEN_107)");
    if (!hot_[unit])
        return failed("the unit's tier-1 object is not published");
    if (!loopScanner_)
        return failed("not a lazy mode");
    if (entry.empty())
        return failed("no such site of the unit's tier-0 object");
    if (!taken || !taken->object)
        return failed("the lowering has no object");
    LoweredUnit &lowered = *taken;
    if (!lowered.moreObjects.empty() || !lowered.abiStable || !lowered.bodies.empty())
        return failed("an entry object is one abiStable object without bodies");
    if (options_.tierSeam)
        (void)options_.tierSeam(TierSeam::EntryBeforeLink, unit, &lowered);
    // The facts check (CGEN_110): the entry the tier-0 site jumps to, made
    // from the same loop plan text.
    const LoopSwapFacts &cold = swapFacts_[unit];
    if (lowered.swap.entries != std::vector<std::string>{entry} || k >= cold.siteDigests.size() ||
        lowered.swap.digest != cold.siteDigests[k])
        return end(EntryState::Refused, "its tier-0 and tier-1 loop plans differ");
    std::vector<std::string> outside;
    for (const std::string &n : lowered.externalNames) {
        const llvm::StringRef r(n);
        if (r.starts_with(kLazyBodyPrefix) || r.starts_with(kHotBodyPrefix) ||
            r.starts_with(kUnitCounterPrefix) || r.starts_with(kSwapWordPrefix) ||
            r.starts_with(kLoopEntryPrefix) || n == kSwapRequestsName || n == kSwapWaitName)
            return failed("the object references " + n +
                          ": an entry object names no body, counter, swap word or loop entry (CGEN_110)");
        if (n == kSwapAreaName)
            continue;
        if (!programNames_.contains(n) &&
            !(r.starts_with("__eco_slot.") && plan_.index.byName.contains(r.drop_front(11))))
            outside.push_back(n);
    }
    if (llvm::Error err = jit_->checkUnitSymbols(outside))
        return failed(oneLine(llvm::toString(std::move(err))));
    if (llvm::Error err = ledger_.check(lowered.gcReport))
        return failed(oneLine(llvm::toString(std::move(err))));
    if (llvm::Error err = ledger_.checkRelower(lowered.gcReport))
        return failed(oneLine(llvm::toString(std::move(err))));
    auto need = jit_->slabNeed(*lowered.object, LinkPlacement::FreshPages);
    if (!need)
        return failed(oneLine(llvm::toString(need.takeError())));
    if (const uint64_t freeBytes = jit_->codeSlab().freeBytes(); freeBytes < *need + kTierSlabReserve)
        return failed(std::string(kTierSlabReserveRefusal) + "the code slab has " + std::to_string(freeBytes) +
                      " bytes free");
    const std::string sha = log_ ? objectHash(lowered.object->getBuffer()) : std::string();
    // HEAP_105's order, with one arm store in place of the slot stores.
    try {
        auto object = jit_->linkObject(std::move(lowered.object), {entry}, LinkPlacement::FreshPages);
        if (!object)
            return failed("the link failed: " + oneLine(llvm::toString(object.takeError())));
        ledger_.commitRelower(lowered.gcReport);
        uint64_t address = 0;
        for (const JitSymbol &sym : object->symbols)
            if (sym.name == entry)
                address = sym.address;
        if (!address || !jit_->codeSlab().contains(address) || address < kLoopWordLimit)
            return failed("the linked object has no address for " + entry);
        const auto [cs, csize] = span(object->code);
        if (log_) {
            auto [ds, dsize] = span(object->data);
            log_->row(UnitLog::Objects, "loop,%u,%" PRIx64 ",%" PRIu64 ",%" PRIx64 ",%" PRIu64 ",%.6f,%s\n",
                      unit, cs, csize, ds, dsize, log_->seconds(monotonicNs()), sha.c_str());
        }
        if (!publishHooks_.empty()) {
            const auto [codeLo, codeHi] = bounds(object->code);
            for (const PublishHook &hook : publishHooks_)
                hook(unit, 1, codeLo, codeHi);
        }
        CoreSync::beforeRedirect();
        // Nothing from here on can fail.
        swapPage_->armLoop(unit, k, address);
        loopTextBytes_.fetch_add(csize, std::memory_order_relaxed);
        std::lock_guard<std::mutex> jobLock(entryMutex_);
        entryJobs_[site].armedNs = monotonicNs();
    } catch (const std::bad_alloc &) {
        reportFatal(plan_.index.functions[plan_.units[unit].members[0]].name,
                    "out of memory while linking a loop entry");
    }
    return end(EntryState::Armed, "");
}

namespace {
thread_local ThreadFatalPark tlFatalPark = nullptr;
} // namespace

void setThreadFatalPark(ThreadFatalPark park) { tlFatalPark = park; }

void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason)) {
    if (tlFatalPark)
        tlFatalPark(reason, beforePark);   // never returns
    if (!absorbableLowerReason(tlLoweringReason) || !onCompileThread())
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
    // An entry job's row (HEAP_108) is written when the scheduler ends it.
    if (e->log_ && tlLoweringSite == UINT32_MAX) {
        auto it = e->plan_.index.byName.find(tlLoweringFunction);
        if (it != e->plan_.index.byName.end()) {
            const uint32_t unit = e->plan_.index.functions[it->second].unit;
            if (tlLoweringReason == LowerReason::TierUp)
                e->logTierRow(unit, "fatal");
            else
                e->log_->row(UnitLog::Events, "%u,spec,,,,,,,%d,0,none,fatal\n", unit, number);
        }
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

// ========== The run profile (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md) ==========

rp::RunProfileMode LazyEngine::runProfileMode() const {
    return runProf_ ? runProf_->mode : rp::RunProfileMode::Off;
}

std::string LazyEngine::runProfileOffReason() const { return runProf_ ? std::string() : runProfOff_; }

uint8_t LazyEngine::runProfileUse() const {
    if (!runProf_)
        return 0;
    return (runProf_->lb ? rp::kRunProfileLB : 0) | (runProf_->sd ? rp::kRunProfileSD : 0);
}

std::string LazyEngine::runProfileUseDropped() const { return runProf_ ? runProf_->dropped : std::string(); }

void LazyEngine::runProfilePublished(uint32_t unit, const UnitCacheKey &key) {
    RunProf &r = *runProf_;
    if (unit >= r.units || unit >= tierEligible_.size() || !tierEligible_[unit] ||
        r.ready[unit].load(std::memory_order_relaxed))
        return;
    std::copy(key.digest.begin(), key.digest.end(), r.key[unit].begin());
    r.ord[unit] = mainStartedFlag_.load(std::memory_order_relaxed) ? r.nextOrd.fetch_add(1) + 1 : 0;
    r.firstNs[unit] = hotMonotonicNs();
    // Ordered against the join's map (seq_cst on both sides, Design 6): whichever of the two
    // comes second marks the unit.
    r.ready[unit].store(1, std::memory_order_seq_cst);
    r.published.fetch_add(1, std::memory_order_relaxed);
    const RunProf::Votes *votes = r.votes.load(std::memory_order_seq_cst);
    if (votes && votes->count(r.key[unit])) {
        uint8_t no = 0;
        if (r.predicted[unit].compare_exchange_strong(no, 1)) {
            r.predictedCount.fetch_add(1, std::memory_order_relaxed);
            if (r.lb && countSource_)
                countSource_->setLowBar(unit);
        }
    }
}

rp::ProfileSnapshot LazyEngine::runProfileSnapshot(int64_t nowNs, int64_t settleNs) {
    const RunProf &r = *runProf_;
    rp::ProfileSnapshot snap;
    const int64_t main = mainNs_.load();
    snap.runMs = nowNs > main ? (uint64_t)(nowNs - main) / 1000000 : 0;
    // Forced mode: every eligible unit published is hot (Design 2).
    const bool forced = options_.tierHotNs == 0 || options_.tierSync;
    auto msOf = [main](int64_t ns) { return ns > main ? (uint64_t)(ns - main) / 1000000 : 0; };
    for (uint32_t u = 0; u < r.units; ++u) {
        if (!r.ready[u].load(std::memory_order_acquire))
            continue;
        const int64_t over = hotMonitor_ ? hotMonitor_->overAt(u) : 0;
        rp::ProfileObservation o;
        o.key = r.key[u];
        o.ord = r.ord[u];
        o.firstMs = msOf(r.firstNs[u]);
        if (over != 0 || forced) {
            o.verdict = rp::ProfileVerdict::Hot;
            o.hotMs = over ? msOf(over) : o.firstMs;
            o.head = headName(u);
        } else if (nowNs - r.firstNs[u] >= settleNs) {
            o.verdict = rp::ProfileVerdict::Seen;
        } else {
            continue;   // `none`: called too recently
        }
        snap.observations.push_back(std::move(o));
    }
    return snap;
}

void LazyEngine::runProfileJoin(int64_t nowNs) {
    RunProf &r = *runProf_;
    std::shared_ptr<const rp::RunProfileRead> read = options_.unitCache->runProfile();
    if (!read)
        return;   // the reader is not done: the next round asks again
    r.joined = true;
    r.joinNs.store(std::max<int64_t>(1, nowNs - mainNs_.load()));
    const rp::ProfileSection *own = read->own();
    if (own) {
        r.records.store((uint32_t)own->records.size());
        r.runs.store(own->runs);
    }
    if (r.mode != rp::RunProfileMode::On)
        return;   // `record` uses nothing
    // 1. The votes of the own section (Design 4), at most kProfilePredictMax.
    std::vector<const rp::ProfileRecord *> predicted;
    if (own)
        for (const rp::ProfileRecord &rec : own->records)
            if (options_.runProfileTrust || rp::profileVote(rec.seen, rec.hot).predicted)
                predicted.push_back(&rec);
    if (predicted.size() > rp::kProfilePredictMax) {
        std::sort(predicted.begin(), predicted.end(), [](const rp::ProfileRecord *a, const rp::ProfileRecord *b) {
            const int ha = std::popcount((unsigned)a->hot), hb = std::popcount((unsigned)b->hot);
            return ha != hb ? ha > hb : a->ord < b->ord;
        });
        predicted.resize(rp::kProfilePredictMax);
    }
    auto votes = std::make_unique<RunProf::Votes>();
    for (const rp::ProfileRecord *rec : predicted)
        votes->emplace(rec->key, 1);
    const RunProf::Votes *published = votes.get();
    r.votesOwner = std::move(votes);
    r.votes.store(published, std::memory_order_seq_cst);
    // 2. The units already published.
    for (uint32_t u = 0; u < r.units; ++u) {
        if (!r.ready[u].load(std::memory_order_seq_cst) || !published->count(r.key[u]))
            continue;
        uint8_t no = 0;
        if (r.predicted[u].compare_exchange_strong(no, 1)) {
            r.predictedCount.fetch_add(1, std::memory_order_relaxed);
            if (r.lb && countSource_)
                countSource_->setLowBar(u);
        }
    }
    // 3. Early facts (LB with at least one predicted record).
    if (r.lb && !published->empty())
        scheduler_->profileJoined(/*prepareEarly=*/true);
    // SD (Design 9): the record's code units in first-link order, mapped by head, without those
    // already published.
    if (r.sd) {
        std::vector<uint32_t> seeds;
        for (const std::string &head : options_.unitCache->lastRunHeads(CachedKind::CodeUnit)) {
            auto it = plan_.index.byName.find(head);
            if (it == plan_.index.byName.end())
                continue;
            const uint32_t u = plan_.index.functions[it->second].unit;
            if (u >= r.units || plan_.index.functions[plan_.units[u].members[0]].name != head ||
                r.ready[u].load(std::memory_order_acquire))
                continue;
            seeds.push_back(u);
        }
        if (!seeds.empty())
            scheduler_->seedSpeculation(seeds);
        r.seeded.store((uint32_t)seeds.size());
    }
}

void LazyEngine::runProfileTick(int64_t nowNs, bool last) {
    RunProf &r = *runProf_;
    // The last round builds nothing and joins nothing (Design 5): nothing waits at exit.
    if (last || !mainStartedFlag_.load(std::memory_order_relaxed))
        return;
    const int64_t main = mainNs_.load();
    if (main == 0)
        return;
    std::lock_guard<std::mutex> lock(r.snapMu);
    if (!r.joined)
        runProfileJoin(nowNs);
    const int64_t first = std::chrono::nanoseconds(rp::kProfileFirstSnapshot).count();
    const int64_t period = std::chrono::nanoseconds(rp::kProfileSnapshotPeriod).count();
    if (nowNs - main < first || (r.lastSnapNs && nowNs - r.lastSnapNs < period))
        return;
    r.lastSnapNs = nowNs;
    rp::ProfileSnapshot snap = runProfileSnapshot(nowNs, std::chrono::nanoseconds(rp::kProfileSettle).count());
    size_t hot = 0, seen = 0;
    for (const rp::ProfileObservation &o : snap.observations)
        (o.verdict == rp::ProfileVerdict::Hot ? hot : seen) += 1;
    if (hot == r.lastHot && seen == r.lastSeen)
        return;   // nothing changed
    r.lastHot = hot;
    r.lastSeen = seen;
    r.snapshots.fetch_add(1, std::memory_order_relaxed);
    options_.unitCache->noteProfile(std::move(snap));
}

void LazyEngine::runProfileFlush() {
    if (!runProf_ || !mainStartedFlag_.load() || mainNs_.load() == 0)
        return;
    RunProf &r = *runProf_;
    std::lock_guard<std::mutex> lock(r.snapMu);
    rp::ProfileSnapshot snap = runProfileSnapshot(hotMonotonicNs(), /*settleNs=*/0);
    r.snapshots.fetch_add(1, std::memory_order_relaxed);
    options_.unitCache->noteProfile(std::move(snap));
}

} // namespace eco::jit
