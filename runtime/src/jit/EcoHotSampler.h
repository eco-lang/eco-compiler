//===- EcoHotSampler.h - Finding hot units while a program runs -----------===//
//
// Tiering compiles again, at a higher level, only the parts of a program that turn out to be busy, so
// something must find those parts while the program runs. This component does the finding. It defines what a
// detector is, runs one on a thread of its own, and supplies one detector, which samples.
//
// The parts are units, the pieces that the JIT compiles separately; `EcoTiering.h` describes them and the two
// tiers of their code. A unit is hot when a detector's measure of it reaches the detector's threshold. The
// thread that runs the Elm program is called the mutator.
//
// - `HotSource` is the interface of a detector, called a hot source here. It hides what is measured, so the
//   same monitor serves sources that sample and sources that count.
// - `HotMonitor` owns the monitor thread. The thread polls a hot source at regular intervals, notes when each
//   unit was first found hot, and tells a listener.
// - `HotSampler` is the hot source that samples. `TierDetect` says which hosts use it: the default detector
//   counts, and is in `EcoUnitCounters.h`.
// - `formatHotCsv` writes what a source measured as the text of the unit log's file `hot.csv`.
//
// The sampler works in two halves, because a signal handler can do very little. A timer on the mutator's CPU
// time sends the mutator the signal `kTierSampleSignal`. The handler does little more than note, in a
// `SampleRing`, which instruction was interrupted and how many timer periods the sample stands for. The poll,
// on the monitor thread, takes the notes out, looks up the unit of each in a `UnitCodeIndex`, and adds to
// that unit's sampled CPU time. The threshold on that time is called theta.
//
// A sample is one delivered signal, but it is not a fixed amount of time. It stands for one timer period and
// for every further period that passed before it was delivered, which is the timer's overrun count (see
// `kTierSamplePeriod`). The number of periods a sample stands for is its weight. Sampled CPU time is
// therefore the sum of the weights times the period, never the number of samples times the period.
//
// This header and its source include neither LLVM nor MLIR. The ThreadSanitizer project `test/jit-tier-tsan`
// compiles them outside the main build.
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

/// The unit number that stands for the JIT engine's own generated code, the block of stubs through which
/// functions are reached.
inline constexpr uint32_t kEngineUnit = UINT32_MAX - 1;
/// The unit number that stands for every address that a `UnitCodeIndex` finds in none of the ranges it has
/// accepted, such as code of the runtime, the kernels and the C library.
inline constexpr uint32_t kHostUnit = UINT32_MAX;

/// A hot source's finding that a unit is hot.
struct HotVerdict {
    uint32_t unit = 0;
    uint64_t score = 0; ///< The measure that made the unit hot. What it counts depends on the source.
};

/// What a hot source measured, as text ready for `formatHotCsv`.
struct HotLog {
    /// The cells of one unit's line.
    struct Row {
        uint32_t unit = 0;
        std::vector<std::string> cells;   ///< One for each entry of `columns`.
        std::vector<std::string> tail;    ///< One for each entry of `tailColumns`.
    };
    /// Names and values about the whole run, in the order they are written.
    std::vector<std::pair<std::string, std::string>> pairs;
    /// The names of the source's columns. They come after the unit's number.
    std::vector<std::string> columns;
    /// The names of further columns, which come at the end of the line, after those that `formatHotCsv` adds
    /// itself. Empty if the source has none.
    std::vector<std::string> tailColumns;
    /// One row for each unit the source has a measure for, in unit order.
    std::vector<Row> rows;
};

/// The totals of a hot source that samples. All are 0 for a source that does not.
struct HotSourceTotals {
    uint64_t samples = 0;     ///< Samples polled, whether in a unit, the engine's code or host code.
    uint64_t sampledNs = 0;   ///< The CPU time those samples stand for, in nanoseconds.
    uint64_t dropped = 0;     ///< Samples lost because the ring was full.
};

/// A way of measuring which units of a running program are hot.
///
/// A `HotMonitor` drives it: `start` on the mutator, normally just before the program's main, then `poll` on the
/// monitor thread, `stop` on whichever thread ends the run, and after that one more `poll`. An implementation
/// must therefore allow `poll` and `stop` at the same time on different threads. It must also allow `describe`,
/// `score` and `totals` on any thread while the source runs. A caller must not make those three calls while
/// `start` is running.
class HotSource {
public:
    virtual ~HotSource() = default;

    /// Starts measuring. The caller must be the mutator, because an implementation may measure the calling
    /// thread. Returns false if it cannot, and then an implementation must set `why` to the reason and leave
    /// nothing measuring.
    virtual bool start(std::string &why) = 0;

    /// Stops measuring. What was measured stays readable, and one more `poll` collects what has been recorded
    /// but not polled. A measurement still on its way at that poll may be lost. An implementation must accept
    /// the call on any thread, more than once, and without a successful `start`.
    virtual void stop() = 0;

    /// Appends to `over` each unit whose measure has reached the threshold since the last call. `nowNs` is the
    /// time of the call, on the clock of `hotMonotonicNs`. An implementation should report a unit once in a
    /// run. Only one thread at a time may call this.
    virtual void poll(int64_t nowNs, std::vector<HotVerdict> &over) = 0;

    /// Returns the source's name for logs, such as "sample" or "count-loops". The text must stay valid as long
    /// as the source.
    virtual const char *name() const = 0;

    /// Fills `log`, which should be empty, with what the source has measured. The picture is final only after
    /// `stop` and the `poll` that follows it.
    virtual void describe(HotLog &log) = 0;

    /// Returns the measure of `unit` so far, in whatever the source measures by, such as nanoseconds or a
    /// count. An implementation must return 0 for a number that is not a unit's.
    virtual uint64_t score(uint32_t unit) const = 0;

    /// Returns the sample totals so far. This version returns zeros, and a source that does not sample should
    /// keep it.
    virtual HotSourceTotals totals() const { return {}; }
};

/// A queue of fixed capacity that carries samples from a signal handler to another thread.
///
/// There must be one producer and one consumer at a time. The producer, which calls `push`, may be a signal
/// handler. The consumer, which calls `pop`, may be on another thread, and neither waits for the other. A
/// sample that finds the queue full is dropped and counted.
class SampleRing {
public:
    /// One sample.
    struct Entry {
        uint64_t pc = 0;           ///< The address of the interrupted instruction.
        uint32_t weight = 0;       ///< The timer periods the sample stands for: 1 and the timer's overrun count.
        uint32_t generation = 0;   ///< Which `HotSampler::start` made the timer that sent it.
    };

    /// Creates an empty ring for `capacity` entries, which must be a power of two. That is not checked. 0 counts
    /// as 1.
    explicit SampleRing(uint32_t capacity);

    /// Adds `e`, or returns false and counts a dropped sample if the ring is full. Async-signal-safe.
    bool push(const Entry &e) noexcept;

    /// Moves up to `max` entries, oldest first, to `out`, which must have room for `max`. Returns how many it
    /// moved, which is 0 if the ring was empty.
    size_t pop(Entry *out, size_t max) noexcept;

    /// Discards the entries in the ring. This counts as consuming, so it must not run beside `pop`. An entry
    /// pushed meanwhile may stay.
    void clear() noexcept;

    /// Returns how many samples a full ring has dropped since it was made. May be called on any thread.
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

    /// Returns the number of entries the ring has room for.
    uint32_t capacity() const noexcept { return mask_ + 1; }

private:
    // The two positions only ever count up, and wrap around as 32-bit numbers. An entry's place in `slots_` is
    // its position masked with `mask_`.
    std::unique_ptr<Entry[]> slots_;
    uint32_t mask_;
    std::atomic<uint32_t> head_{0};       ///< The next entry to pop. Written by the consumer.
    std::atomic<uint32_t> tail_{0};       ///< The next entry to push. Written by the producer.
    std::atomic<uint64_t> dropped_{0};
};

/// A map from code addresses to the units whose code they are in, which can grow while it is read.
///
/// One thread at a time may call `add`, and one thread at a time may call `find`. The two may run at the same
/// time, and neither waits for the other. A `find` sees every record whose `add` happened before it. For an
/// address sampled in a unit's code to be found, the unit's record must therefore be added before the program can
/// run that code.
///
/// Records are never removed. An index cannot be copied or moved.
class UnitCodeIndex {
public:
    /// What an address belongs to.
    struct Hit {
        uint32_t unit = kHostUnit;   ///< A unit's number, `kEngineUnit` or `kHostUnit`.
        int tier = 0;                ///< The tier the record was added with. 0 for `kHostUnit`.
    };

    /// Creates an empty index with room for `maxRecords` records, or for the default number if that is less.
    explicit UnitCodeIndex(uint32_t maxRecords = kChunks * kChunkRecords);
    ~UnitCodeIndex();
    UnitCodeIndex(const UnitCodeIndex &) = delete;
    UnitCodeIndex &operator=(const UnitCodeIndex &) = delete;

    /// Records that the addresses from `lo` up to but not including `hi` are code of `unit` at `tier`.
    ///
    /// An empty range is ignored. A range that overlaps one accepted earlier is refused when `find` takes it
    /// in, and is counted in `overlaps`. If the index is full, the record is dropped and counted in `full`,
    /// and its addresses count as `kHostUnit`. Throws `std::bad_alloc` if memory for the record cannot be
    /// allocated, and the index is then unchanged.
    void add(uint64_t lo, uint64_t hi, uint32_t unit, int tier);

    /// Returns what `pc` belongs to. It first takes in the records added since the last call, so it changes
    /// the index and its cost grows with their number. Taking them in can throw `std::bad_alloc`.
    Hit find(uint64_t pc);

    /// Returns how many records `find` has refused because their range overlaps that of an earlier one, which
    /// keeps its range. May be called on any thread.
    uint64_t overlaps() const noexcept { return overlaps_.load(std::memory_order_relaxed); }

    /// Returns how many records were dropped because the index was full. May be called on any thread.
    uint64_t full() const noexcept { return full_.load(std::memory_order_relaxed); }

    /// Returns how many records have been added, without the ignored and the dropped ones. May be called on any
    /// thread.
    uint32_t size() const noexcept { return count_.load(std::memory_order_acquire); }

    /// The largest number of chunks, the blocks of records that are allocated as they are needed.
    static constexpr uint32_t kChunks = 1024;
    /// The number of records in one chunk.
    static constexpr uint32_t kChunkRecords = 4096;

private:
    /// A range of code as `add` was given it.
    struct Record {
        uint64_t lo, hi;
        uint32_t unit;
        int32_t tier;
    };
    /// The value for a range in `byStart_`, whose key is the start of the range.
    struct Range {
        uint64_t hi;
        uint32_t unit;
        int32_t tier;
    };
    const uint32_t maxRecords_;

    // The log, written by `add`. A chunk is not moved or freed while the index lives, so `find` can read the
    // first `count_` records while `add` writes the next. An entry of `chunks_` is null until its chunk is needed,
    // and the index owns the chunks.
    std::atomic<Record *> chunks_[kChunks];
    std::atomic<uint32_t> count_{0};
    std::atomic<uint64_t> full_{0};

    // The reader's side, used only by `find`, except that any thread may read `overlaps_`.
    std::map<uint64_t, Range> byStart_;
    uint32_t taken_ = 0;                  ///< How many records of the log `find` has put in `byStart_` or refused.
    std::atomic<uint64_t> overlaps_{0};
};

/// The hot source that samples the mutator, named "sample".
///
/// While it runs, a timer on the CPU time of the thread that called `start` sends that thread
/// `kTierSampleSignal`. A unit's measure is its sampled CPU time in nanoseconds, the sum of what the samples in its
/// code stand for, and the unit is hot when that reaches `Config::hotNs`.
///
/// It works only on Linux x86-64. Elsewhere `start` fails.
///
/// Signal handling belongs to the whole process, which has three consequences:
/// - One sampler can run at a time. Samplers that run one after another share one ring. Once a later one has
///   started, an earlier one must not be polled any more, because it would take the later one's samples.
/// - The signal handler, once installed, stays for the life of the process, because a signal may still arrive
///   after the timer is gone. The default action of the signal would end the process.
/// - A signal that is not from the latest timer, or arrives on another thread than the sampled one, is dropped
///   and counted as a stray. A signal of the latest timer that is still on its way at `stop` may yet become a
///   sample.
///
/// A sampler that has stopped may be started again. Its measures then go on from where they were, while the
/// counts of dropped samples and strays begin again.
///
/// A sampler cannot be copied or moved. Destroying it stops it.
class HotSampler final : public HotSource {
public:
    /// The settings of a sampler.
    struct Config {
        uint32_t units = 0;                                      ///< The program's number of units.
        /// The timer's interval, in nanoseconds of CPU time. It must not be 0.
        uint64_t periodNs = (uint64_t)kTierSamplePeriod.count();
        /// Theta, in nanoseconds. With 0, a unit is hot at its first sample.
        uint64_t hotNs = (uint64_t)kTierHotCpu.count();
    };

    /// Creates a sampler that is not running. It keeps a reference to `index`, which must outlive its last `poll`
    /// and `describe`. `poll` calls `index.find`, so nothing else may do so at the same time.
    HotSampler(UnitCodeIndex &index, Config config);
    ~HotSampler() override;

    /// Fails if this or another sampler is running, if the period is 0, if the signal has a handler that is not
    /// the sampler's, or if the system refuses a call. A foreign handler is left alone.
    ///
    /// A successful start leaves the sampler's handler installed and the signal unblocked on the calling thread,
    /// and `stop` undoes neither. A failed start may leave the same behind. It may also have begun a new
    /// generation, and with it new counts of dropped samples and strays.
    bool start(std::string &why) override;
    void stop() override;
    /// Does nothing before the first successful `start`.
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return "sample"; }
    /// Gives a row to each unit that has at least one sample.
    void describe(HotLog &log) override;
    uint64_t score(uint32_t unit) const override { return unitCpuNs(unit); }
    /// Once the sampler has started, `dropped` is counted for the ring that all samplers share, so the drops of a
    /// later sampler are in it too.
    HotSourceTotals totals() const override;

    /// Returns the sampled CPU time of `unit` so far, in nanoseconds, or 0 if there is no such unit. May be called
    /// on any thread.
    uint64_t unitCpuNs(uint32_t unit) const;
    /// Returns the number of samples in `unit` so far, or 0 if there is no such unit. May be called on any thread.
    uint64_t unitSamples(uint32_t unit) const;
    /// Returns whether the sampler has started and not been stopped.
    bool running() const { return running_.load(); }
    /// Returns the sum of the weights of all samples polled so far, in timer periods. May be called on any thread.
    uint64_t weight() const { return weight_.load(std::memory_order_relaxed); }
    /// Returns how many signals and ring entries were dropped as strays since this sampler's latest generation
    /// began, or 0 if no `start` has succeeded. The signals are counted for the whole process, so any that are
    /// dropped as strays after `stop` count too.
    uint64_t strays() const;
    /// Returns this sampler's latest generation, the number that marks its samples, or 0 if no `start` has begun
    /// one.
    uint32_t generation() const { return generation_; }

    /// Handles one sample signal. It is public so that a test can call it directly.
    ///
    /// `info` must point to a `siginfo_t` and `context` to a `ucontext_t`. Neither is kept. Counts the signal
    /// as a stray if it is not from a timer of the latest generation begun in the process, or if the calling
    /// thread is not the sampled one. Otherwise it pushes a sample to `ring`, which drops it if the ring is
    /// full. Off Linux x86-64 it does nothing. Async-signal-safe.
    static void onSample(int signo, void *info, void *context);
    /// Returns the ring that the handler writes to. It is made by the first call, and lives as long as the
    /// process.
    static SampleRing &ring();
    /// Returns whether the process's handler for `kTierSampleSignal` is the sampler's.
    static bool handlerInstalled();

private:
    UnitCodeIndex &index_;       ///< Not owned. Must outlive the last `poll` and `describe`.
    const Config config_;
    std::atomic<bool> running_{false};

    // Set by `start`.
    bool started_ = false;       ///< Whether a `start` has ever succeeded.
    uint32_t generation_ = 0;
    /// The process-wide counts of dropped samples and strays when `generation_` began, to subtract from later ones.
    uint64_t droppedAtStart_ = 0, strayAtStart_ = 0;

    // Written by `poll` and read on any thread, except `over_`, which only `poll` uses, and `ringStray_`, which
    // `start` resets.
    std::unique_ptr<std::atomic<uint64_t>[]> unitNs_, unitSamples_;
    std::unique_ptr<bool[]> over_;   ///< For each unit, whether it has been reported as hot.
    /// `ringStray_` counts the entries of another generation that `poll` found in the ring.
    std::atomic<uint64_t> samples_{0}, weight_{0}, hostNs_{0}, engineNs_{0}, ringStray_{0};
    std::atomic<uint64_t> tier1Ns_{0};   ///< The part of the units' sampled CPU time spent in tier-1 code.
};

/// Returns whether the system lets the calling thread have a sample timer.
///
/// It creates a timer like the sampler's and deletes it again without starting it. The result is false if the system
/// refuses, as under a seccomp filter that forbids the call, and always off Linux x86-64.
bool probeSampleTimer();

/// A thread that watches a hot source and tells a listener about each unit found hot.
///
/// The thread runs from `start` to `stop`. In each round it waits for the period, or until `stop` is called, polls
/// the source, records the time for each unit reported for the first time, and calls the listener for it. The last
/// round comes after the source has stopped, and takes what has been recorded by then.
///
/// The functions that a host supplies, which are the listener and those in `Config`, are called on this thread, with
/// none of the monitor's locks held by it. They must not call `start` or `stop`, and must not use the Elm heap, which
/// belongs to the mutator. `pollNow` is the exception: it calls the listener on its caller's thread.
///
/// Except on Windows, the thread starts with the signals of `sigfillset` blocked, apart from SIGSEGV, SIGBUS, SIGILL,
/// SIGFPE, SIGABRT, SIGTRAP and SIGSYS. Those seven are blocked only if the thread that calls `start` blocks them.
///
/// A monitor cannot be copied or moved. Destroying it does what `stop` does, so it blocks until the thread has ended.
class HotMonitor {
public:
    /// The function told that `unit` is hot. `score` is that of its `HotVerdict`. It is called at most once for each
    /// unit, in the round that finds the unit hot.
    using OverListener = std::function<void(uint32_t unit, uint64_t score)>;

    /// The settings of a monitor.
    struct Config {
        /// The program's number of units. A report of a unit whose number is not below this is ignored.
        uint32_t units = 0;
        std::chrono::nanoseconds period = kTierMonitorPeriod; ///< The wait between two rounds.
        /// Called first on the new thread. May be null.
        void (*threadStarted)() = nullptr;
        /// Called last before the thread ends. May be null.
        void (*threadEnding)() = nullptr;
        /// Called after the poll of each round of the thread, if it is set. `nowNs` is the time of the round, on the
        /// clock of `hotMonotonicNs`, and `last` says whether it is the last one.
        std::function<void(int64_t nowNs, bool last)> afterPoll;
    };

    /// Creates a monitor whose thread is not running. It keeps a reference to `source`, which must outlive it.
    HotMonitor(HotSource &source, Config config);
    ~HotMonitor();
    HotMonitor(const HotMonitor &) = delete;
    HotMonitor &operator=(const HotMonitor &) = delete;

    /// Sets the function that is told of each unit found hot, in place of any earlier one. Without one, units are only
    /// recorded. It must not be called while the thread runs.
    void setOverListener(OverListener listener) { listener_ = std::move(listener); }

    /// Starts the source and then the thread. Call it on the mutator, as `HotSource::start` requires.
    ///
    /// Returns false, with the reason in `why`, if the thread is already running or the source cannot start. No
    /// thread is started then.
    ///
    /// An exception from creating the thread, such as `std::system_error` if the system refuses it, reaches the caller.
    /// The source is then left started, until `stop`, and except on Windows the calling thread is left with the signals
    /// blocked that the monitor thread would have started with.
    bool start(std::string &why);

    /// Stops the source, lets the thread make its last round, and waits for it to end. If the thread is not running,
    /// only the source is stopped. May be called more than once, and on any thread but the monitor's own.
    void stop();

    /// Returns whether the thread is running.
    bool running() const { return running_.load(); }

    /// Returns when `unit` was first found hot, on the clock of `hotMonotonicNs`, or 0 if it was not or there is no
    /// such unit. May be called on any thread.
    int64_t overAt(uint32_t unit) const;

    /// Returns how many units have been found hot. May be called on any thread.
    uint32_t unitsOver() const { return unitsOver_.load(std::memory_order_relaxed); }

    /// Returns when `start` last succeeded, on the clock of `hotMonotonicNs`, or 0 if it never has. `stop` does not
    /// change it.
    int64_t startedNs() const { return startedNs_.load(); }

    /// Polls the source once on the calling thread, as if the time were `nowNs`, and records units and tells the
    /// listener as a round of the thread does. `Config::afterPoll` is not called. It is for tests and for a host
    /// without the thread, and must not be called while the thread runs.
    void pollNow(int64_t nowNs);

    /// Returns the source the monitor was created with, which the monitor does not own.
    HotSource &source() { return source_; }

private:
    /// Runs the monitor thread: one round per period until `stopping_` is set, and then the last one.
    void threadMain();

    HotSource &source_;                ///< Not owned. Must outlive the monitor.
    const Config config_;
    OverListener listener_;
    std::unique_ptr<std::atomic<int64_t>[]> overAt_;   ///< The answers of `overAt`, by unit.
    std::atomic<uint32_t> unitsOver_{0};
    std::atomic<int64_t> startedNs_{0};
    std::atomic<bool> running_{false};
    std::mutex mutex_;                 ///< Guards `stopping_`.
    std::mutex stopMutex_;             ///< Held for the whole of `start` and `stop`, so that they run one at a time.
    std::condition_variable cv_;       ///< Signalled when `stopping_` is set.
    bool stopping_ = false;
    std::thread thread_;
    std::vector<HotVerdict> verdicts_;   ///< Used only inside `pollNow`, and kept to reuse its memory.
};

/// Returns the text of the unit log's file `hot.csv`.
///
/// The first line is `# eco-run hot samples v1` followed by the pairs of `log` as `key=value`. The second names the
/// columns: `unit`, the source's columns, `state`, `over_s` and the source's tail columns. Then comes a line for each
/// row of `log`.
///
/// `state` gives the text for a unit's `state` cell and must not return null. If `state` itself is empty, so are the
/// cells. `over_s` is the time in seconds from `mainNs` to `monitor.overAt(unit)`, and is empty for a unit not found
/// hot. The texts are written as they are, without quoting, so they must hold no comma or line break, and the
/// keys and values of `pairs` no space either.
std::string formatHotCsv(const HotLog &log, const HotMonitor &monitor, int64_t mainNs,
                         const std::function<const char *(uint32_t unit)> &state);

/// Returns the time in nanoseconds on a clock that never goes back: `CLOCK_MONOTONIC`, or on Windows
/// `std::chrono::steady_clock`.
int64_t hotMonotonicNs();

} // namespace eco::jit

#endif // ECO_JIT_HOT_SAMPLER_H
