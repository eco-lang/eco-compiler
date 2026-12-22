//===- EcoUnitCounters.h - Unit entry counters and the counting detector --===//
//
// The counting hot detector of eco-run's tiering, an experiment beside the
// sampler (plans/eco-run-tiering-06x5-counting-detector.md, CGEN_108). No
// shipped host selects it: the test hosts do, through the plain engine field
// `LazyEngineOptions::tierDetect` (EcoTierTesting.h).
//
// - `CounterPage`: one 8-byte word per unit of the plan, in whole pages taken
//   from the code slab before any unit is linked. Tier-0 code of a counted
//   unit adds 1 to its unit's word at the entry of every body (and, under
//   `UnitCounting::EntriesAndLoops`, at every loop latch) with a plain load,
//   add and store. The pages stay readable and writable for ever, hold
//   integers only and are never a GC root.
// - `CountSource`: the hot source named `count` (or `count-loops`). Its
//   `poll` reads the words of the counted units that have no verdict yet and
//   reports those at or above the threshold. It installs no signal handler
//   and arms no timer.
// - `EitherSource`: the hot source named `both` (or `both-loops`). It runs a
//   sampling source and a `CountSource` together and reports a unit when
//   either gives it a verdict, once, with the source that gave it.
//
// Only the mutator writes a word; the monitor thread reads it with a relaxed
// atomic load of the aligned 8-byte value. A count is a heuristic: a stale
// read delays a verdict by one monitor period and nothing else depends on it.
//
// This header and its source's `CountSource` part include neither LLVM nor
// MLIR; `CounterPage::create` uses the slab (CodeSlab.h). The standalone
// ThreadSanitizer project test/jit-tier-tsan compiles both with g++.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_COUNTERS_H
#define ECO_JIT_UNIT_COUNTERS_H

#include "EcoHotSampler.h"
#include "EcoTiering.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace eco::jit {

class CodeSlab;

/**
 * The counter words of one run: word `u` belongs to unit `u`.
 */
class CounterPage {
public:
    // Takes `roundUp(8 x units, page)` bytes from `slab` (`CodeSlab::allocate`:
    // whole pages from the code end, readable and writable, zero). Returns
    // null with the slab's exhausted message in `error` when the slab has no
    // room. Call it before any unit is linked: a link re-protects pages only
    // from the code end it finds, so it never touches these.
    static std::unique_ptr<CounterPage> create(CodeSlab &slab, uint32_t units, std::string &error);

    // The address of unit `u`'s word (the value of its `__eco_count.` symbol).
    uint64_t address(uint32_t u) const { return base_ + 8ull * u; }
    // The words, for a `CountSource`.
    const uint64_t *words() const { return reinterpret_cast<const uint64_t *>(base_); }
    // A relaxed read of unit `u`'s word (0 out of range). Any thread.
    uint64_t read(uint32_t u) const;
    uint32_t units() const { return units_; }
    // [start, end) of the pages.
    uint64_t start() const { return base_; }
    uint64_t bytes() const { return bytes_; }

private:
    CounterPage() = default;
    uint64_t base_ = 0, bytes_ = 0;
    uint32_t units_ = 0;
};

/**
 * The hot source that reads unit counters (CGEN_108).
 *
 * `counted[u]` says whether unit `u` has a counter that tier-0 code writes; a
 * unit without one is never read. `attach` gives the words (the counter page
 * exists only once the engine started); before it `poll` reports nothing.
 * `start` cannot fail and `stop` only marks the next `poll` as the last,
 * which also takes every counted unit's final count for `describe`.
 */
class CountSource final : public HotSource {
public:
    struct Config {
        std::vector<uint8_t> counted;          // per unit of the plan: nonzero when it counts
        uint64_t hotCalls = kTierHotCalls;     // the threshold: at least 1
        bool loops = false;                    // the name: "count-loops" instead of "count"
    };

    explicit CountSource(Config config);

    // The words: `counted.size()` of them, unit `u` at index `u`. Once,
    // before `start`; they must outlive the last `poll` and `describe`.
    void attach(const uint64_t *words);

    bool start(std::string &why) override;
    void stop() override;
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return config_.loops ? "count-loops" : "count"; }
    void describe(HotLog &log) override;
    uint64_t score(uint32_t unit) const override;

    // How many units count, how many scans `poll` made, how many units got a
    // verdict. Any thread.
    uint32_t countedUnits() const { return countedUnits_; }
    uint64_t scans() const { return scans_.load(std::memory_order_relaxed); }
    uint32_t verdicts() const { return verdicts_.load(std::memory_order_relaxed); }
    uint64_t hotCalls() const { return config_.hotCalls; }

    // The run profile's low bar (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md
    // Design 7): from the next poll on, `unit` is over at max(1, hotCalls / kProfileLowBarDivisor)
    // instead of hotCalls. Any thread (a relaxed byte the poll reads); setting it twice, or
    // after the unit's verdict, changes nothing.
    void setLowBar(uint32_t unit);
    // Whether `unit`'s verdict came at the low bar, below the full bar. Any thread, after the
    // verdict was reported (the poll's thread wrote it before reporting).
    bool lowBarVerdict(uint32_t unit) const;
    uint64_t lowBarCalls() const { return lowBarCalls_; }
    uint32_t lowBarVerdicts() const { return lowBarVerdicts_.load(std::memory_order_relaxed); }

private:
    uint64_t load(uint32_t unit) const;

    const Config config_;
    uint32_t countedUnits_ = 0;
    std::atomic<const uint64_t *> words_{nullptr};
    std::atomic<bool> started_{false}, stopped_{false};
    std::atomic<uint64_t> scans_{0};
    std::atomic<uint32_t> verdicts_{0};
    // `poll` only: the counted units without a verdict, in unit order.
    std::vector<uint32_t> pending_;
    // The low bar (JitRunProfile): per unit, bit 0 = low bar set, bit 1 = verdict at the low bar.
    std::unique_ptr<std::atomic<uint8_t>[]> lowBar_;
    uint64_t lowBarCalls_ = 1;
    std::atomic<uint32_t> lowBarVerdicts_{0};
};

/**
 * The hot source that runs the sampler and a count source together
 * (`TierDetect::Both`, `BothLoops`; test hosts only, CGEN_108).
 *
 * Each source keeps its own rules. `start` starts the count source, which
 * needs nothing from the system, and then the sampling source; when that one
 * cannot start (no timer, another handler on the sample signal) the run goes
 * on with counting alone, `sampling()` is false and `sampleOff()` has the
 * sampling source's reason. `stop` stops the sampling source first (its timer
 * is deleted) and then the count source, so the monitor's last `poll` takes
 * what the ring still holds and every counted unit's final count. `poll` asks
 * the sampling source and then the count source and reports a unit the first
 * time either names it; `by(unit)` says which one did.
 *
 * `describe` gives one file for both: the sampling source's pairs, then
 * `detect`, `hot_calls`, `counted`, `scans`, then `sampling=on|off` and the
 * verdicts of each source (`by_sample`, `by_count`); the sampling source's
 * columns; and after `over_s` the columns `calls` and `by` (`sample`, `count`
 * or empty for a unit without a verdict). A unit has a row when either source
 * has a measure for it.
 */
class EitherSource final : public HotSource {
public:
    enum class By : uint8_t { None, Sample, Count };

    // `sample` and `count` must not be null; `units` is the plan's unit count.
    EitherSource(std::unique_ptr<HotSource> sample, std::unique_ptr<CountSource> count,
                 uint32_t units);

    bool start(std::string &why) override;
    void stop() override;
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return loops_ ? "both-loops" : "both"; }
    void describe(HotLog &log) override;
    // The sampling source's measure (sampled CPU in nanoseconds).
    uint64_t score(uint32_t unit) const override { return sample_->score(unit); }
    HotSourceTotals totals() const override { return sample_->totals(); }

    // Whether the sampling source runs (false before `start` and when it
    // could not start). Any thread.
    bool sampling() const { return sampling_.load(std::memory_order_acquire); }
    // The sampling source's reason when it could not start; empty otherwise.
    // Any thread.
    std::string sampleOff() const;
    // Which source gave `unit` its verdict (`None`: no verdict, or out of
    // range), and how many verdicts a source gave. Any thread.
    By by(uint32_t unit) const;
    uint32_t verdictsBy(By source) const;

    HotSource &sample() { return *sample_; }
    CountSource &count() { return *count_; }

private:
    void take(By source, std::vector<HotVerdict> &over);

    const std::unique_ptr<HotSource> sample_;
    const std::unique_ptr<CountSource> count_;
    const uint32_t units_;
    const bool loops_;
    std::atomic<bool> sampling_{false};
    mutable std::mutex mutex_;           // guards `sampleOff_`
    std::string sampleOff_;
    // Written by `poll`, read anywhere.
    std::unique_ptr<std::atomic<uint8_t>[]> by_;
    std::atomic<uint32_t> bySample_{0}, byCount_{0};
    std::vector<HotVerdict> scratch_;    // `poll` only
};

// "sample", "count" or "" for `None`.
const char *eitherByName(EitherSource::By by);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_COUNTERS_H
