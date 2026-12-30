//===- EcoUnitCounters.h - Finding hot units by counting ------------------===//
//
// Tiering must find out, while a program runs, which of its units, the pieces that the JIT compiles separately, are
// busy enough to be compiled again at a higher level. This component finds them by counting. The tier-0 code of a
// counted unit, which is the code it has before that, adds 1 to a word of memory when one of the unit's functions is
// entered, and in one form also when a loop goes round again. This component does not generate that code, and does
// not decide what happens to a hot unit. It supplies the words, and turns their values into findings.
//
// `EcoTiering.h` describes units and tiers, and its `TierDetect` says which runs count. `EcoHotSampler.h` defines
// `HotSource`, the interface of a detector, and the monitor thread that polls one. `UnitCounting` in
// `EcoObjectLowering.h` says exactly what is counted.
//
// - `CounterPage` is the memory: one 8-byte counter word for each unit, in the code slab, the range of addresses that
//   holds the JIT's code and data. A 32-bit pc-relative reference from any JIT code reaches it.
// - `CountSource` is the hot source that counts. Each poll compares the words of the counted units that have not been
//   reported yet with a threshold, and reports those that have reached it. Such a report is called a verdict, and a
//   unit gets at most one. The source uses no signal and no timer.
// - `EitherSource` is a hot source made of two, one that samples and a `CountSource`. A unit is hot when either finds
//   it so.
//
// A `CountSource` has two thresholds. The full bar is the ordinary one. The low bar is the full bar divided by
// `kProfileLowBarDivisor`, and at least 1. It replaces the full bar for the units chosen with
// `CountSource::setLowBar`, which is meant for those that earlier runs give reason to expect to be hot.
//
// The words are shared between threads without a lock. Only the mutator, the thread that runs the program, writes
// them, with an ordinary load, add and store, and other threads read them with relaxed atomic loads. A reader may
// therefore see a count that is a little old. That is harmless, because a count is a heuristic: an old value can
// delay a verdict or, at the last poll, lose it, and what the program computes does not depend on verdicts.
//
// This header includes neither LLVM nor MLIR. The ThreadSanitizer project `test/jit-tier-tsan` compiles it and its
// source outside the main build.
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

/// The counter words of a program's units, in whole pages of the code slab. Word `u` belongs to unit `u`.
///
/// `create` takes the pages from the slab. They stay readable and writable, and are given back only when the slab is
/// destroyed, so the words outlive the `CounterPage` but not the slab. A copy refers to the same words.
///
/// The words hold integers only, so the garbage collector does not need to know about them.
class CounterPage {
public:
    /// Takes pages from `slab` for `units` words, all 0, and at least one page. Returns null if the slab cannot supply
    /// them, and then sets `error` to its `CodeSlab::exhaustedMessage`. Otherwise `error` is left alone.
    ///
    /// It must not be called while a link window of the slab is open (see `CodeSlab::allocate`). Later links do not
    /// change the protection of the pages.
    static std::unique_ptr<CounterPage> create(CodeSlab &slab, uint32_t units, std::string &error);

    /// Returns the address of unit `u`'s word, for the symbol through which the unit's code reaches it (see
    /// `kUnitCounterPrefix`). `u` must be less than `units()`, which is not checked.
    uint64_t address(uint32_t u) const { return base_ + 8ull * u; }
    /// Returns a pointer to the first word, as `CountSource::attach` wants it. The pointer is valid as long as the
    /// slab. While the program runs, the words must be read atomically, as `read` does.
    const uint64_t *words() const { return reinterpret_cast<const uint64_t *>(base_); }
    /// Returns the count of unit `u`, or 0 if there is no such unit. May be called on any thread, and the value may be
    /// a little old.
    uint64_t read(uint32_t u) const;
    /// Returns the number of units that the page was created for.
    uint32_t units() const { return units_; }
    /// Returns the address of the first page.
    uint64_t start() const { return base_; }
    /// Returns the size of the pages in bytes, which is more than the words need unless they fill the last page.
    uint64_t bytes() const { return bytes_; }

private:
    /// Creates an object without pages, for `create` to fill in.
    CounterPage() = default;
    uint64_t base_ = 0, bytes_ = 0;
    uint32_t units_ = 0;
};

/// The hot source that counts, named "count", or "count-loops" if the counts include loops.
///
/// A unit's measure is the value of its counter word, and the unit is hot when that reaches its threshold: the full
/// bar, `Config::hotCalls`, or the low bar after `setLowBar`. Only the units whose entry in `Config::counted` is
/// nonzero are looked at.
///
/// The source does not own the words. `attach` says where they are, and until it is called every count reads as 0 and
/// `poll` does nothing.
///
/// A source cannot be copied or moved. Apart from `start` and `poll`, its member functions may be called on any thread
/// while it runs.
class CountSource final : public HotSource {
public:
    /// The settings of a count source.
    struct Config {
        /// One entry for each unit of the program, nonzero if the unit's code counts.
        std::vector<uint8_t> counted;
        uint64_t hotCalls = kTierHotCalls;     ///< The full bar. 0 counts as 1.
        bool loops = false;                    ///< Whether the code counts loops too. It decides only the name.
    };

    /// Creates a source that has no words and is not running.
    explicit CountSource(Config config);

    /// Sets the counter words: one for each entry of `Config::counted`, that of unit `u` at index `u`. Null means that
    /// there are none.
    ///
    /// The source keeps the pointer. The words must outlive the last call of `poll`, `describe` and `score`.
    void attach(const uint64_t *words);

    /// Always succeeds.
    bool start(std::string &why) override;
    /// Changes nothing that a caller can see: the words stay readable, and a later `poll` works as before.
    void stop() override;
    /// Reports units in the order of their numbers. Does nothing before the first `start`.
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return config_.loops ? "count-loops" : "count"; }
    /// Replaces the contents of `log`. Each counted unit whose count is not 0 at the time of the call gets a row.
    ///
    /// The pairs and columns are those of `HotSampler`, all zero, followed by the source's own, so that a reader of
    /// the sampler's log can read this one. The own pairs are `detect`, which is the source's name, and `hot_calls`,
    /// `counted` and `scans`, which are the results of `hotCalls`, `countedUnits` and `scans`. The own column is the
    /// tail column `calls`, which is the count.
    void describe(HotLog &log) override;
    /// Returns the unit's count, or 0 if it is not a counted unit.
    uint64_t score(uint32_t unit) const override;

    /// Returns how many units count.
    uint32_t countedUnits() const { return countedUnits_; }
    /// Returns how many calls of `poll` found the source started and its words set. A call counts even if every counted
    /// unit already had its verdict.
    uint64_t scans() const { return scans_.load(std::memory_order_relaxed); }
    /// Returns how many units have been given a verdict, at either bar.
    uint32_t verdicts() const { return verdicts_.load(std::memory_order_relaxed); }
    /// Returns `Config::hotCalls` as it was given, so 0 is not turned into 1.
    uint64_t hotCalls() const { return config_.hotCalls; }

    /// Gives `unit` the low bar, `lowBarCalls()`, instead of the full one. A poll that is already running may still use
    /// the full bar.
    ///
    /// It has no effect on a unit that has its verdict, does not count, or does not exist. It cannot be undone.
    void setLowBar(uint32_t unit);
    /// Returns whether `unit` was given its verdict at the low bar, with a count below the full bar. Inside an
    /// `EitherSource` this is only the count source's own verdict, and `EitherSource::by` tells which source's
    /// verdict counts. The answer is settled before `poll` returns the verdict.
    bool lowBarVerdict(uint32_t unit) const;
    /// Returns the low bar: the full bar divided by `kProfileLowBarDivisor`, and at least 1.
    uint64_t lowBarCalls() const { return lowBarCalls_; }
    /// Returns how many units `lowBarVerdict` is true for.
    uint32_t lowBarVerdicts() const { return lowBarVerdicts_.load(std::memory_order_relaxed); }

private:
    /// Returns the word of `unit`, or 0 if no words are attached. `unit` must be an index of `Config::counted`.
    uint64_t load(uint32_t unit) const;

    const Config config_;
    uint32_t countedUnits_ = 0;
    /// The counter words, or null if there are none. Not owned. They must outlive the last call of `poll`, `describe`
    /// and `score`.
    std::atomic<const uint64_t *> words_{nullptr};
    /// `started_` lets `poll` work. `stopped_` is set by `stop` and cleared by `start`, and nothing reads it.
    std::atomic<bool> started_{false}, stopped_{false};
    std::atomic<uint64_t> scans_{0};
    std::atomic<uint32_t> verdicts_{0};
    /// The counted units without a verdict, in unit order. Once the source is made, only `poll` uses it.
    std::vector<uint32_t> pending_;
    /// For each unit, bit 0 says that it has the low bar, and bit 1 that it was given its verdict there.
    std::unique_ptr<std::atomic<uint8_t>[]> lowBar_;
    uint64_t lowBarCalls_ = 1;
    std::atomic<uint32_t> lowBarVerdicts_{0};
};

/// The hot source that runs a sampling source and a `CountSource` together, for `TierDetect::Both` and `BothLoops`.
/// It is named "both", or "both-loops" if the count source counts loops.
///
/// It owns the two sources, and each keeps its own rules and its own threshold. A unit is reported once, when the
/// first of them reports it, and `by` tells which one that was. If both do so in the same poll, it is the sampling
/// source.
///
/// Counting needs nothing from the system but sampling does. If the sampling source cannot start, the run therefore
/// goes on with counting alone. `sampling` and `sampleOff` tell.
///
/// The score in a verdict is the measure of the source that gave it, so with a `HotSampler` it is either a count or
/// sampled CPU time. `score` and `totals` are always those of the sampling source.
///
/// A source cannot be copied or moved. `score`, `totals`, `describe` and the functions this class adds may be called on
/// any thread while it runs, if the sampling source allows it for its own functions, as `HotSource` requires.
class EitherSource final : public HotSource {
public:
    /// Which source gave a unit its verdict. `None` means that the unit has no verdict.
    enum class By : uint8_t { None, Sample, Count };

    /// Creates a source over `sample`, which samples, and `count`. Neither may be null. `units` is the program's number
    /// of units, and a verdict on a unit whose number is not below it is ignored.
    ///
    /// `describe` expects `sample` to describe itself with the pairs and columns of `HotSampler`.
    EitherSource(std::unique_ptr<HotSource> sample, std::unique_ptr<CountSource> count,
                 uint32_t units);

    /// Succeeds even if the sampling source cannot start, and then leaves `why` alone. The reason is in `sampleOff`.
    bool start(std::string &why) override;
    void stop() override;
    void poll(int64_t nowNs, std::vector<HotVerdict> &over) override;
    const char *name() const override { return loops_ ? "both-loops" : "both"; }
    /// Replaces the contents of `log` with one log for both sources. A row is given to each unit that either source
    /// gives one.
    ///
    /// The pairs are those of the sampling source; then `detect`, which is this source's name, `hot_calls`, `counted`
    /// and `scans`; then `sampling`, `by_sample` and `by_count`. `sampling` is `off` if the sampling source could not
    /// start, and otherwise `on`. The last two are the numbers of verdicts by each source.
    ///
    /// The columns are those of the sampling source. The tail columns are `calls`, the count, and `by`, the text that
    /// `eitherByName` gives for the unit.
    void describe(HotLog &log) override;
    /// Returns the sampling source's measure of `unit`, which for `HotSampler` is CPU time in nanoseconds.
    uint64_t score(uint32_t unit) const override { return sample_->score(unit); }
    /// Returns the sampling source's totals.
    HotSourceTotals totals() const override { return sample_->totals(); }

    /// Returns whether the sampling source is running. It is false before `start`, after `stop`, and if the sampling
    /// source could not start.
    bool sampling() const { return sampling_.load(std::memory_order_acquire); }
    /// Returns why the sampling source could not start, or an empty string if it could or `start` has not been called.
    std::string sampleOff() const;
    /// Returns which source gave `unit` its verdict, or `None` if it has none or there is no such unit.
    By by(uint32_t unit) const;
    /// Returns how many units have their verdict from `source`, which is 0 for `None`. A unit that both sources find
    /// hot counts only for the first, so `CountSource::verdicts` can be larger than the number for `Count`.
    uint32_t verdictsBy(By source) const;

    /// Returns the sampling source. The reference is valid as long as this object.
    HotSource &sample() { return *sample_; }
    /// Returns the count source. The reference is valid as long as this object.
    CountSource &count() { return *count_; }

private:
    /// Moves the verdicts in `scratch_`, which `source` gave, to `over`, and records them as given by it. Drops those
    /// on units that have a verdict already or do not exist. Only `poll` calls it.
    void take(By source, std::vector<HotVerdict> &over);

    const std::unique_ptr<HotSource> sample_;
    const std::unique_ptr<CountSource> count_;
    const uint32_t units_;
    const bool loops_;                   ///< Whether the count source counts loops.
    std::atomic<bool> sampling_{false};
    mutable std::mutex mutex_;           ///< Guards `sampleOff_`. Mutable so that `sampleOff` can lock it.
    std::string sampleOff_;
    /// For each unit, its `By`. Written by `poll` and read on any thread, as are the two counts.
    std::unique_ptr<std::atomic<uint8_t>[]> by_;
    std::atomic<uint32_t> bySample_{0}, byCount_{0};
    std::vector<HotVerdict> scratch_;    ///< Used only inside `poll`, and kept to reuse its memory.
};

/// Returns "sample", "count", or an empty string for `None`. The text is static.
const char *eitherByName(EitherSource::By by);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_COUNTERS_H
