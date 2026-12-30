//===- LoweringStats.h - Wall-clock phase and MLIR pass timing ------------===//
//
// A compiler driver needs to know where its compile time goes, and this
// component measures it: it adds up wall-clock time under names and prints the
// totals as a table.
//
// Time is recorded at two granularities, kept in two separate tables. A
// *phase* is any span of work a caller chooses to name, timed with a `Scope`
// or reported with `record` or `recordTotal`. An *MLIR pass* is one run of a
// pass, timed by the `mlir::PassInstrumentation` that `makePassInstrumentation`
// builds.
//
// The name is the key. Recordings with equal names in one table share a row,
// which holds the sum of their times and the sum of their counts. A recording
// counts as one, except that a caller of `recordTotal` chooses the count.
// Nothing stops two rows, or two recordings of one row, from covering the same
// stretch of time: a phase can contain another phase or a pass, and several
// threads can record at once. A row or a total can therefore exceed the time
// that really passed.
//
// Some phase rows are figures about the run as a whole, such as a count of
// functions or a time that other rows already cover. A phase whose name starts
// with `eco-run: ` is taken to be such a *summary row*. It is printed, but takes
// no part in the printed total or in any percentage.
//
// Recording is meant to happen on many threads at once. Each thread adds into
// its own shard of the tables, and `print` merges the shards by summing them.
// Creating a shard takes a lock, but adding to one does not. The price is that
// `print` must not run while any thread may still be recording.
//
// Two environment variables add output for tools. `ECO_LOWERING_TIMELINE`
// turns on the *timeline*: lines on stderr that each mark the beginning or the
// end of some work, so that external CPU-usage samples can be lined up with
// them. A `Scope` and the pass instrumentation write such lines, and callers
// can write others with `timelineMark`. `ECO_LOWERING_STATS_CSV` names a file
// to which `print` also writes its totals as CSV. The printed tables cut long
// names and mix time units, so they are not meant to be parsed.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_LOWERING_STATS_H
#define ECO_LOWERING_STATS_H

#include "mlir/Pass/PassInstrumentation.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace eco {

/// A set of accumulated wall-clock timings for named phases and MLIR passes.
///
/// An object has identity: it cannot be copied or moved, and it must outlive
/// every `Scope` and every pass instrumentation that records into it. `record`,
/// `recordTotal` and `recordPass` may be called from several threads at once,
/// but not while `print` runs.
class LoweringStats {
public:
    /// Writes the line `[timeline] <seconds> <thread id> +<name>` (or `-<name>`
    /// when `begin` is false) to stderr if the environment variable
    /// `ECO_LOWERING_TIMELINE` is set, even to an empty value. Otherwise does
    /// nothing.
    ///
    /// The seconds are measured from `processEpoch`, and `name` is written with
    /// surrounding whitespace trimmed. Each line is passed to the operating
    /// system in one call, so that lines from concurrent threads are normally
    /// not interleaved. The variable is read once per process, at the first
    /// call.
    static void timelineMark(llvm::StringRef name, bool begin);

    /// The monotonic clock all timings are taken on.
    using Clock = std::chrono::steady_clock;
    /// A span of time on `Clock`.
    using Duration = Clock::duration;

    /// Adds `duration` to the phase named `name` and counts one more recording
    /// of it.
    void record(llvm::StringRef name, Duration duration);

    /// Adds `total` to the time of the phase named `name`, and `count` to its
    /// count.
    ///
    /// Either may be zero, so a row can carry a bare count or a bare time. The
    /// row exists afterwards even if both are.
    void recordTotal(llvm::StringRef name, Duration total, uint64_t count);

    /// Returns the instant timeline seconds are measured from, which is when this
    /// component's static variables were initialised.
    static Clock::time_point processEpoch();

    /// A timed phase, running from construction until destruction.
    ///
    /// The destructor records the elapsed time as one recording of the phase.
    /// Both ends are also timeline marks (see `timelineMark`). A `Scope` keeps a
    /// reference to its `LoweringStats`, which must outlive it. It cannot be
    /// copied or moved.
    class Scope {
    public:
        /// Starts timing a phase named `name`, to be recorded in `stats`. `name` is
        /// copied.
        Scope(LoweringStats &stats, llvm::StringRef name)
            : stats_(stats), name_(name.str()), start_(Clock::now()) {
            timelineMark(name_, /*begin=*/true);
        }
        ~Scope() {
            stats_.record(name_, Clock::now() - start_);
            timelineMark(name_, /*begin=*/false);
        }

        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        LoweringStats &stats_; ///< Where the phase is recorded. Must outlive this object.
        std::string name_;
        Clock::time_point start_;
    };

    /// Writes the totals of every thread to `os`, under the title
    /// "eco-boot-native lowering stats", as two tables: phases, then MLIR
    /// passes. A table with no entries is left out.
    ///
    /// Each table is sorted by descending time and ends with a total. A row
    /// shows a name (cut short if long), its time, a percentage and its count.
    /// Percentages in both tables are of the sum of the phases, or, where that
    /// sum is zero, of the table's own sum. A summary row, one whose name starts
    /// with `eco-run: `, shows `-` for its percentage and is left out of these
    /// sums and totals.
    ///
    /// If the environment variable `ECO_LOWERING_STATS_CSV` is set and not
    /// empty, also replaces the file it names with the totals as CSV, or writes
    /// them to standard output if it is `-`. The CSV is a header
    /// `section,name,seconds,calls`, then one row per name, with the name in
    /// full. A name that holds a comma, a double quote or a newline is put in
    /// double quotes, and the quotes in it are doubled. `section` is `phase` or
    /// `pass`, and the seconds have six decimals. Phases come first, and each
    /// section is sorted by descending time. Summary rows are included. A file
    /// that cannot be opened is reported on `os` and skipped. An error while
    /// writing the CSV is fatal and ends the process.
    ///
    /// Must not be called while any thread may still be recording into this
    /// object.
    void print(llvm::raw_ostream &os) const;

    /// Does what `print(os)` does, with `title` as the title.
    void print(llvm::raw_ostream &os, llvm::StringRef title) const;

    /// Returns an instrumentation that, installed on a pass manager, records the
    /// wall-clock time of each pass run, failed runs included, under the pass's
    /// name in the table of MLIR passes.
    ///
    /// A pass run on a `ModuleOp` also writes a begin timeline mark, and an end
    /// mark unless the run fails. The instrumentation keeps a reference to this
    /// object, which must outlive it.
    ///
    /// A pass manager must have at most one instrumentation made by this
    /// function, whichever `LoweringStats` made it. With two, only one of them
    /// records a given run.
    std::unique_ptr<mlir::PassInstrumentation> makePassInstrumentation();

    /// The accumulated time and count for one name.
    struct Entry {
        Duration total{};
        uint64_t count = 0;
    };

    /// Adds `duration` to the MLIR pass named `name` and counts one more
    /// recording of it.
    void recordPass(llvm::StringRef name, Duration duration);

    /// Creates an object with no recordings.
    LoweringStats();

private:
    /// The part of both tables written by one thread. No other thread writes it,
    /// and it lasts as long as the `LoweringStats` that owns it, which may be
    /// longer than the thread.
    struct Shard {
        llvm::StringMap<Entry> phases;
        llvm::StringMap<Entry> passes;
    };
    /// Returns the calling thread's current shard of this object. The reference
    /// lasts as long as this object.
    ///
    /// A thread remembers only the shard it used last. When it comes to this
    /// object from another `LoweringStats`, or for the first time, it takes the
    /// lock and gets a new shard, so one thread may own several here.
    Shard &localShard();

    /// Guards the vector `shards_`, but not the contents of the shards. Mutable
    /// so that `print`, which is `const`, can take it.
    mutable std::mutex mu_;
    std::vector<std::unique_ptr<Shard>> shards_;
    /// An identifier no other `LoweringStats` in the process has. A thread's
    /// remembered shard belongs to this object only if it was remembered with
    /// this identifier. An address would not do, because a later object can
    /// reuse it.
    const uint64_t gen_;
};

} // namespace eco

#endif // ECO_LOWERING_STATS_H
