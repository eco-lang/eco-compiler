//===- TestRunnerCore.hpp - the IO of the eco-test worker (native) --------===//
//
// eco-test runs a project's tests in worker processes, and the supervisor, the process that started them, learns the
// results from what the workers write. This component does the reading and writing for a native worker. It holds
// no Elm value and allocates nothing on the Elm heap, so it can be used without an Elm program. TestRunnerExports.cpp
// makes its operations available to Elm code as Tasks.
//
// A worker reads commands from one file descriptor and writes four things:
//
//   protocol lines   text on a second descriptor: that the worker is ready, and that a command is done.
//   result file      the results, as binary frames.
//   log file         what the tests printed, as with `Debug.log`.
//   slot             a small shared file that says which test the worker is on, so that the supervisor can name the
//                    test if the worker dies or hangs.
//
// ResultFrames.hpp gives the commands, the lines and the frames, and defines runner, id and sub. Slot.hpp gives the
// slot and its phases. The JVM worker (TestRunner.java) and the JavaScript worker (TestRunner.js) do the same work in
// code of their own, which is kept in step with this by hand.
//
// Frames are collected in memory and written to the result file when their command ends. What becomes of the frames
// still in memory when a test ends the process depends on how it does so:
//
//   - Through `std::exit`, as `Debug.todo` and `eco_crash` do on POSIX systems: the handler that `installExitFlush`
//     registers writes them out, together with what the test in flight had printed.
//   - By a signal, or on Windows through `eco_terminate_process`, which runs no exit handlers there: they are lost, and
//     their tests must be run again to have a result.
//
// Printed text is captured only while a runner runs, between `begin` and `finish`. `Debug.todo` and `eco_crash` write
// their messages to stderr, past the capture.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_TEST_RUNNER_CORE_HPP
#define ECO_TEST_TEST_RUNNER_CORE_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>

namespace EcoTest::Worker {

/// A command from the supervisor.
///
/// What `a` and `b` mean depends on the kind. A number that the kind does not use is 0.
struct Command {
    /// What the worker is asked to do. Worker.elm tests for the numbers 0 to 2, so they must not be changed here alone.
    enum Kind : int { Run = 0, Resume = 1, Labels = 2, Stop = 3 };
    Kind kind = Stop;
    int64_t a = 0;  ///< The first id for `Run`, and the one id for `Resume` and `Labels`.
    int64_t b = 0;  ///< For `Run`, the id after the last. For `Resume`, the sub to start from.
};

/// The input and output of one worker: its two protocol descriptors, its result and log files, and its slot.
///
/// `start` creates the files and maps the slot. The destructor closes the files and unmaps the slot, and restores the
/// print destination if a capture is on. It does not write frames that are still in memory, and it does not close the
/// two descriptors, which the caller owns. A `WorkerIO` can be neither copied nor moved.
///
/// After `start`, a worker calls `announce` once and then `next` for each command. For a `Run` or `Resume` command it
/// calls `enter` for each id. Then it calls `skipFiltered` if the id has no runner, and otherwise `begin`, `finish`,
/// and `pass` or `record` for each runner that the command asks for. A `Resume` can ask for a sub after the last
/// runner, and then nothing follows `enter`. For a `Labels` command it calls `labels`. This order is not checked.
///
/// There are no locks, so calls must come one at a time. `begin` and the call that ends its capture must be made on the
/// same thread, the one that runs the test, because the print destination belongs to a thread.
///
/// Failed writes to the protocol descriptor, the result file and the log file are not reported.
class WorkerIO {
public:
    /// Creates a worker that reads commands from `inFd` and writes protocol lines to `outFd`. Both must stay open while
    /// it is used.
    WorkerIO(int inFd, int outFd);
    ~WorkerIO();
    WorkerIO(const WorkerIO&) = delete;
    WorkerIO& operator=(const WorkerIO&) = delete;

    /// Returns the worker on standard input and output, which the first call creates. It is never destroyed, so the
    /// reference stays valid until the process ends.
    static WorkerIO& process();

    /// Reads the config line, creates or empties the result and log files that it names, and maps its slot. Returns the
    /// line without its line ending, or an empty string if the input ended before it.
    ///
    /// Without a slot in the config, the worker runs without one. Throws `std::runtime_error` if the line is not a JSON
    /// object with the supported protocol version, if a file cannot be created, or if the slot cannot be mapped or has
    /// no valid header. Must be called at most once: a second call would leak the files and the mapping of the first.
    std::string start();
    /// Arranges for `flushAtExit` to be called on this worker when the process ends through `std::exit` or by returning
    /// from `main`.
    ///
    /// One worker at a time has this. A call for another worker takes its place, and destroying the worker ends it.
    void installExitFlush();
    /// Arranges for this process to be killed with SIGKILL when its parent process ends. Frames still in memory are
    /// then lost.
    ///
    /// On Linux the kernel does this, and it does so already when the thread that started this process ends. On macOS a
    /// thread looks once a second whether the parent has changed. On other systems this does nothing; on Windows the
    /// process that starts the worker can use a job object instead. If the parent has ended before the call, that is
    /// not noticed.
    static void dieWithParent();

    /// Tells the supervisor that the worker is ready and has the ids 0 to `count` - 1, by writing the `ready` line.
    ///
    /// `json` describes the tests, in the form that ResultFrames.hpp gives. It must not contain a newline, because a
    /// newline ends the line.
    void announce(int64_t count, const std::string& json);
    /// Ends the current command, if there is one, and then waits for the next and returns it.
    ///
    /// To end a command is to add a RangeDone frame if it was a `Run` or `Resume`, write the collected frames to the
    /// result file, and send the `done` line. The end of input and a failed read give a `Stop`, as the `stop` command
    /// does. After a `Stop` it is for the caller to end the process. Blank lines are skipped. Throws
    /// `std::runtime_error` for an unknown command, or if a number that the command needs cannot be read.
    Command next();
    /// Notes in the slot that the worker has started on `id` and is building its test, and raises the slot's count of
    /// ids started.
    void enter(int64_t id);
    /// Notes in the slot that the runner `sub` of `id` is running and how long the log file is, and then starts the
    /// capture of printed text and the clock.
    ///
    /// Must be followed by `finish` before the next `begin`.
    void begin(int64_t id, int64_t sub);
    /// Stops the clock and the capture, appends the captured text to the log file, and notes in the slot that the
    /// result is being reported. Returns the time since `begin` in milliseconds, and the captured text.
    ///
    /// Without a `begin` before it, the time has no meaning.
    std::pair<double, std::string> finish();
    /// Adds a passing result for the runner `sub` of `id`, with the duration that the last `finish` measured, and sets
    /// the slot to idle.
    ///
    /// At sub 0 the result goes into a PassRun frame, which can cover several consecutive ids. That frame has the sum
    /// of their durations, not each one, and does not say where the log text is. At any other sub the result gets a
    /// Pass frame of its own, with its duration and its log range.
    void pass(int64_t id, int64_t sub);
    /// Adds a Record frame for the runner `sub` of `id`, with the details in `json` and the duration and log range of
    /// the last `finish`, and sets the slot to idle.
    ///
    /// `json` is copied as it is. ResultFrames.hpp gives its form.
    void record(int64_t id, int64_t sub, const std::string& json);
    /// Counts one id of the current command as having no runner, and sets the slot to idle. The argument, the id, is
    /// not used.
    void skipFiltered(int64_t id);
    /// Adds a Labels frame for `id`, with the lists of labels in `json`, and sets the slot to idle.
    void labels(int64_t id, const std::string& json);

    /// Writes the collected frames to the result file and, if a capture is on, ends it and appends its text to the log
    /// file.
    ///
    /// The current command is not ended: there is no RangeDone frame and no `done` line. A second call in a row does
    /// nothing.
    void flushAtExit();

    /// Returns the number of bytes given to the result file so far, whether or not writing them succeeded. Frames still
    /// in memory are not counted.
    uint64_t resultsBytes() const { return resultsBytes_; }
    /// Returns the number of bytes given to the log file so far, whether or not writing them succeeded.
    uint64_t logBytes() const { return logBytes_; }

private:
    /// Writes the slot, if there is one, and remembers `id` and `sub` for `slotPhase`.
    ///
    /// `phase` is the number of an `EcoTest::Slot::Phase`. `startedDelta` is added to the count of ids started.
    /// `logStart` is the size of the log file, or `SlotView::kKeep` to leave the stored one as it is.
    void slotWrite(int64_t id, int32_t sub, uint32_t phase, uint64_t startedDelta, uint64_t logStart);
    /// Changes the slot's phase to `phase`, the number of an `EcoTest::Slot::Phase`. The idle phase also sets id and
    /// sub to -1; any other keeps them.
    void slotPhase(uint32_t phase);
    /// Turns the passes being merged, if there are any, into a PassRun frame in `pending_`. Each function that adds
    /// another frame calls this first, so that the frames are in the order of the results.
    void endPassRun();
    /// Ends the PassRun being merged and writes `pending_` to the result file. Before the file is open, the frames stay
    /// in `pending_`.
    void flush();
    /// Ends the current command, as `next` describes. Does nothing if there is none.
    void completeCommand();
    /// Counts one result of `durationNs` nanoseconds in the totals for the RangeDone frame.
    void countResult(uint64_t durationNs);
    /// Appends `text` to the log file and returns its size in bytes, or returns 0 if the file is not open. A failed
    /// write is not reported.
    uint64_t appendLog(const std::string& text);
    /// Writes `text` to the supervisor as one protocol line, adding the marker and the newline. `text` must not contain
    /// a newline.
    void protocolLine(const std::string& text);
    /// Reads the next input line into `line`, without its LF or CR LF, waiting for it if necessary. Returns false at
    /// the end of input, with `line` unchanged. A failed read counts as the end.
    ///
    /// Text after the last newline counts as a line, and keeps a CR at its end.
    bool readLine(std::string& line);

    int inFd_;
    int outFd_;
    int resultsFd_ = -1;            ///< Owned. -1 until `start` has created the file.
    int logFd_ = -1;                ///< Owned. -1 until `start` has created the file.
    void* slot_ = nullptr;          ///< The start of the mapped slot, which this object unmaps. Null without a slot.
    void* slotMapping_ = nullptr;   ///< On Windows, the owned handle of the slot's mapping. Null elsewhere.

    std::string inBuffer_;  ///< Input that has been read and not yet returned as a line.
    bool eof_ = false;

    std::string pending_;   ///< Encoded frames not yet written to the result file.
    uint64_t resultsBytes_ = 0;
    uint64_t logBytes_ = 0;

    // The PassRun being merged: ids `runFirst_` to `runFirst_ + runCount_ - 1`, or none if `runCount_` is 0.
    int64_t runFirst_ = -1;
    uint64_t runCount_ = 0;
    uint64_t runDurNs_ = 0;

    // The current command, and its totals for the RangeDone frame.
    int cmdKind_ = -1;      ///< A `Command::Kind`, or -1 when there is no current command.
    int64_t cmdA_ = 0;
    int64_t cmdB_ = 0;
    uint64_t filtered_ = 0;
    uint64_t results_ = 0;
    /// The results by duration, in the buckets of `EcoTest::Frames::histogramBucket`. The size must be
    /// `kHistogramBuckets`; nothing checks that it is.
    std::array<uint64_t, 40> histogram_{};

    // The id and sub last given to `slotWrite`, kept also when there is no slot.
    int64_t slotId_ = -1;
    int32_t slotSub_ = -1;

    // The runner in flight.
    bool capturing_ = false;
    std::unique_ptr<std::ostringstream> capture_;   ///< Receives the printed text. Null when `capturing_` is false.
    /// The print destination to restore after the capture. Not owned, and must outlive the capture. Null means stderr.
    void* previousStream_ = nullptr;
    std::chrono::steady_clock::time_point beginTime_{};
    // What the last `finish` measured, for the frame of its result.
    uint64_t lastDurNs_ = 0;
    uint64_t lastLogOffset_ = 0;
    uint64_t lastLogBytes_ = 0;
};

} // namespace EcoTest::Worker

#endif // ECO_TEST_TEST_RUNNER_CORE_HPP
