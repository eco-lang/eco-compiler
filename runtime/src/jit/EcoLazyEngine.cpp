//===- EcoLazyEngine.cpp - The engine that lowers a program as it runs ----===//

#include "EcoLazyEngine.h"

#include "../codegen/Passes/EcoSymbolScan.h"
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

/// The state of the run profile, the cache's record of which units earlier runs found hot, for this run.
///
/// It exists only in a run with a unit cache and tiering. The thread that publishes a unit writes its `key`, `ord` and
/// `firstNs` once, before `ready`, and then marks the unit if it is already known to be predicted hot. The monitor's
/// thread joins, which is to apply the cache's record to this run, and makes snapshots of this run for the cache.
/// `runProfileFlush` can make a snapshot on another thread, so `snapMu` lets one be made at a time.
struct LazyEngine::RunProf {
    /// Hashes a key by its first bytes, which will do since a key is itself a hash.
    struct KeyHash {
        /// Returns the hash of `k`.
        size_t operator()(const rp::ProfileKey &k) const {
            size_t h;
            std::memcpy(&h, k.data(), sizeof h);
            return h;
        }
    };
    /// The units predicted to be hot, by key. The value is always 1.
    using Votes = std::unordered_map<rp::ProfileKey, uint8_t, KeyHash>;

    rp::RunProfileMode mode = rp::RunProfileMode::Off;
    // Whether the lower threshold for units predicted hot, and the seeding of speculation, are in use.
    bool lb = false, sd = false;
    std::string dropped;           // which techniques were asked for but are not in use, and why
    uint32_t units = 0;            // the code units; the arrays have one element more
    // For each unit, the key of its tier-0 object. Valid once `ready` is set, as are `ord` and `firstNs`.
    std::unique_ptr<rp::ProfileKey[]> key;
    std::unique_ptr<std::atomic<uint8_t>[]> ready;      // whether the unit was published with its key noted
    // The place, from 1, in the order in which noted units were published after main; 0 for one published before.
    std::unique_ptr<uint32_t[]> ord;
    std::unique_ptr<int64_t[]> firstNs;                 // when it was published, on the clock of `hotMonotonicNs`
    // Whether the record predicts the unit to be hot. Set by the join or, for a unit published later, at publication.
    std::unique_ptr<std::atomic<uint8_t>[]> predicted;
    std::atomic<uint32_t> nextOrd{0};                   // the last `ord` given out
    // The predictions, and the pointer through which other threads see them. Set once, by the join in mode `On`;
    // otherwise null.
    std::unique_ptr<Votes> votesOwner;
    std::atomic<const Votes *> votes{nullptr};
    // Guards the making of a snapshot, and `lastSnapNs`, `lastHot` and `lastSeen`.
    std::mutex snapMu;
    bool joined = false;       // used by the monitor's thread only
    // When a round of the monitor last made a snapshot, even one it did not report, or 0.
    int64_t lastSnapNs = 0;
    // How many hot units, and how many others, the last snapshot of a round had. A round that finds the same reports
    // none.
    size_t lastHot = SIZE_MAX, lastSeen = SIZE_MAX;
    // Counts for `totals`: records and runs in the cache's record, units predicted hot among those published, units
    // seeded, snapshots reported to the cache, and units noted.
    std::atomic<uint32_t> records{0}, runs{0}, predictedCount{0}, seeded{0}, snapshots{0},
        published{0};
    std::atomic<int64_t> joinNs{0};   // how long after main the join was, or 0
};

char LinkLeftNoTrace::ID = 0;

namespace {

/// The function that the calling thread is making a unit for. See `currentLoweringFunction`.
thread_local llvm::StringRef tlLoweringFunction;
/// Why the calling thread is making a unit. See `currentLoweringReason`.
thread_local LowerReason tlLoweringReason = LowerReason::Start;
/// Whether this compile thread has called `unitBegins` for a unit or a loop entry and still owes `unitEnds`. It is not
/// set while the thread prepares the split facts for tier 1. A unit that is lowered because of a first call, or before
/// main, is also published within the same pair, if its lowering succeeds.
thread_local bool tlInUnit = false;
/// The site id of the loop entry this compile thread is making, or UINT32_MAX. It tells `absorbSpeculativeFatal`
/// which row of the unit log to write.
thread_local uint32_t tlLoweringSite = UINT32_MAX;
/// The engine that is the target of the resolver, or null.
std::atomic<LazyEngine *> gRunning{nullptr};
/// Held by the hook that runs before the process exits while it uses `gRunning`, and by the destructor while it
/// clears that, so that the hook never uses an engine that is being destroyed.
std::mutex gRunningMutex;
/// Set by the first thread that calls `LazyEngine::reportFatal`.
std::atomic_flag gLateReporter = ATOMIC_FLAG_INIT;

/// Returns the time in nanoseconds on a clock that never goes back, the one of `hotMonotonicNs`.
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

/// Returns the operating system's id of the calling thread.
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

/// Blocks the calling thread for ever. For a thread that cannot go on while another one ends the process.
[[noreturn]] void blockForever() {
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(24));
}

/// Returns `text` as one line: line feeds at its end are removed, and each other one becomes "; ". Carriage returns are
/// dropped.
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

/// The unit log, the files that `ECO_RUN_UNIT_LOG=<prefix>` asks for, which record what the engine did.
///
/// Five CSV files grow during the run: `<prefix>.functions.csv`, `plan`, `events`, `code` and `objects`. The thread on
/// which something happens writes its row at once, with a single write to a file opened for appending. Writing a row
/// allocates nothing, so it is safe on the mutator too. The files of the end, `<prefix>.hot.csv` and others, are
/// written whole by `finishForExit`, if the run looked for hot units.
///
/// A row of `events` or `objects` that is not about a code unit has a negative number in place of the unit. In `events`
/// that is main (-1), the exit (-4), the outcome of tiering (-5) or that of loop swapping (-6). In `objects` it is the
/// stubs (-2), the data unit (-3), the counters (-4), the swap page (-6) or the memory of the call-target profile (-7).
/// The rows of `code` are about functions, by index, apart from one for the stubs (-2).
///
/// Rows can be written by several threads at once. The files of the end must be written by one at a time. The five
/// files stay open until the log is destroyed. A log must not be copied, because each copy would close the same files.
class UnitLog {
public:
    /// Creates the five files, replacing old ones, and removes the `hot.csv`, `profile.csv` and `feedback.txt` that an
    /// earlier run left. An old `runprof.csv` stays, unless this run writes one.
    ///
    /// `epochNs` is the time that the log's times count from, on the clock of `monotonicNs`. Returns null, after a
    /// message on stderr, if a file cannot be created.
    static std::unique_ptr<UnitLog> open(const std::string &prefix, int64_t epochNs) {
        auto log = std::unique_ptr<UnitLog>(new UnitLog());
        log->epochNs_ = epochNs;
        // A run without hot detection writes no files at its end, and old ones must not pass for its own.
        log->hotPath_ = prefix + ".hot.csv";
        std::remove(log->hotPath_.c_str());
        log->prefix_ = prefix;
        std::remove((prefix + ".profile.csv").c_str());
        std::remove((prefix + ".feedback.txt").c_str());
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

    /// The files that grow during the run.
    enum File { Functions = 0, Plan, Events, Code, Objects };

    /// Adds a row to `file`, formatted as `printf` does. The format must include the line break. A row longer than
    /// 1023 bytes is cut off there, and loses its line break.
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
    /// Adds `s`, of any length, to `file`.
    void text(File file, const std::string &s) { writeAll(file, s.data(), s.size()); }
    /// Writes `<prefix>.<name>` with `s` as its whole content. Returns false, after a message on stderr, if the file
    /// cannot be created. A write that fails later is not reported.
    bool writeExtra(const std::string &name, const std::string &s) {
        const std::string saved = hotPath_;
        hotPath_ = prefix_ + "." + name;
        const bool ok = writeHot(s);
        hotPath_ = saved;
        return ok;
    }
    /// Writes `<prefix>.hot.csv`, as `writeExtra` does its file.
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
    /// Returns the seconds from the epoch to the time `ns`.
    double seconds(int64_t ns) const { return (double)(ns - epochNs_) / 1e9; }
    /// Returns the epoch given to `open`.
    int64_t epochNs() const { return epochNs_; }

private:
    /// Creates a log without files, for `open` to fill in.
    UnitLog() = default;
    /// Writes the `n` bytes at `p` to `file`.
    void writeAll(File file, const char *p, size_t n) { writeFd(fd_[file], p, n); }
    /// Writes the `n` bytes at `p` to the file descriptor `fd`.
    ///
    /// It goes on after a short write, and after one that a signal interrupted, since the mutator may be sampled with
    /// signals. Any other error ends it silently.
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
    int fd_[5] = {-1, -1, -1, -1, -1};   // by `File`; -1 is not open
    int64_t epochNs_ = 0;
    std::string hotPath_;   // the file that `writeHot` writes
    std::string prefix_;
};

namespace {

/// Returns the first 8 bytes of a SHA-256 hash, as 16 hexadecimal digits. The hash is over the names of the members
/// of each unit in turn, so it identifies how the program is divided.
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

/// Returns the first 8 bytes of the SHA-256 hash of `bytes`, as 16 hexadecimal digits.
std::string objectHash(llvm::StringRef bytes) {
    std::array<uint8_t, 32> d = llvm::SHA256::hash(
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
    return llvm::toHex(llvm::ArrayRef<uint8_t>(d.data(), 8), /*LowerCase=*/true);
}

/// Stops the background work of the running engine, if there is one. The runtime calls it before it ends the process.
void stopEngineBeforeExit() {
    std::lock_guard<std::mutex> lock(gRunningMutex);
    if (LazyEngine *e = LazyEngine::running())
        e->finishForExit();
}

/// Returns the lowest start of the [start, end) `ranges` and the sum of their sizes, which is not the distance to
/// their end. Both are 0 if there are none.
std::pair<uint64_t, uint64_t> span(const std::vector<std::pair<uint64_t, uint64_t>> &ranges) {
    uint64_t lo = UINT64_MAX, size = 0;
    for (auto [a, b] : ranges) {
        lo = std::min(lo, a);
        size += b - a;
    }
    return {ranges.empty() ? 0 : lo, size};
}

/// Returns the lowest start and the highest end of the [start, end) `ranges`, or 0 and 0 if there are none.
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

/// What the symbol of a function's slot begins with. The function's public name follows.
constexpr char kSlotPrefix[] = "__eco_slot.";

/// Returns a scope that records its duration in `stats` as the row `name`, or null if `stats` is null.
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
    // Declared before `beforeFailure`, and so destroyed after it has run. The engine comes to own the context, the
    // module and the JIT, which a thread that this function waits for may still be using.
    std::unique_ptr<LazyEngine> e;
    // Calls `beforeCreateFails` on every path that returns an error.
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
    // The compile threads work in this one context at the same time. So it must have multithreading on, and must have
    // loaded every dialect before they start, because loading one is not thread-safe.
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
    if (e->options_.prebuiltFacts) {
        e->facts_ = std::move(e->options_.prebuiltFacts);
    } else {
        auto factsScope = startScope(e->options_.stats, "  start: split facts (base)");
        SplitFactsParams fp = splitFactsParamsForLevel(lowering.optLevel);
        auto facts = buildSplitFacts(*e->module_, fp.imports, fp.leafMaxOps, fp.soloThreshold, nullptr, false,
                                     e->options_.scan.get());
        factsScope.reset();
        if (!facts)
            return llvm::make_error<LoweringError>(LoweringStage::Plan,
                                                   llvm::toString(facts.takeError()));
        e->facts_ = std::move(*facts);
    }
    // With bodies still to be read, the facts for tier 1 can only be computed from the scan.
    if (e->options_.scan && !e->options_.scan->bodies)
        e->options_.scan.reset();
    auto tablesScope = startScope(e->options_.stats, "  start: engine tables");
    installUnitDiagnosticRouting(*e->context_);

    for (const IndexedFunction &f : e->plan_.index.functions) {
        e->programNames_.insert(f.name);
        e->programNames_.insert(f.mlirName);
    }
    // The names of the globals come from the facts, because the module may still be loading.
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
    // The compile threads, and how many of them speculate or do tier work.
    const unsigned threads = effectiveJitThreads(e->options_.threads, availableCpuCount());
    SpeculationOptions spec;
    // In sync mode speculation is off, so that every unit made at tier 0 after main is made for a first call.
    spec.policy = e->options_.tierSync && e->options_.tier == TierPolicy::On
                      ? SpeculatePolicy::Off
                      : e->options_.speculate;
    spec.speculativeThreads = speculativeThreadCount(threads, !e->options_.eager, spec.policy);
    if (spec.speculativeThreads == 0)
        spec.policy = SpeculatePolicy::Off;
    e->options_.speculate = spec.policy;
    // Which units may tier, and whether the run does.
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
        e->options_.coreSync = true;
        e->hotBody_ = std::make_unique<std::atomic<uint64_t>[]>(e->plan_.index.functions.size());
        for (size_t i = 0; i < e->plan_.index.functions.size(); ++i)
            e->hotBody_[i].store(0, std::memory_order_relaxed);
        // The units that the host selected.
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
    // What the units count is fixed here, so that `request` always gives the same answer for a unit. If tiering stops
    // later, they go on counting.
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
    // What the units record of their call targets is chosen here too, but `start` drops it for all units if the code
    // slab has no room. At a higher base level the optimiser would run over the numbered call sites and could change or
    // remove them.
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
    // The run profile. The lower threshold for units predicted hot needs a count to compare with it.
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
    // Which units have the sites at which a loop can move to tier 1 is fixed here. At a higher base level the optimiser
    // would run over them.
    if (e->tierOn_ && e->options_.tierSwap != TierSwap::Off && lowering.optLevel == 0) {
        e->swapSites_.assign(units + 1, 0);
        for (uint32_t u = 0; u < units; ++u)
            e->swapSites_[u] = e->tierEligible_[u];
        e->swapFacts_.resize(units + 1);
        e->swapTables_.resize(units + 1);
        // `planLoopSwaps` admits at most `kSwapMaxLoops` loops in a function, so this is enough ids.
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
    // The hot source. The hook that feeds the index comes before the host's, and before `start`, so that it sees
    // every publication.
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
            // It reads the counters that `start` will take from the slab. Alone it needs no index, signal or timer.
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
            // One source over the two, so that the monitor sees a single one.
            auto either = std::make_unique<EitherSource>(std::move(sampler), std::move(counter), units);
            e->eitherSource_ = either.get();
            e->hotSource_ = std::move(either);
        } else if (counter) {
            e->hotSource_ = std::move(counter);
        } else {
            e->hotSource_ = std::move(sampler);
        }
        mc.units = units;
        // To the host the monitor's thread is like a compile thread that never makes a unit.
        mc.threadStarted = e->options_.compileThreadHooks.threadStarted;
        mc.threadEnding = e->options_.compileThreadHooks.threadEnding;
        // After each round the monitor also looks for loops that ask for an entry, and serves the run profile.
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
    // Whether there is memory for one more background job. The scheduler asks under its mutex, so `admit` only reads a
    // cached value. The background threads refresh it outside the mutex, normally at most every 100 ms, because that
    // means reading files, for which nobody should wait.
    struct Reading {
        std::atomic<uint64_t> bytes{0};
        std::atomic<int64_t> atNs{0};   // when it was read last
        std::mutex refreshing;          // held by the thread that is reading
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
            return;
        reading->bytes.store(availableMemoryBytes(), std::memory_order_relaxed);
        reading->atNs.store(monotonicNs(), std::memory_order_relaxed);
    };
    // Limits on speculation: how many steps it goes from a starting point, such as a unit that was called, and when it
    // stops because the program calls hardly any new ones.
    spec.reach = kSpeculationReach;
    spec.quiet = kSpeculationQuiet;
    spec.quietPercent = kSpeculationQuietPercent;
    // A speculative thread lowers its priority for good, where the system allows it. It never takes a first call from
    // the queue, though a first call may wait for the unit that it is lowering. It does tier work if there is no tier
    // thread.
    spec.enterSpeculativeRole = [] { setSpeculativePriority(); };
    // For the policy `Refs`: which units refer to which. The first step from a unit follows every reference, later
    // steps only direct calls. Units of closure wrappers are looked through. Only the facts and the plan are read.
    spec.buildRefs = [self](const std::atomic<bool> &cancel) {
        return buildSpeculationRefs(*self->facts_, self->plan_, &cancel);
    };
    spec.buildDeepRefs = [self](const std::atomic<bool> &cancel) {
        return buildSpeculationRefs(*self->facts_, self->plan_, &cancel, kSpeculationDeepEdgeKinds);
    };
    // The callbacks for tier work. They share the cached amount of memory with speculation.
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
        // With the manifest, a tier job can look for its object before the facts are ready, and a job that finds none
        // waits without holding a thread. While the module is still loading, the facts are not begun outside sync mode,
        // since that would hold a thread too.
        if (e->options_.unitCache && e->options_.manifest)
            tier.lookup = [self](uint32_t u, std::chrono::steady_clock::time_point queuedAt,
                                 const std::atomic<bool> *cancel) { return self->lookupHot(u, queuedAt, cancel); };
        if (!e->module_ && e->options_.moduleLoad) {
            std::shared_ptr<ProgramModuleLoad> load = e->options_.moduleLoad;
            tier.moduleReady = [load] { return load->ended(); };
        }
        // Frees an object that nobody will publish, because of a stop or the exit. Called under the scheduler's
        // mutex.
        tier.dropped = [self](uint32_t u, TierState state) {
            self->tierLowered_[u].reset();
            self->logTierRow(u, state == TierState::Cancelled ? "cancelled" : "abandoned");
        };
        // The jobs that make loop entries.
        if (e->loopSites_) {
            tier.entrySites = e->loopSites_;
            tier.lowerEntry = [self](uint32_t u, uint32_t site, std::chrono::steady_clock::time_point queuedAt,
                                     const std::atomic<bool> *cancel) {
                return self->lowerLoopEntry(u, site, queuedAt, cancel);
            };
            tier.publishEntry = [self](uint32_t u, uint32_t site) { return self->publishLoopEntry(u, site); };
            // Called under the scheduler's mutex.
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
    // The monitor calls this on its own thread, holding no lock, when it finds a unit hot. The call-target profile is
    // read first, so that what tier 1 learns from it depends on the threshold and at most one period of the monitor,
    // not on how long the job is queued.
    if (e->hotMonitor_) {
        UnitScheduler *scheduler = e->scheduler_.get();
        e->hotMonitor_->setOverListener([self, scheduler](uint32_t unit, uint64_t) {
            if (!self->profiling_.empty())   // not changed once `start` has returned
                self->readProfile(unit, /*byTier=*/true);
            // A unit whose count reached only the lower threshold of the run profile is queued behind the others.
            const bool lowBar = self->countSource_ && self->countSource_->lowBarVerdict(unit);
            (void)scheduler->requestTierUp(unit, lowBar);
        });
    }
    beforeFailure.succeeded = true;
    return std::move(e);
}

LazyEngine::~LazyEngine() {
    // The host may not have called `finishForExit`, for example after a failed start.
    stopHotDetection(/*writeLog=*/false);
    // Before the scheduler is stopped, because a compile thread may be waiting for the module, and the scheduler waits
    // for the threads.
    if (options_.moduleLoad)
        options_.moduleLoad->stopForExit();
    if (scheduler_)
        scheduler_->finishForExit();
    {
        // From here on the hook that runs before the process exits cannot reach this engine. This waits if it is
        // using it.
        std::lock_guard<std::mutex> lock(gRunningMutex);
        LazyEngine *self = this;
        if (gRunning.compare_exchange_strong(self, nullptr)) {
            eco_set_before_exit_hook(nullptr);
            setResolveTarget(nullptr);
        }
    }
    scheduler_.reset();
    // The ranges may be removed now, since none of the code can run any more. That must happen while the slab still
    // exists.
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
    // The time recorded is that of the clone alone, without the wait for a background load.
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

/// Converts `hex`, the 64 hexadecimal digits of a `UnitFeedback::digest`, to bytes. Returns false if it does not have
/// that form; `out` may then be partly written.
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
/// Returns `d` as 64 lower-case hexadecimal digits, the opposite of `digestFromHex`.
std::string hexOfDigest(const Digest &d) {
    static const char hex[] = "0123456789abcdef";
    std::string s;
    for (uint8_t b : d) {
        s += hex[b >> 4];
        s += hex[b & 15];
    }
    return s;
}

/// Returns the unit log's word for `v`, a cache code as in `TierRecord::cache`. The text is static.
const char *cacheColumn(uint8_t v) { return v == 1 ? "hit" : v == 2 ? "miss" : v == 3 ? "fallback" : "none"; }

/// Returns the name that the object file format of the host gives the symbol `name`.
std::string objectSymbolName(llvm::StringRef name) {
#if defined(__APPLE__)
    return "_" + name.str();
#else
    return name.str();
#endif
}

/// Returns an error if `l`, an object from the cache with its facts, does not fit `request`.
///
/// For a code unit the facts must name exactly the bodies the request asks for, and the object must define them. For
/// the data unit the facts must name no bodies, and the object must define the names in `dataNames` or, if that is
/// null, each global that `module` defines and other objects can see. A tier-1 object must also pass
/// `hotObjectRefusal`, as one that is lowered in this run does. This is meant to catch a valid object that belongs to
/// another unit, as a mistake in the cache keys could cause.
///
/// `module` is used only for the data unit without `dataNames`.
llvm::Error preLinkCheck(const LoweredUnit &l, CachedKind kind, const UnitRequest &request,
                         mlir::ModuleOp module, const std::vector<std::string> *dataNames = nullptr) {
    const bool isData = kind == CachedKind::DataUnit;
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(why);
    };
    std::vector<std::string> want;
    if (isData && dataNames) {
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
    // `lowerUnitModule` checks this for an object lowered in this run, which one from the cache is not.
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
    if (!hit && absent)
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
        // `manifestLookup` found no object under this key. If the one that will be lowered is stored, it is under this
        // key.
        entry.key = *known;
        options_.manifest->reused.fetch_add(1, std::memory_order_relaxed);
        if (options_.stats && recordStats)
            options_.stats->record("JIT link + load", Clock::now() - t0);
        return false;
    }
    const Digest content = isData ? moduleStructureDigest(module) : unitContentDigest(module);
    std::string lines;
    appendUnitRequestKey(request, lines);
    entry.key = cache.key(kind,
                          isData ? llvm::StringRef(request.moduleName) : llvm::StringRef(headName(unit)),
                          currentLoweringReason(), content, lines);
    entry.key.objectName = request.moduleName;
    if (known && options_.manifest) {
        options_.manifest->keysChecked.fetch_add(1, std::memory_order_relaxed);
        if (known->digest != entry.key.digest)
            options_.manifest->keysDiffer.fetch_add(1, std::memory_order_relaxed);
    }
    if (options_.manifest && manifestId != UINT32_MAX) {
        // For a tier-1 object the feedback is recorded too, so that `fallbackLookup` can ask for it in a later run.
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
    // A code unit whose object is found through the manifest needs no module.
    std::optional<UnitCacheKey> absentKey;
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
    // Unless the manifest's key is reused, the key is computed from the very module that is lowered.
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
    m->release()->erase();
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
    // Each slice is cloned from its own globals, not from a clone of the whole data unit, so the slices can be made
    // on several threads. Before main the compile threads have nothing else to do. The results are put together in
    // the order of the slices, as `produceDataSlicesSerial` does.
    if (options_.startupEager)
        return produceDataSlicesSerial(cancel, use);
    const unsigned n = lowering_.dataSliceGlobals;
    // The number of slices follows from the facts alone. The full plan reads the module, which may still be loading,
    // so it is made only when a slice has to be built. A global's slice depends only on its name and the number of
    // slices, so the names in the facts, the manifest and the plan agree.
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
    // Parts that run on other compile threads take over this thread's reason, for the cache keys and the host's hooks,
    // and its function name, for a handler of LLVM's fatal errors.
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
            // A slice whose object is found through the manifest needs no module.
            std::optional<UnitCacheKey> absentKey;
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
                    p.entry.facts = encodeUnitFacts(p.slice);   // now, because the slices' facts are merged below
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
        for (uint32_t k = 0; k < slices; ++k)
            one(k);
    // The error of the first slice that failed, in the order of the slices, so that it does not depend on the
    // threads.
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
    // Slice 0 becomes the unit's `object`, and the others its `moreObjects`. The number of slices, a power of two, is
    // known only once slice 0 is built, because it comes from the definitions in the clone. In the cache each slice
    // is an object of its own, with the object name `eco-data.<k>`.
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
                entry.facts = encodeUnitFacts(slice);   // now, because the slices' facts are merged below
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

/// Returns what to store in the cache for the objects of `lowered`: one element for each of `entries`, empty for an
/// object that came from the cache. The objects are copied, so this must run before the link, which consumes them.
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

/// Returns whether `text` contains `name` with no letter, digit, `_`, `.` or `-` directly before or after it, so that
/// `eco-data.1` is not found in `eco-data.10`. Returns false for an empty `name`.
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

/// Returns the indices of the `entries` whose objects from the cache may have caused a link to fail with the message
/// `error`.
///
/// There are none if the message says that the code slab did not supply memory, which is no object's fault. If the
/// message names any of the objects, they are the named ones that came from the cache. Otherwise they are all that
/// did.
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
    // An object from the cache has a stable ABI, because an object without one is not stored (below).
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
        // The object from the cache may be bad. If nothing stayed linked, a fresh object is tried. If that then fails
        // with the same message, the cache was not to blame and its entries are kept. In all other cases the
        // implicated entries are removed. If something stayed linked, the unit cannot be linked again.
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
    // Only now that the unit is published are its objects handed to the cache. An object that changed the ABI of a
    // function is withheld, which is what the assumption above relies on.
    const LowerReason why = currentLoweringReason();
    for (size_t k = 0; k < entries.size(); ++k)
        cache->linked(entries[k].key, why,
                      abi.stable ? std::move(copies[k]) : std::optional<CachedUnit>());
    if (runProf_ && isCode)
        runProfilePublished(unit, entries[0].key);
    return llvm::Error::success();
}

UnitRequest LazyEngine::request(uint32_t unit) const {
    if (unit == dataUnitId())
        return dataUnitRequest(lowering_);
    UnitRequest r = unitRequestFor(plan_, unit, lowering_);
    r.counting = unitCounting(unit);
    r.profiling = unitProfiling(unit);
    if (unitSwapSites(unit))
        r.loopSwap = loopSites_ ? LoopSwap::LazySites : LoopSwap::Sites;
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
    // This stack walk steps over the host's own frames with a private copy of libunwind, whose cache never holds the
    // JIT's unwind data. Without that copy it would use the public one, and search the unwind data of every JIT
    // object at each host frame of each collection. The result would be right but slow, with nothing to show why, so
    // it is refused.
    if (!Elm::StackUnwind::privateUnwinderLinked())
        return llvm::make_error<LoweringError>(
            LoweringStage::Symbols,
            "this JIT host does not link the private libunwind copy (eco::private_unwind, "
            "cmake/EcoPrivateUnwind.cmake) that the GC stack walk over JIT frames needs (HEAP_101)");
#endif
    const uint32_t units = (uint32_t)plan_.units.size();
    const auto &fns = plan_.index.functions;
    const int64_t tid = currentTid();
    // From here on no hook can be added.
    started_ = true;
    // Whether tier-1 objects can be published. If not, that is no error: the run goes on at tier 0.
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
                  // Each of the following fields is written only if the run has the thing it describes.
                  ((counting_.empty()
                        ? std::string()
                        : std::string(" tier_detect=") + tierDetectName(options_.tierDetect) +
                              " tier_hot_calls=" + std::to_string(options_.tierHotCalls)) +
                   (swapSites_.empty() ? std::string()
                                       : std::string(" tier_swap=") + tierSwapName(options_.tierSwap)) +
                   (profiling_.empty() ? std::string()
                                       : std::string(" tier_profile=") +
                                             unitProfilingName(options_.tierProfile)) +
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

    // The stubs.
    {
        auto blockScope = startScope(stats, "start: stub block");
        auto stubs = StubBlock::create(jit_->codeSlab(), fns, 0, (uint32_t)fns.size(),
                                       reinterpret_cast<const void *>(&__eco_jit_resolver));
        blockScope.reset();
        if (!stubs)
            return llvm::make_error<LoweringError>(LoweringStage::Link,
                                                   llvm::toString(stubs.takeError()));
        stubs_ = std::move(*stubs);
        // The symbols of the stubs and slots are normally defined by the generator below, when a link asks for one.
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

        // Tells the garbage collector's stack walk what the program's addresses are. The whole slab is code that can
        // have frames, so units linked later need no range of their own. The stubs and lazy entries have no frame,
        // and the resolver's is never on the stack during a collection. No code of the program can run yet, as
        // `JitCode` requires.
        {
            namespace JitCode = Elm::StackUnwind::JitCode;
            const auto [slabLo, slabHi] = jit_->codeSlabRange();
            jitCodeIds_.push_back(JitCode::add(slabLo, slabHi, JitCode::Kind::Code));
            const auto [stubLo, stubHi] = stubs_->codeRange();
            jitCodeIds_.push_back(JitCode::add(stubLo, stubHi, JitCode::Kind::Stubs));
            // A sample taken in a stub or a lazy entry belongs to the engine and not to a unit.
            if (codeIndex_)
                codeIndex_->add(stubLo, stubHi, kEngineUnit, 0);
#if defined(__x86_64__) && defined(__ELF__)
            // Only this form of the resolver is registered. The arm64 one is unverified, and on other targets the
            // resolver only ends the process.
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
    // The counters, one word for each unit. They are taken from the slab here, before any unit is linked, so that no
    // link changes the protection of their pages, and every unit can reach its word with a 32-bit displacement. The
    // garbage collector need not know of them, since they are only numbers.
    if (!counting_.empty()) {
        auto pageScope = startScope(stats, "start: counter page");
        std::string error;
        counterPage_ = CounterPage::create(jit_->codeSlab(), units, error);
        if (!counterPage_)
            return llvm::make_error<LoweringError>(LoweringStage::Link, error);
        if (options_.startupEager) {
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
    // The memory for the call-target profile, taken here for the same reasons. A unit gets its block just before its
    // first object is linked, and the generator here then defines the block's symbol. If the slab is too small, the
    // run goes on without a profile. No unit has been lowered yet, so none asks for one.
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
    // The words for loop swapping, taken here for the same reasons. The transfer area carries a loop's values from
    // tier-0 code into its entry. The garbage collector need not look at it, because nothing can collect while it
    // holds a value that is still to be read.
    if (!swapSites_.empty()) {
        auto pageScope = startScope(stats, "start: swap page");
        std::string error;
        // In the lazy modes each unit with swap sites has a region, which holds its count of transfers and a loop word
        // for each site id. The unit's symbol then names the region.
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
        // The units' own words are normally defined by the generator below.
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
    // The symbols of stubs, slots, counters and swap words, defined when a link first asks for them. If the program
    // had a function with the name of a symbol that is already defined, such as one of the runtime, the generator
    // would never be asked and the other symbol would win silently. So this looks for such a clash, and for a program
    // function with the name of a slot, counter or swap word, and reports it with the message that defining the
    // symbols at once would give.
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
            if (swap && name.consume_front(kSwapWordPrefix)) {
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
    // An exit through the runtime then stops the background work first.
    eco_set_before_exit_hook(&stopEngineBeforeExit);

    // The data unit comes first, because the other units refer to its globals by their distance.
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
    // Then the start-up and pinned units, or all units.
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
    // A speculative job begins when its thread takes it, so the row has the same time twice.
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
        // After a lowering for a first call, or before main, the thread goes on to publish the unit within this piece
        // of work.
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
            // Not reported, since the unit is lowered again on its first call.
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
        // The unit was lowered ahead, so publishing it is a piece of work of its own.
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
            // Tier-1 code can take the place of tier-0 code only if both kept the ABI of the functions. This is
            // settled before the scheduler counts the unit as published, and so before it can be queued as hot.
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
    // All this is recorded before the scheduler counts the unit as published and lets the mutator go on.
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
    // Only the first thread to fail reports.
    if (gLateReporter.test_and_set())
        blockForever();
    if (options_.lateFailure) {
        options_.lateFailure(function, line);
    } else {
        // What the program has printed goes out first; `_Exit` would lose it.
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
    // The link may make pages with published code writable, so no JIT code may run meanwhile. Until `start` has
    // returned, no program runs. After that the mutator must be parked.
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
    // The hashes for the unit log, taken before the link consumes the objects. They are found by the object's name,
    // since slices that define nothing are missing from what the link returns.
    llvm::StringMap<std::string> shas;
    if (log_) {
        shas[lowered.object->getBufferIdentifier()] = objectHash(lowered.object->getBuffer());
        for (const auto &more : lowered.moreObjects)
            shas[more->getBufferIdentifier()] = objectHash(more->getBuffer());
    }
    // The names that come from outside the program, for the symbol check. A check that fails before the link returns
    // `LinkLeftNoTrace`.
    std::vector<std::string> outside;
    // A function of another unit is reached through its stub or slot, never by the address of a body.
    for (const std::string &n : lowered.externalNames)
        if (llvm::StringRef(n).starts_with(kLazyBodyPrefix) ||
            llvm::StringRef(n).starts_with(kHotBodyPrefix))
            return llvm::make_error<LinkLeftNoTrace>(
                "the unit references " + n +
                ", the body of a function of another unit (CGEN_106, CGEN_107)");
    // The counter, swap word and profile block that the unit may refer to are its own, and only if its request asks for
    // them. An object that breaks this, for example one made for another request and found in the cache by mistake, is
    // refused.
    const std::string ownCounter =
        !isData && unitCounting(unit) != UnitCounting::None
            ? std::string(kUnitCounterPrefix) + plan_.index.functions[plan_.units[unit].members[0]].name
            : std::string();
    const bool sited = !isData && unitSwapSites(unit);
    const std::string ownSwapWord =
        sited ? std::string(kSwapWordPrefix) + plan_.index.functions[plan_.units[unit].members[0]].name
              : std::string();
    if (!sited && !lowered.swap.empty())
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit has swap facts and its request no swap sites (CGEN_109)");
    // In the lazy modes a unit has one digest for each site, and its region must have a loop word for each.
    if (sited && loopSites_ && !lowered.swap.empty() &&
        (lowered.swap.siteDigests.size() != lowered.swap.entries.size() ||
         lowered.swap.entries.size() > siteBase_[unit + 1] - siteBase_[unit]))
        return llvm::make_error<LinkLeftNoTrace>(
            "the unit's lazy swap facts do not fit its region (CGEN_110)");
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
        // The words that all units share in the lazy modes.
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
    // The unit's block must exist before the link, which asks for its address. If there is no room, the unit counts
    // in the shared sink. A unit keeps its block for the whole run, so an object linked in a second attempt must use
    // it in the same way.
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
    // One object, or the slices of the data unit together.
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
            linked.emplace_back();   // no slice defined anything
    }
    const auto tLinked = std::chrono::steady_clock::now();
    const JitObject *object = &linked[0];
    ledger_.commit(lowered.gcReport);
    // The table that names call targets. Other threads read it without a lock once it is ready.
    if (isData && !descNamesReady_.load(std::memory_order_relaxed) &&
        options_.tierProfile == UnitProfiling::Targets && !profiling_.empty()) {
        for (const JitObject &o : linked)
            for (const JitSymbol &sym : o.symbols)
                if (llvm::StringRef(sym.name).starts_with("__eco_evaldesc_") && sym.address)
                    descNames_.add(sym.address, sym.name);
        descNames_.seal();
        descNamesReady_.store(true, std::memory_order_release);
    }
    // Kept to be compared with the unit's tier-1 code.
    if (sited) {
        swapFacts_[unit] = lowered.swap;
        if (!lowered.swap.empty()) {
            swapSitesLinked_.fetch_add(lowered.swap.entries.size(), std::memory_order_relaxed);
            swapUnitsLinked_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // An initialiser must not touch the Elm heap: this is not the mutator, and the words that compiled code allocates
    // and keeps its roots with are null on this thread. One that calls a function not published yet ends the run
    // (`failFromInitialiser`).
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
                // Its symbols are defined now, so the unit cannot be linked again.
                return llvm::createStringError(std::errc::invalid_argument,
                                               "unit %u: no address for %s", unit,
                                               lowered.bodies[k].c_str());
            }
            bodies[k] = it->second;
        }
    }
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
    if (!isData && !publishHooks_.empty()) {
        const auto [codeLo, codeHi] = bounds(object->code);
        for (const PublishHook &hook : publishHooks_)
            hook(unit, 0, codeLo, codeHi);
    }
    // From here on the program can reach the unit.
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
    // The stubs may not exist yet.
    if (!loaded_.load())
        return refuse("the engine has not started");
    std::lock_guard<std::mutex> lock(linkMutex_);
    // The barrier can still be registered here, because it need be registered only before its first use.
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
    // The slots cannot change during the check, since every publication holds the link lock.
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
    // The rules on references are those of `linkAndPublish`, and stricter.
    std::vector<std::string> outside;
    for (const std::string &n : lowered.externalNames) {
        if (llvm::StringRef(n).starts_with(kLazyBodyPrefix) ||
            llvm::StringRef(n).starts_with(kHotBodyPrefix))
            return refuse("the object references " + n +
                          ", a body it does not define (CGEN_106, CGEN_107)");
        // Tier-1 code does not count.
        if (llvm::StringRef(n).starts_with(kUnitCounterPrefix))
            return refuse("the object references the counter " + n +
                          ": a tier-1 object carries no counter (CGEN_108)");
        // It does not test whether to move a loop either. Only loop entries read the transfer area.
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
    // If a function cannot collect garbage, its callers may keep no roots during the call. So the object must be
    // right about the functions it calls, and its own functions must not collect if their tier-0 code could not,
    // since units linked since then may rely on it.
    if (llvm::Error err = ledger_.check(lowered.gcReport))
        return refuse(oneLine(llvm::toString(std::move(err))));
    if (llvm::Error err = ledger_.checkRelower(lowered.gcReport))
        return refuse(oneLine(llvm::toString(std::move(err))));
    // Room is kept in the slab for units that the program needs to go on. Only links and the start take from it, so
    // the free bytes cannot change between this test and the link.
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
    // A loop can move only if both tiers' objects have the same loops, with the same numbers and the same values to
    // carry over. Otherwise the object is published without that. This comes after the seam, with which a test
    // changes the facts. In the lazy modes the entries are objects of their own, so there is nothing to compare here.
    const bool swapKnown = unit < swapFacts_.size() && !loopSites_;
    const bool swapAny = !lowered.swap.empty() || (swapKnown && !swapFacts_[unit].empty());
    bool arm = swapKnown && swapPage_ && !lowered.swap.empty() && lowered.swap == swapFacts_[unit];

    // From here on, a `std::bad_alloc` that reaches this function ends the run. One thrown by the link can leave the
    // slab's link window open.
    try {
        // If this fails, nothing of the object is defined and the window is closed.
        auto object = jit_->linkObject(std::move(lowered.object), lowered.bodies,
                                       LinkPlacement::FreshPages);
        if (!object)
            return refuse("the link failed: " + oneLine(llvm::toString(object.takeError())));
        if (options_.tierSeam)
            (void)options_.tierSeam(TierSeam::HotAfterLink, unit, &lowered);
        ledger_.commitRelower(lowered.gcReport);
        // All addresses are found before any slot changes.
        llvm::StringMap<uint64_t> where;
        for (const JitSymbol &s : object->symbols)
            where[s.name] = s.address;
        std::vector<uint64_t> bodies(u.members.size(), 0);
        for (size_t k = 0; k < u.members.size(); ++k) {
            auto it = where.find(lowered.bodies[k]);
            if (it == where.end() || !jit_->codeSlab().contains(it->second))
                // The object stays in the slab, and nothing leads to it.
                return refuse("the linked object has no address for " + lowered.bodies[k]);
            bodies[k] = it->second;
        }
        // The addresses of the loop entries by site number.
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
        // After this every core sees the new code. Only then may a slot lead to it.
        CoreSync::beforeRedirect();
        // From here on nothing is refused. Running out of memory still ends the run.
        hot_[unit] = 1;
        if (!slotsKept())
            for (size_t k = 0; k < u.members.size(); ++k)
                stubs_->redirect(u.members[k], bodies[k]);
        // In the lazy modes other than `LazyCheck`, each loop with a site now counts down to its request, and the
        // monitor, if it runs, looks for that.
        if (loopScanner_ && options_.tierSwap != TierSwap::LazyCheck && unit < swapFacts_.size()) {
            const size_t n = swapFacts_[unit].entries.size();
            for (uint32_t k = 0; k < n; ++k) {
                swapPage_->wantLoop(unit, k, loopRequestAfter_);
                loopScanner_->add({unit, k, siteBase_[unit] + k});
            }
            loopWanted_.fetch_add(n, std::memory_order_relaxed);
        }
        // Tier-0 loops may use the entries once this store is seen. The table is kept, since they can read it at any
        // time.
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
        // For the unit log. The compile thread reads these after it has taken the unit from the scheduler's queue.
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
    // Counts the first calls that entered tier-1 code. Tests take them as the evidence that such code runs. In sync
    // mode a unit that is to tier must be at tier 1 by now.
    if (hotBody_ && mainStartedFlag_.load(std::memory_order_relaxed)) {
        if (body != 0 && body == hotBody_[i].load(std::memory_order_acquire))
            tierEntries_.fetch_add(1, std::memory_order_relaxed);
        else if (options_.tierSync && tierEligible_[unit] &&
                 // In the modes that keep the slots, every call enters tier 0.
                 !slotsKept() &&
                 (tierSelected_.empty() || tierSelected_[unit]) &&
                 scheduler_->tierState(unit) != TierState::Abandoned)
            tierFirstCallsTier0_.fetch_add(1, std::memory_order_relaxed);
    }
    return reinterpret_cast<void *>(body);
}

void LazyEngine::failFromInitialiser(uint32_t i) {
    // Not an error that could be returned. Waiting would never end, since no unit can be published until the
    // initialiser returns.
    const std::string &n = plan_.index.functions[i].name;
    llvm::StringRef requesting = tlLoweringFunction;
    reportFatal(requesting.empty() ? n : requesting.str(),
                "a unit initialiser called " + n + " through its stub");
}

void LazyEngine::markMainStarted() {
    if (options_.moduleLoad)   // a test can hold the load back until now
        options_.moduleLoad->mainStarted();
    // The monitor starts first, so that before the scheduler learns that main has started it is known whether hot units
    // will be found.
    if (hotMonitor_ && tierOn_.load()) {
        std::string why;
        if (hotMonitor_->start(why)) {
            mainNs_ = hotMonitor_->startedNs();
            // If only the sampler could not start, the run goes on with counting.
            if (eitherSource_ && !eitherSource_->sampling()) {
                tierSamplingOffDetail_ = eitherSource_->sampleOff();
                if (options_.verbose)
                    std::fprintf(stderr, "%stier: sampling off (%s), counting alone\n",
                                 options_.fatalPrefix.c_str(), tierSamplingOffDetail_.c_str());
            }
        } else {
            tierOffDetail_ = why;
            // In forced mode units need not be found hot.
            if (options_.tierHotNs != 0 && !options_.tierSync)
                stopTiering(TierOff::Timer);
            else if (options_.verbose)
                std::fprintf(stderr, "%stier: sampling off (timer)\n", options_.fatalPrefix.c_str());
        }
    }
    // Before the scheduler is told, because in sync mode that call already makes tier-1 objects.
    tierLookupsOpen_.store(true, std::memory_order_release);
    // A loop may wait for its entry only if the monitor runs, which is what sees its request.
    if (loopWait_ && swapPage_ && hotMonitor_ && hotMonitor_->startedNs() != 0) {
        swapPage_->setWait(true);
        loopWaitOn_ = true;
    }
    scheduler_->markMainStarted();
    mainStartedFlag_.store(true, std::memory_order_relaxed);
    // The host enters main through its stub, without `resolve`, so this first call is counted here.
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
    // The offsets were found on the thread that loaded the program, and the lowered code relies on them. It cannot be
    // changed now, so if they do not hold on this thread the program cannot run.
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
        t.runProfJoinNs = (uint64_t)r.joinNs.load();
        if (countSource_)
            t.runProfLowBarVerdicts = countSource_->lowBarVerdicts();
    }
    return t;
}

void LazyEngine::stopHotDetection(bool writeLog) {
    if (!hotMonitor_)
        return;
    std::lock_guard<std::mutex> lock(hotStopMutex_);
    const bool ran = hotMonitor_->startedNs() != 0;
    // `stop` returns when the monitor's thread has made its last round and ended.
    hotMonitor_->stop();
    if (!writeLog || !log_ || !ran || hotLogWritten_)
        return;
    hotLogWritten_ = true;
    HotLog hot;
    hotSource_->describe(hot);
    // Each unit's row has its tier state at this moment.
    HotMonitor *monitor = hotMonitor_.get();
    UnitScheduler *scheduler = scheduler_.get();
    log_->writeHot(formatHotCsv(hot, *monitor, mainNs_.load(), [scheduler](uint32_t unit) {
        return tierStateName(scheduler->tierState(unit));
    }));
    // One row for each unit whose key the run profile noted.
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
    // One row for each unit with a call-target profile. A profile that was not read for tier 1 is read now, which the
    // last column shows.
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
    // For each unit whose profile was read:
    //
    //   unit <u> <head> read <tier|exit> count <n> over_ns <t> snap_ns <t> void <0|1>
    //   l <text>           the layout
    //   w <word>...        the words as they were read
    //   t <text>           the feedback's text, line by line
    //   d <digest>         the feedback's digest, or - if there is none
    //   end
    //
    // `count` is the unit's counter when its words were read, or 0 if they were not read or no units are counted.
    // `over_ns` is when the unit was found hot and `snap_ns` when its words were read, both from the start of the
    // monitor, or -1 if that did not happen. A void unit used the shared sink, so it has no words.
    std::string out = "# eco-run feedback v2 min=" +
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
            for (const ProfileSite &site : f.sites) {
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
        if (!rec.read || !rec.byTier)   // a profile read at exit does not count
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
    if (!rec.isVoid && rec.layout.words == 0) {   // the layout has no words, so there is no block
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
    if (log_) {
        rec.snapWords = words;
        rec.snapCount = count;
        rec.snapNs = monotonicNs();
    }
}

SpeculationNote LazyEngine::speculationNote(uint32_t unit) const {
    return scheduler_->speculationNote(unit);
}

void LazyEngine::finishForExit() {
    // First, because work that is waited for below may be waiting for the module. A load that has not begun never
    // does; one that is parsing ends first.
    if (options_.moduleLoad)
        options_.moduleLoad->stopForExit();
    if (!scheduler_)
        return;
    // A test host can have this wait, up to a limit, for the tier work to finish before the scheduler closes.
    bool drainTimedOut = false;
    const bool firstCall = !exitNoted_.exchange(true);
    // With a detector that counts, the monitor makes its last round before that wait. So a unit that reached the
    // threshold just before the exit can still be found and queued, however short the program was. A sampler alone
    // stops after the wait.
    if (firstCall && options_.tierDrainLimit.count() > 0 && !counting_.empty())
        stopHotDetection(/*writeLog=*/false);
    if (firstCall && options_.tierDrainLimit.count() > 0 &&
        !scheduler_->waitTierIdle(options_.tierDrainLimit)) {
        drainTimedOut = true;
        std::fprintf(stderr, "%stier test: drain timed out\n", options_.fatalPrefix.c_str());
    }
    // The monitor stops before the scheduler closes, so that it queues nothing then.
    stopHotDetection(/*writeLog=*/false);
    const int64_t startNs = monotonicNs();
    const ExitWait w = scheduler_->finishForExit();
    // The files of the log's end, now that each unit's tier state is final.
    stopHotDetection(/*writeLog=*/true);
    if (log_ && w.first && options_.speculate != SpeculatePolicy::Off) {
        const int64_t endNs = startNs + std::chrono::duration_cast<std::chrono::nanoseconds>(w.wait).count();
        log_->row(UnitLog::Events, "-4,exit,%" PRId64 ",%.6f,,,,%.6f,%u,%" PRIu64 ",none,exit\n",
                  currentTid(), log_->seconds(startNs), log_->seconds(endNs), w.jobsWaited,
                  w.heldBytesDropped);
    }
    if (!w.first)
        return;
    // What came of tiering: a row in the unit log, and a record that a test host can check once the engine is gone.
    const LazyTotals t = totals();
    if (log_ && t.tierPolicy)
        log_->row(UnitLog::Events,
                  "-5,tier-check,,%.6f,,,,,,,none,entries=%" PRIu64 " first_calls_tier0=%" PRIu64
                  " published=%u\n",
                  log_->seconds(monotonicNs()), t.tierEntries, t.tierFirstCallsTier0,
                  t.tierPublished);
    // The same for loop swapping.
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
        // For each unit with an armed entry, how often a loop moved. This shows entries that were made for nothing.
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
/// Returns whether two levels have the same split facts, because their parameters are equal.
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
    // The facts are no unit's work. To the host's hooks they are shown under a name of their own, on every path from
    // here. They are computed on this thread alone, and that can be cancelled. Other threads may be cloning units from
    // the module meanwhile.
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
        // This may wait for the module to be loaded.
        auto mod = sourceModule();
        if (!mod) {
            if (options_.verbose)
                std::fprintf(stderr, "%stier: stopped (tier split facts: %s)\n",
                             options_.fatalPrefix.c_str(), oneLine(llvm::toString(mod.takeError())).c_str());
            return false;
        }
        // The facts that an earlier run stored. If they are bad, the cache is told, and they are computed.
        const uint64_t workStart = monotonicNs();
        const symscan::ProgramScan *scan = options_.moduleLoad ? options_.moduleLoad->scan() : options_.scan.get();
        if (std::unique_ptr<llvm::MemoryBuffer> item = std::move(options_.cachedTierFacts)) {
            auto loaded = decodeSplitFacts(*mod, item->getBuffer(), scan);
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
                                     /*serial=*/true, scan);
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
    // Without profiling this run must not use an object that was made from feedback.
    if (!options_.tierFeedbackFallback || profiling_.empty() || !options_.manifest)
        return false;
    const std::optional<ProgramManifest::HotFeedback> recorded = options_.manifest->hotFeedback(unit);
    if (!recorded)
        return false;
    // The key depends on the digest of the feedback only, so feedback with nothing but the digest gives the key of
    // the recorded request. It is only looked up, never lowered.
    std::shared_ptr<UnitFeedback> fb;
    if (recorded->present) {
        fb = std::make_shared<UnitFeedback>();
        fb->digest = hexOfDigest(recorded->digest);
    }
    if ((fb ? fb->digest : std::string()) == (request.feedback ? request.feedback->digest : std::string()))
        return false;   // it is this run's own request, which was just looked up
    UnitRequest previous = request;
    previous.feedback = std::move(fb);
    // The manifest gives a key only if its recorded request equals this one, so the two runs' requests differ in the
    // feedback alone.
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
    // The scheduler's clock must count from the same moment as the log's.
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
    // Every return below goes through here; an exception that leaves the function does not. If there is an object, its
    // row is written when it is published or dropped.
    auto finish = [&](TierLowerResult result, const std::string &why) {
        if (result != TierLowerResult::Deferred)   // a later job of the unit, if there is one, writes the row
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
    // A test host can have the job wait until the exit cancels it.
    if (options_.tierHoldLower && cancel) {
        while (!cancelled())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return finish(TierLowerResult::Cancelled, "");
    }
    if (cancelled())
        return finish(TierLowerResult::Cancelled, "");
    // The scheduler's mutex makes this thread see the facts. A job that only looks up does without them.
    if (!lookupOnly && !tierFactsUsed_)
        return finish(TierLowerResult::Abandoned, "lowering: the tier split facts were not built");
    // The call-target profile must be read before the request is made, because the feedback is part of its key. The
    // lowering statistics leave this job out, since their rows are those of tier 0. Running out of memory only gives
    // the unit up here, because no link has begun.
    std::shared_ptr<const UnitFeedback> feedback;
    if (!profiling_.empty()) {
        readProfile(unit, /*byTier=*/true);
        feedback = profileFeedback(unit);
    }
    try {
        UnitRequest req = hotUnitRequestFor(plan_, unit, lowering_);
        req.feedback = feedback;
        // The object gets the unit's loop entries if its tier-0 code can use them. In the lazy modes each entry is an
        // object of its own.
        if (unitSwapSites(unit) && options_.tierSwap != TierSwap::Check && !loopSites_)
            req.loopSwap = LoopSwap::Entries;
        TierJob job;
        // A tier job runs only after main has started. The flag makes sure that otherwise the cache is not used.
        const bool looked =
            options_.unitCache && tierLookupsOpen_.load(std::memory_order_acquire);
        // First the object for this run's feedback, then that of an earlier run's, both without the module. If the
        // unit's `lookupHot` has done this, it is not done again.
        std::optional<UnitCacheKey> absentKey;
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
            // The scheduler queues the unit again when the facts are ready, unless tiering stops or the exit begins
            // first.
            note.done = looked;
            note.absent = absentKey;
            return finish(TierLowerResult::Deferred, "");
        }
        std::optional<mlir::OwningOpRef<mlir::ModuleOp>> m;
        if (!hit) {
            auto mod = sourceModule();
            if (!mod)
                return finish(TierLowerResult::Abandoned,
                              "lowering: " + oneLine(llvm::toString(mod.takeError())));
            // Finds what the feedback's descriptors lead to, and has the module contain those symbols. The feedback's
            // digest stays the same, and so does the key.
            req.feedback = resolveFeedbackArms(*tierFactsUsed_, req.feedback);
            const std::vector<std::string> extra =
                req.feedback ? armImportNames(*tierFactsUsed_, *req.feedback) : std::vector<std::string>();
            auto built = buildUnitModuleFor(*mod, *tierFactsUsed_, plan_, unit, extra);
            if (!built)
                return finish(TierLowerResult::Abandoned,
                              "lowering: " + oneLine(llvm::toString(built.takeError())));
            m = std::move(*built);
            // If the cache has a bad object, this removes it, and the unit is lowered.
            hit = looked && cacheLookup(unit, CachedKind::HotUnit, **m, req, /*lookup=*/true,
                                        /*recordStats=*/false, job.entry, job.lowered, unit,
                                        absentKey ? &*absentKey : nullptr);
        }
        if (hit) {
            // No other tier-1 object is stored (below).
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
        if (feedback) {
            std::lock_guard<std::mutex> plock(profileMutex_);
            ProfileRecord &pr = profileRecords_[unit];
            pr.tierHit = hit && !viaFallback;   // the other kind of hit is counted apart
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
        // What to store once the unit is published. The link consumes the object, so it is copied. The diagnostics
        // stay in the copy, as they do for tier 0.
        if (looked && !hit) {
            CachedUnit copy;
            copy.object = llvm::MemoryBuffer::getMemBufferCopy(
                job.lowered.object->getBuffer(), job.lowered.object->getBufferIdentifier());
            copy.facts = encodeUnitFacts(job.lowered);
            job.copy = std::move(copy);
        }
        job.lowered.diagnostics.clear();   // the tier-0 lowering has already printed the unit's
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
            // Normally the link had not begun, since `publishHot` ends the run for a `std::bad_alloc` that the link or
            // a later step throws.
            error = "out of memory before the link";
            objectAtFault = false;
        }
        if (UnitObjectCache *cache = options_.unitCache; cache && job.cache != 0) {
            if (error.empty()) {
                // Only now that the unit is published.
                cache->linked(job.entry.key, LowerReason::TierUp, std::move(job.copy));
            } else if (job.entry.hit && objectAtFault &&
                       !llvm::StringRef(error).contains(CodeSlab::kExhaustedPrefix) &&
                       !llvm::StringRef(error).contains(kTierSlabReserveRefusal)) {
                // The object from the cache may be at fault, so it is removed. The unit is not lowered again.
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

// The loop entries of the lazy modes, each made when its loop asks for it.

static_assert(kTierLoopRequestAfterMax < kLoopWordNever && kLoopWordNever + 1 == kLoopWordLimit,
              "the countdown stays below the loop word's other states (HEAP_108)");

std::pair<uint32_t, uint32_t> LazyEngine::siteOf(uint32_t site) const {
    if (siteBase_.empty() || site >= loopSites_)
        return {UINT32_MAX, UINT32_MAX};
    // The last unit whose first id is not above `site`. A unit without ids has the same first id as the next one.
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
    // The loop goes round until its word changes. This value sends it on in tier-0 code.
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
        // If the scheduler took the request and ended it at once, it has already done this through `droppedEntry`.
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
    // The host's hooks get the entry's name, and the public name of its function is what a failure reports.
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
    // A test host can have the job wait until the exit cancels it.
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
        auto mod = sourceModule();   // may wait for the module to be loaded
        if (!mod)
            return finish(TierLowerResult::Abandoned, oneLine(llvm::toString(mod.takeError())));
        UnitRequest req = hotUnitRequestFor(plan_, unit, lowering_);
        // The entry goes on with the unit's work in tier 1, so it gets the same feedback.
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
        // Loop entries are not put in the unit cache.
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
        lowered->diagnostics.clear();   // the tier-0 lowering has already printed the unit's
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
    // Every return below goes through here; an exception that leaves the function does not. A loop that waits for an
    // entry it will not get is sent on.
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
    // The entry must be the one that the tier-0 loop jumps to, and made from the same loop with the same values to
    // carry over.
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
    // The order is that of `publishHot`, with one store to the loop's word in place of those to the slots.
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
        // Nothing can fail from here on, apart from running out of memory.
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
/// The function that `setThreadFatalPark` set for the calling thread, or null.
thread_local ThreadFatalPark tlFatalPark = nullptr;
} // namespace

void setThreadFatalPark(ThreadFatalPark park) { tlFatalPark = park; }

void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason)) {
    if (tlFatalPark)
        tlFatalPark(reason, beforePark);
    if (!absorbableLowerReason(tlLoweringReason) || !onCompileThread())
        return;
    // Earlier than that, the thread may hold a lock of the MLIR context that all threads share. If it were parked
    // with the lock, the run and its exit would hang.
    if (!inUnitBackendStage())
        return;
    LazyEngine *e = LazyEngine::running();
    if (!e || !e->scheduler_)
        return;
    // The unit's row in the unit log. The unit is found by the function this thread is working for.
    const int number = UnitScheduler::currentThreadNumber();
    // The row of a loop entry is written when the scheduler ends its job.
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
    e->scheduler_->absorbFatalOnThisThread(beforePark, reason);   // returns only if this is no background job
}

namespace {

/// The prefix of the lines that `defaultFatalHandler` prints. Set once by `installDefaultFatalHandlers` and never
/// freed.
std::string *gFatalPrefix = nullptr;

/// Handles LLVM's fatal errors and failed allocations as `installDefaultFatalHandlers` describes. `reason` is LLVM's
/// message.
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

// The run profile.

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
    // The join stores its predictions and then reads `ready`. This stores `ready` and then reads the predictions. So
    // whichever comes second sees the other's store, and the unit is not missed. If both see it, the exchange makes
    // one of them count it. That needs the sequentially consistent order.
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
    // In forced mode the monitor may not have found the units hot, although they are treated so.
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
            continue;   // published too recently to say that it is not hot
        }
        snap.observations.push_back(std::move(o));
    }
    return snap;
}

void LazyEngine::runProfileJoin(int64_t nowNs) {
    RunProf &r = *runProf_;
    std::shared_ptr<const rp::RunProfileRead> read = options_.unitCache->runProfile();
    if (!read)
        return;   // the cache is still reading it, so the next round asks again
    r.joined = true;
    r.joinNs.store(std::max<int64_t>(1, nowNs - mainNs_.load()));
    const rp::ProfileSection *own = read->own();
    if (own) {
        r.records.store((uint32_t)own->records.size());
        r.runs.store(own->runs);
    }
    if (r.mode != rp::RunProfileMode::On)
        return;
    // The units that earlier runs of this program predict to be hot. If there are too many, those that were hot in
    // the most runs are taken.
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
    // Units published from now on look the predictions up themselves. This does it for the earlier ones.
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
    // Some unit will probably get hot, so the facts for tier 1 may be prepared before one does.
    if (r.lb && !published->empty())
        scheduler_->profileJoined(/*prepareEarly=*/true);
    // From now on speculation takes first the units that the cache lists as linked by the last recorded run, in the
    // order of that record. Those already published are left out.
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
    // The last round does nothing, so that the exit does not wait for it.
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
        return;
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
