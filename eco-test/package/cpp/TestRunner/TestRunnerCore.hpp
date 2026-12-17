//===- TestRunnerCore.hpp - the IO of the eco-test worker (native) --------===//
//
// The native eco-test worker's side of the protocol, the result file, the log file and the slot
// (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md §4-§7; the formats are in
// eco-test/src/ResultFrames.hpp and eco-test/src/Slot.hpp). `WorkerIO` holds no Elm value and allocates nothing on
// the heap of the Elm runtime, so it can be tested on its own with pipes (test/kernel/TestRunnerKernelTest.cpp);
// TestRunnerExports.cpp wraps each operation in a Task binding for `Eco.Kernel.TestRunner`.
//
// One `WorkerIO` per process (`WorkerIO::process()`) serves the kernels. Its state is the process's: the file
// descriptors, the pending result bytes, the pass run being coalesced, the current command and its range
// statistics, the log capture and the clock of the test in flight. Elm reaches it only through Tasks.
//
// Log capture: `begin` points the eco thread's print destination (`eco_set_output_stream`, which Debug.log and the
// eco.dbg op write through) at a string stream, and `finish` restores the previous destination and appends what
// was captured to the log file. `Debug.todo` and runtime crashes write to stderr directly.
//
// Exit: `installExitFlush` registers an atexit handler that writes the pending frames and the partial capture of a
// test in flight. `Debug.todo` and `eco_crash` end the process with std::exit on POSIX, so a crashing test keeps
// its logs and every result before it; a signal (SIGSEGV, SIGABRT, SIGKILL) skips the handler and loses the
// pending frames, which the supervisor re-runs (plan 11 §4). On Windows eco_terminate_process uses
// TerminateProcess, which skips atexit too.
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

/// A command from the supervisor, as `next` gives it to Elm: (kind, a, b).
struct Command {
    enum Kind : int { Run = 0, Resume = 1, Labels = 2, Stop = 3 };
    Kind kind = Stop;
    int64_t a = 0;
    int64_t b = 0;
};

class WorkerIO {
public:
    /// A worker reading commands from `inFd` and writing protocol lines to `outFd`.
    WorkerIO(int inFd, int outFd);
    ~WorkerIO();
    WorkerIO(const WorkerIO&) = delete;
    WorkerIO& operator=(const WorkerIO&) = delete;

    /// The process's worker, on fds 0 and 1.
    static WorkerIO& process();

    /// Reads the config line, checks its version, creates the result and log files and maps the slot it names.
    /// Returns the line. Throws std::runtime_error (with the reason) on a bad line or file; at end of input
    /// returns an empty string.
    std::string start();
    /// Registers the atexit flush (once per process) for this worker.
    void installExitFlush();
    /// Makes the worker die with its parent: PR_SET_PDEATHSIG on Linux (and a check that the parent is still the
    /// one that started it), a watchdog thread on macOS. Nothing elsewhere (Windows: the supervisor's job object).
    static void dieWithParent();

    /// Writes `ready <count> <json>`.
    void announce(int64_t count, const std::string& json);
    /// Ends the current command (RangeDone for run/resume, the flush, `done`), then reads the next command. At
    /// `stop` or end of input it flushes and returns a Stop command; the caller ends the process.
    Command next();
    /// Slot: building `id`, testsStarted + 1.
    void enter(int64_t id);
    /// Slot: running (`id`, `sub`), logStart; starts the capture and the clock.
    void begin(int64_t id, int64_t sub);
    /// Stops the capture and the clock, appends the captured text to the log file; slot: reporting. Returns the
    /// duration in milliseconds and the captured text.
    std::pair<double, std::string> finish();
    /// A passing result (id, sub): coalesced into a PassRun at sub 0, a Pass frame otherwise. Slot: idle.
    void pass(int64_t id, int64_t sub);
    /// A Record frame with `json`, the last finish's duration and log range. Slot: idle.
    void record(int64_t id, int64_t sub, const std::string& json);
    /// Counts `id` as filtered out. Slot: idle.
    void skipFiltered(int64_t id);
    /// A Labels frame. Slot: idle.
    void labels(int64_t id, const std::string& json);

    /// Writes the pending frames and, when a test is in flight, its partial capture. Safe to call repeatedly.
    void flushAtExit();

    /// Bytes written to the result and log files so far.
    uint64_t resultsBytes() const { return resultsBytes_; }
    uint64_t logBytes() const { return logBytes_; }

private:
    void slotWrite(int64_t id, int32_t sub, uint32_t phase, uint64_t startedDelta, uint64_t logStart);
    void slotPhase(uint32_t phase);
    void endPassRun();
    void flush();
    void completeCommand();
    void countResult(uint64_t durationNs);
    uint64_t appendLog(const std::string& text);
    void protocolLine(const std::string& text);
    bool readLine(std::string& line);

    int inFd_;
    int outFd_;
    int resultsFd_ = -1;
    int logFd_ = -1;
    void* slot_ = nullptr;
    void* slotMapping_ = nullptr;   // Windows: the mapping handle

    std::string inBuffer_;
    bool eof_ = false;

    std::string pending_;
    uint64_t resultsBytes_ = 0;
    uint64_t logBytes_ = 0;

    int64_t runFirst_ = -1;
    uint64_t runCount_ = 0;
    uint64_t runDurNs_ = 0;

    int cmdKind_ = -1;
    int64_t cmdA_ = 0;
    int64_t cmdB_ = 0;
    uint64_t filtered_ = 0;
    uint64_t results_ = 0;
    std::array<uint64_t, 40> histogram_{};

    int64_t slotId_ = -1;
    int32_t slotSub_ = -1;

    bool capturing_ = false;
    std::unique_ptr<std::ostringstream> capture_;
    void* previousStream_ = nullptr;
    std::chrono::steady_clock::time_point beginTime_{};
    uint64_t lastDurNs_ = 0;
    uint64_t lastLogOffset_ = 0;
    uint64_t lastLogBytes_ = 0;
};

} // namespace EcoTest::Worker

#endif // ECO_TEST_TEST_RUNNER_CORE_HPP
