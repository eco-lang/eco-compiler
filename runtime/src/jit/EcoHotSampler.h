//===- EcoHotSampler.h - Finding hot units while a program runs -----------===//
//
// Hot detection for eco-run's tiering (plans/eco-run-tiering-05-hot-sampler.md,
// SYS_014). Four pieces:
//
// - `HotSource`: the seam between "how hotness is measured" and the monitor.
//   A source is started on the mutator just before the guest's main, is asked
//   periodically which units crossed its threshold, and describes what it
//   measured for the unit log's `hot.csv`.
// - `HotSampler`: the source named `sample`. A POSIX timer on the mutator's
//   own CPU-time clock sends the reserved signal `kTierSampleSignal` to the
//   mutator; the handler stores the interrupted pc and the timer's overrun
//   count into a `SampleRing`; `poll` attributes each pc to a unit through a
//   `UnitCodeIndex` and sums each unit's sampled CPU against theta. It is the
//   only code that touches `sigaction`, the timer, the ring and the handler.
// - `UnitCodeIndex`: address to unit, written by the engine's publication
//   hook and read by the sampler's `poll`.
// - `HotMonitor`: the thread that polls a source every `kTierMonitorPeriod`,
//   remembers when each unit was found hot and tells a listener.
//
// A sample is one delivered signal. It stands for `1 + overrun` periods of
// mutator CPU (`kTierSamplePeriod` in EcoTiering.h says why): never count
// signals where CPU time is meant.
//
// This header and its source include neither LLVM nor MLIR: the standalone
// ThreadSanitizer project test/jit-tier-tsan compiles them with g++.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_HOT_SAMPLER_H
#define ECO_JIT_HOT_SAMPLER_H

#include "EcoTiering.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace eco::jit {

// What a pc that lies in no unit is attributed to: the engine's own code (the
// stub block), or anything else (the runtime, the kernels, libc).
inline constexpr uint32_t kEngineUnit = UINT32_MAX - 1;
inline constexpr uint32_t kHostUnit = UINT32_MAX;

/**
 * A unit a hot source found over its threshold, with the measure that put it
 * there (for the sampler: its sampled CPU in nanoseconds).
 */
struct HotVerdict {
    uint32_t unit = 0;
    uint64_t score = 0;
};

/**
 * What a hot source measured, as the unit log's `hot.csv` shows it: the
 * `key=value` pairs of the first line in order, the names of its per-unit
 * columns, and one row of cells per unit it has a measure for, in unit order.
 */
struct HotLog {
    struct Row {
        uint32_t unit = 0;
        std::vector<std::string> cells;   // one per entry of `columns`
        std::vector<std::string> tail;    // one per entry of `tailColumns`
    };
    std::vector<std::pair<std::string, std::string>> pairs;
    std::vector<std::string> columns;
    // Columns a source adds after `over_s`, at the end of each line (the
    // counting source's `calls`, CGEN_108). Empty for the sampler, whose
    // file is then unchanged.
    std::vector<std::string> tailColumns;
    std::vector<Row> rows;
};

/**
 * The counts a hot source that samples contributes to the run's totals
 * (`LazyTotals::tierSamples`, `tierSampledNs`, `tierSamplesDropped`). All 0
 * for a source without samples.
 */
struct HotSourceTotals {
    uint64_t samples = 0;     // signals attributed (units, engine and host)
    uint64_t sampledNs = 0;   // the CPU time they stand for
    uint64_t dropped = 0;     // samples lost to a full ring
};

/**
 * One way of measuring which units are hot.
 *
 * The monitor is its only caller while a program runs: `start` on the mutator
 * just before the guest's main, `poll` on the monitor thread, `stop` from the
 * thread that ends the run. `describe`, `score` and `totals` may be called on
 * any thread; `describe` gives the final picture only after `stop` and the
 * monitor's last `poll`.
 */
class HotSource {
public:
    virtual ~HotSource() = default;

    // Starts measuring the calling thread, the mutator. Returns false with
    // the reason in `why` when it cannot; nothing is left armed then.
    virtual bool start(std::string &why) = 0;

    // Stops measuring. Idempotent; any thread. What was measured stays
    // readable, and one more `poll` collects what was still on its way.
    virtual void stop() = 0;

    // Appends to `over` each unit that crossed the source's threshold since
    // the last call, once per unit and run. `nowNs` is the monotonic time of
    // the call. Monitor thread only (or, with no monitor running, one thread).
    virtual void poll(int64_t nowNs, std::vector<HotVerdict> &over) = 0;

    // The source's name in logs: "sample" (or "count", "count-loops").
    virtual const char *name() const = 0;

    // Fills `log` with what the source measured.
    virtual void describe(HotLog &log) = 0;

    // The measure of `unit` so far (0 for a unit out of range). Any thread.
    virtual uint64_t score(uint32_t unit) const = 0;

    // The sample counts so far. Any thread.
    virtual HotSourceTotals totals() const { return {}; }
};

/**
 * A single-producer single-consumer ring of samples.
 *
 * The producer is the sample signal's handler, which runs on the mutator only
 * and cannot interrupt itself; the consumer is whoever polls. `push` is
 * async-signal-safe: two atomic loads, one slot write, one atomic store. A
 * full ring drops the sample and counts it.
 */
class SampleRing {
public:
    struct Entry {
        uint64_t pc = 0;           // the interrupted instruction
        uint32_t weight = 0;       // 1 + the timer's overrun count
        uint32_t generation = 0;   // the `start` whose timer made it
    };

    // A ring of `capacity` entries, which must be a power of two.
    explicit SampleRing(uint32_t capacity);

    // Adds `e`; returns false and counts a drop when the ring is full.
    bool push(const Entry &e) noexcept;

    // Moves up to `max` entries, oldest first, into `out`; returns how many.
    size_t pop(Entry *out, size_t max) noexcept;

    // Forgets every entry. Only while nothing consumes.
    void clear() noexcept;

    // Samples dropped by a full ring since the ring was made.
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

    uint32_t capacity() const noexcept { return mask_ + 1; }

private:
    std::unique_ptr<Entry[]> slots_;
    uint32_t mask_;
    std::atomic<uint32_t> head_{0};       // next entry to pop; written by the consumer
    std::atomic<uint32_t> tail_{0};       // next entry to push; written by the producer
    std::atomic<uint64_t> dropped_{0};
};

/**
 * Which unit's code an address belongs to.
 *
 * `add` appends a record to a log that is never moved or freed while the
 * index lives; one thread at a time calls it (the engine's publication hook
 * under the link lock, and the loading thread before the program runs).
 * `find` is for one reader thread at a time: it first takes the records
 * published since its last call into a map of its own, then looks the address
 * up. Neither waits for the other. The engine adds a unit's record before any
 * slot points at the unit's code, so a pc sampled in that code is found by
 * any `find` made after the sample was taken.
 */
class UnitCodeIndex {
public:
    struct Hit {
        uint32_t unit = kHostUnit;   // a unit id, kEngineUnit or kHostUnit
        int tier = 0;                // 0 or 1 for a unit; 0 otherwise
    };

    // An index of at most `maxRecords` records (at most the default).
    explicit UnitCodeIndex(uint32_t maxRecords = kChunks * kChunkRecords);
    ~UnitCodeIndex();
    UnitCodeIndex(const UnitCodeIndex &) = delete;
    UnitCodeIndex &operator=(const UnitCodeIndex &) = delete;

    // Records that [lo, hi) is code of `unit` at `tier`. An empty range is
    // ignored. A record past the capacity is dropped and counted in `full`:
    // its addresses then count as host.
    void add(uint64_t lo, uint64_t hi, uint32_t unit, int tier);

    // Returns what `pc` belongs to.
    Hit find(uint64_t pc);

    // Records `find` kept out of its map because their range overlaps an
    // earlier one. Objects are linked one at a time into the slab, so this
    // stays 0.
    uint64_t overlaps() const noexcept { return overlaps_.load(std::memory_order_relaxed); }

    // Records dropped by a full log.
    uint64_t full() const noexcept { return full_.load(std::memory_order_relaxed); }

    // Records in the log.
    uint32_t size() const noexcept { return count_.load(std::memory_order_acquire); }

    static constexpr uint32_t kChunks = 1024;
    static constexpr uint32_t kChunkRecords = 4096;

private:
    struct Record {
        uint64_t lo, hi;
        uint32_t unit;
        int32_t tier;
    };
    struct Range {
        uint64_t hi;
        uint32_t unit;
        int32_t tier;
    };
    const uint32_t maxRecords_;
    std::atomic<Record *> chunks_[kChunks];
    std::atomic<uint32_t> count_{0};      // records published; written by `add`
    std::atomic<uint64_t> full_{0};
    // The reader's side.
    std::map<uint64_t, Range> byStart_;   // by `lo`
    uint32_t taken_ = 0;                  // records already in `byStart_` or refused
    std::atomic<uint64_t> overlaps_{0};
};

/**
 * The hot source that samples the mutator (SYS_014).
 *
 * `start` installs the handler for `kTierSampleSignal` (leaving it installed
 * for the life of the process), and creates and arms a timer on the calling
 * thread's CPU-time clock that signals that thread only. One sampler runs per
 * process at a time. The handler drops, as a stray, an instance that did not
 * come from the current timer or arrived on another thread; everything else
 * goes into a process-lifetime ring as {pc, 1 + overrun, generation}.
 *
 * `poll` drains the ring, attributes each pc through the index, and adds
 * `weight x period` to the unit's sampled CPU; a unit is over when that sum
 * reaches `hotNs`.
 */
class HotSampler final : public HotSource {
public:
    struct Config {
        uint32_t units = 0;                                      // the plan's unit count
        uint64_t periodNs = (uint64_t)kTierSamplePeriod.count(); // timer interval and weight unit
        uint64_t hotNs = (uint64_t)kTierHotCpu.count();          // theta
    };

    HotSampler(UnitCodeIndex &index, Config config);
    ~HotSampler() override;

    bool start(std::string &why) override;
    void stop() override;
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return "sample"; }
    void describe(HotLog &log) override;
    uint64_t score(uint32_t unit) const override { return unitCpuNs(unit); }
    HotSourceTotals totals() const override;

    // The sampled CPU of `unit` in nanoseconds so far. Any thread.
    uint64_t unitCpuNs(uint32_t unit) const;
    // The signals attributed to `unit` so far. Any thread.
    uint64_t unitSamples(uint32_t unit) const;
    // Whether the timer is armed.
    bool running() const { return running_.load(); }
    // The sum of the weights of the samples taken so far, in periods.
    uint64_t weight() const { return weight_.load(std::memory_order_relaxed); }
    // Instances and ring entries dropped as not this run's, since `start`.
    uint64_t strays() const;
    // The generation of the latest `start` (0 before the first).
    uint32_t generation() const { return generation_; }

    // The handler, for tests that call it directly: `info` is a `siginfo_t *`
    // and `context` a `ucontext_t *`.
    static void onSample(int signo, void *info, void *context);
    // The process-lifetime ring the handler writes (made by the first call).
    static SampleRing &ring();
    // Whether the action installed for `kTierSampleSignal` is the sampler's.
    static bool handlerInstalled();

private:
    UnitCodeIndex &index_;
    const Config config_;
    std::atomic<bool> running_{false};
    bool started_ = false;       // `start` succeeded at least once
    uint32_t generation_ = 0;
    uint64_t droppedAtStart_ = 0, strayAtStart_ = 0;
    // Written by `poll`, read anywhere.
    std::unique_ptr<std::atomic<uint64_t>[]> unitNs_, unitSamples_;
    std::unique_ptr<bool[]> over_;   // `poll` only
    std::atomic<uint64_t> samples_{0}, weight_{0}, hostNs_{0}, engineNs_{0}, ringStray_{0};
    std::atomic<uint64_t> tier1Ns_{0};   // of the units' sampled CPU: in tier-1 bodies
};

// Whether a sample timer can be created on the calling thread: a
// `timer_create` on its CPU-time clock with `SIGEV_THREAD_ID`, deleted at
// once and never armed. False where a seccomp filter forbids it and off
// Linux x86-64.
bool probeSampleTimer();

/**
 * The thread that watches a hot source.
 *
 * `start`, on the mutator, starts the source and then the thread; the thread
 * polls the source every `period`, and for each unit the source reports
 * records the time and calls the over-listener, on the monitor thread with no
 * lock held. `stop` stops the source first (so nothing new is measured), then
 * lets the thread poll once more and joins it. The thread never touches the
 * Elm heap and takes no lock of the engine. It blocks every signal except
 * SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP and SIGSYS.
 */
class HotMonitor {
public:
    using OverListener = std::function<void(uint32_t unit, uint64_t score)>;

    struct Config {
        uint32_t units = 0;                                   // the plan's unit count
        std::chrono::nanoseconds period = kTierMonitorPeriod;
        void (*threadStarted)() = nullptr;                    // first thing on the thread
        void (*threadEnding)() = nullptr;                     // last thing before it ends
        // Called on the monitor thread after each poll round (the last one,
        // made by `stop`, with `last` true), without any lock of the
        // monitor's; `nowNs` is the round's time. The lazy loop-entry
        // request scan (HEAP_108). Null: nothing.
        std::function<void(int64_t nowNs, bool last)> afterPoll;
    };

    HotMonitor(HotSource &source, Config config);
    // Stops the source and joins the thread.
    ~HotMonitor();
    HotMonitor(const HotMonitor &) = delete;
    HotMonitor &operator=(const HotMonitor &) = delete;

    // Sets what is told of each unit found hot. Only before `start`.
    void setOverListener(OverListener listener) { listener_ = std::move(listener); }

    // On the mutator: starts the source, then the thread. Returns false with
    // the source's reason in `why` when the source cannot start; no thread
    // runs then.
    bool start(std::string &why);

    // Stops the source, lets the thread poll a last time and joins it.
    // Idempotent; any thread but the monitor's.
    void stop();

    // Whether the thread runs.
    bool running() const { return running_.load(); }

    // The monotonic time at which `unit` was found hot, or 0. Any thread.
    int64_t overAt(uint32_t unit) const;

    // How many units were found hot so far. Any thread.
    uint32_t unitsOver() const { return unitsOver_.load(std::memory_order_relaxed); }

    // The monotonic time `start` returned true at, or 0.
    int64_t startedNs() const { return startedNs_.load(); }

    // One poll at time `nowNs`, on the calling thread. For tests and for a
    // host without the thread; never while the thread runs.
    void pollNow(int64_t nowNs);

    HotSource &source() { return source_; }

private:
    void threadMain();

    HotSource &source_;
    const Config config_;
    OverListener listener_;
    std::unique_ptr<std::atomic<int64_t>[]> overAt_;
    std::atomic<uint32_t> unitsOver_{0};
    std::atomic<int64_t> startedNs_{0};
    std::atomic<bool> running_{false};
    std::mutex mutex_;                 // guards `stopping_`; `stopMutex_` serialises `stop`
    std::mutex stopMutex_;
    std::condition_variable cv_;
    bool stopping_ = false;
    std::thread thread_;
    std::vector<HotVerdict> verdicts_;   // the polling thread's scratch
};

// The text of the unit log's `hot.csv` for `log`: the line "# eco-run hot
// samples v1" with the log's pairs, the header "unit,<columns>,state,over_s",
// and one line per row with `state(unit)` and the seconds from `mainNs` to
// `monitor.overAt(unit)` (empty when the unit was never found hot). A log
// with `tailColumns` has their names after `over_s` and each row's `tail`
// cells at the end of its line.
std::string formatHotCsv(const HotLog &log, const HotMonitor &monitor, int64_t mainNs,
                         const std::function<const char *(uint32_t unit)> &state);

// Monotonic nanoseconds (CLOCK_MONOTONIC where there is one).
int64_t hotMonotonicNs();

} // namespace eco::jit

#endif // ECO_JIT_HOT_SAMPLER_H
