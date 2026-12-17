//===- Supervisor.cpp - The eco-test supervisor --------------------------------===//
//
// plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md, Design 1-7:
//
//   1. Processes and the event loop. `workers` worker processes start at once, with their stdin, stdout and stderr
//      as pipes. One thread runs a loop that waits up to 50 ms for pipe data (WorkerIo.hpp), reads protocol lines
//      from stdout, drains stderr into a 64 KiB ring and the worker's `.stderr` file, polls the children, and times
//      the tests in flight through their slots.
//   2. Start-up and the queue. The first `ready` gives the count, kind and suite table (every other worker must
//      announce the same). The queue is a list of half-open id intervals walked by a cursor; ranges are dealt in
//      ascending order with guided self-scheduling, `max(1, min(4096, remaining / (4 × workers)))`.
//   3. Reading results. On `done`, the frames up to its byte count are read from the worker's result file and
//      counted, the bitmap updated, records written to records.jsonl and their text handed to the reporter.
//   4. Crashes, timeouts and restarts. A worker that dies holding a command is read to its last complete frame; its
//      slot names the test that killed it (blamed: a crash record, reported as a failure), or none (unblamed: three
//      in a row end the run). The ids it did not finish go to a replacement worker's private queue, never back to
//      the shared queue, so every worker still sees ascending ids. A test whose (testsStarted, phase) has not
//      changed for `--timeout` seconds of the supervisor's own clock is killed and recorded as timed out.
//   5. The results directory (Results.hpp).
//   6. The reporters (Report.hpp).
//   7. Exit codes: 2 for no result, a kind other than Plain, or any failure, todo, crash or timeout; 1 for tool
//      errors, a runner that cannot start, and SIGINT/SIGTERM; else 0.
//
//===----------------------------------------------------------------------===//

#include "Supervisor.hpp"

#include "JsonWrite.hpp"
#include "MappedFile.hpp"
#include "Report.hpp"
#include "ResultFrames.hpp"
#include "Results.hpp"
#include "Slot.hpp"
#include "WorkerIo.hpp"

#include "json/JsonTape.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace Elm::EcoTest {

namespace fs = std::filesystem;
namespace Frames = ::EcoTest::Frames;
namespace SlotNs = ::EcoTest::Slot;
using Clock = std::chrono::steady_clock;

namespace {

// ========== Constants ==========

constexpr int kTickMs = 50;                         // The loop's poll timeout (and timeout precision).
constexpr uint64_t kMaxRange = 4096;                // The largest range dealt at once.
constexpr std::size_t kStderrRing = 64 * 1024;      // The stderr kept in memory per worker.
constexpr uint64_t kStderrFileCap = 16ull << 20;    // The stderr kept on disk per worker generation.
constexpr int kTailLines = 20;                      // The stderr lines a crash record quotes.
constexpr int kMaxUnblamed = 3;                     // Unblamed crashes in a row that end the run.
constexpr int kMaxStartupFailures = 3;              // Start-up failures in a row that end the run.
constexpr std::size_t kMaxCrashLogBytes = 16u << 20;  // The most of a crashed test's log read back.
constexpr int kEofGraceMs = 5000;                   // How long a worker may live after closing its stdout.

// ========== Signals ==========

volatile std::sig_atomic_t gInterrupted = 0;  // Set by SIGINT or SIGTERM during a run.
bool gLastInterrupted = false;                // The last run ended by an interrupt.

extern "C" void onInterruptSignal(int) { gInterrupted = 1; }

/**
 * Installs the run's signal handlers and restores the previous ones when destroyed.
 */
class SignalGuard {
public:
    explicit SignalGuard(bool install) : installed_(install) {
        gInterrupted = 0;
        if (!installed_) {
            return;
        }
#if defined(_WIN32)
        oldInt_ = std::signal(SIGINT, onInterruptSignal);
        oldTerm_ = std::signal(SIGTERM, onInterruptSignal);
#else
        struct sigaction sa {};
        sa.sa_handler = onInterruptSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;  // No SA_RESTART: poll() returns at once with EINTR.
        sigaction(SIGINT, &sa, &oldInt_);
        sigaction(SIGTERM, &sa, &oldTerm_);
        struct sigaction ign {};
        ign.sa_handler = SIG_IGN;
        sigemptyset(&ign.sa_mask);
        sigaction(SIGPIPE, &ign, &oldPipe_);
#endif
    }

    ~SignalGuard() {
        if (!installed_) {
            return;
        }
#if defined(_WIN32)
        std::signal(SIGINT, oldInt_);
        std::signal(SIGTERM, oldTerm_);
#else
        sigaction(SIGINT, &oldInt_, nullptr);
        sigaction(SIGTERM, &oldTerm_, nullptr);
        sigaction(SIGPIPE, &oldPipe_, nullptr);
#endif
    }

    SignalGuard(const SignalGuard&) = delete;
    SignalGuard& operator=(const SignalGuard&) = delete;

private:
    bool installed_;
#if defined(_WIN32)
    void (*oldInt_)(int) = SIG_DFL;
    void (*oldTerm_)(int) = SIG_DFL;
#else
    struct sigaction oldInt_ {};
    struct sigaction oldTerm_ {};
    struct sigaction oldPipe_ {};
#endif
};

// ========== Commands and the queue ==========

/**
 * A command to a worker (ResultFrames.hpp, "The protocol").
 */
struct Command {
    enum class Kind { Run, Resume, Labels } kind = Kind::Run;
    int64_t a = 0;  // Run: the first id; Resume, Labels: the id.
    int64_t b = 0;  // Run: the end id; Resume: the first sub.

    // The command line, without the newline.
    std::string text() const {
        switch (kind) {
            case Kind::Run:
                return "run " + std::to_string(a) + " " + std::to_string(b);
            case Kind::Resume:
                return "resume " + std::to_string(a) + " " + std::to_string(b);
            case Kind::Labels:
                return "labels " + std::to_string(a);
        }
        return "";
    }

    // The `done` end the worker answers with.
    int64_t doneEnd() const {
        switch (kind) {
            case Kind::Run:
                return b;
            case Kind::Resume:
                return a + 1;
            case Kind::Labels:
                return a;
        }
        return 0;
    }
};

/**
 * The shared queue: half-open id intervals in ascending order and a cursor. Its size is the number of intervals,
 * never the number of ids.
 */
class IdQueue {
public:
    // Sets the intervals (sorted, disjoint, non-empty).
    void reset(std::vector<std::pair<uint64_t, uint64_t>> intervals) {
        intervals_ = std::move(intervals);
        at_ = 0;
        pos_ = intervals_.empty() ? 0 : intervals_[0].first;
        remaining_ = 0;
        for (const auto& [a, b] : intervals_) {
            remaining_ += b - a;
        }
    }

    // The next range of at most `maxLen` ids (within one interval), or nothing when the queue is empty.
    std::optional<std::pair<uint64_t, uint64_t>> take(uint64_t maxLen) {
        while (at_ < intervals_.size() && pos_ >= intervals_[at_].second) {
            ++at_;
            if (at_ < intervals_.size()) {
                pos_ = intervals_[at_].first;
            }
        }
        if (at_ >= intervals_.size()) {
            return std::nullopt;
        }
        const uint64_t a = pos_;
        const uint64_t b = std::min(intervals_[at_].second, a + std::max<uint64_t>(1, maxLen));
        pos_ = b;
        remaining_ -= b - a;
        return std::make_pair(a, b);
    }

    // The ids not yet dealt.
    uint64_t remaining() const { return remaining_; }

private:
    std::vector<std::pair<uint64_t, uint64_t>> intervals_;  // The queued ids.
    std::size_t at_ = 0;                                    // The interval of the cursor.
    uint64_t pos_ = 0;                                      // The next id.
    uint64_t remaining_ = 0;                                // Ids not yet dealt.
};

// The intersection of two sorted lists of disjoint half-open intervals.
std::vector<std::pair<uint64_t, uint64_t>> intersect(const std::vector<std::pair<uint64_t, uint64_t>>& x,
                                                     const std::vector<std::pair<uint64_t, uint64_t>>& y) {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < x.size() && j < y.size()) {
        const uint64_t a = std::max(x[i].first, y[j].first);
        const uint64_t b = std::min(x[i].second, y[j].second);
        if (a < b) {
            out.emplace_back(a, b);
        }
        if (x[i].second < y[j].second) {
            ++i;
        } else {
            ++j;
        }
    }
    return out;
}

// ========== The announced table ==========

/**
 * One indexed suite of the `ready` table.
 */
struct SuiteEntry {
    std::string name;
    uint64_t first = 0;
    uint64_t size = 0;
    bool queued = true;
};

/**
 * What a worker announced in `ready`.
 */
struct Announcement {
    uint64_t count = 0;
    std::string raw;               // The table JSON as sent, compared across workers.
    std::string kind;              // "Plain", "Only", "Skipping" or "Invalid".
    std::string error;             // For "Invalid".
    uint64_t plain = 0;            // Plain ids are [0, plain).
    std::vector<SuiteEntry> suites;
};

// Parses `ready <count> <json>`'s arguments. Returns false with `error` set when malformed.
bool parseReady(std::string_view rest, Announcement& out, std::string& error) {
    const std::size_t sp = rest.find(' ');
    if (sp == std::string_view::npos) {
        error = "a ready line without a table";
        return false;
    }
    const std::string countText(rest.substr(0, sp));
    char* end = nullptr;
    out.count = std::strtoull(countText.c_str(), &end, 10);
    if (countText.empty() || *end != '\0') {
        error = "a ready line with a bad count";
        return false;
    }
    out.raw = std::string(rest.substr(sp + 1));
    JsonTape::Document doc;
    if (!doc.parse(out.raw.data(), out.raw.size(), error) || doc.root().type != JsonTape::Type::Object) {
        error = "a ready table that does not parse: " + error;
        return false;
    }
    const JsonTape::Node& root = doc.root();
    auto text = [&](const JsonTape::Node& obj, const char* name) {
        const uint32_t i = doc.member(obj, name);
        return i == JsonTape::kNone ? std::string() : doc.at(i).text;
    };
    auto integer = [&](const JsonTape::Node& obj, const char* name) -> uint64_t {
        const uint32_t i = doc.member(obj, name);
        if (i == JsonTape::kNone) {
            return 0;
        }
        const JsonTape::Node& n = doc.at(i);
        return n.type == JsonTape::Type::Int ? static_cast<uint64_t>(n.integer)
                                              : static_cast<uint64_t>(n.number);
    };
    out.kind = text(root, "kind");
    out.error = text(root, "error");
    out.plain = integer(root, "plain");
    out.suites.clear();
    const uint32_t suites = doc.member(root, "suites");
    if (suites != JsonTape::kNone) {
        for (uint32_t c = doc.at(suites).first; c != JsonTape::kNone; c = doc.at(c).next) {
            const JsonTape::Node& s = doc.at(c);
            SuiteEntry e;
            e.name = text(s, "name");
            e.first = integer(s, "first");
            e.size = integer(s, "size");
            const uint32_t q = doc.member(s, "queued");
            e.queued = q == JsonTape::kNone || doc.at(q).boolean;
            out.suites.push_back(std::move(e));
        }
    }
    if (out.kind != "Plain" && out.kind != "Only" && out.kind != "Skipping" && out.kind != "Invalid") {
        error = "a ready table with an unknown kind '" + out.kind + "'";
        return false;
    }
    return true;
}

// ========== Crash classification ==========

/**
 * How a worker's end is described in a crash record.
 */
struct Classification {
    std::string kind;  // CrashFields::kind.
    std::string text;  // The first line of the record's description.
};

// The name of a POSIX signal, as test/SpawnedChildren.hpp prints it.
std::string signalName(int sig) {
#if defined(_WIN32)
    char buf[64];
    std::snprintf(buf, sizeof buf, "exception 0x%08X", static_cast<unsigned>(sig));
    return buf;
#else
    switch (sig) {
        case SIGSEGV:
            return "SIGSEGV";
        case SIGABRT:
            return "SIGABRT";
        case SIGFPE:
            return "SIGFPE";
        case SIGBUS:
            return "SIGBUS";
        case SIGILL:
            return "SIGILL";
        case SIGKILL:
            return "SIGKILL";
        case SIGTERM:
            return "SIGTERM";
        case SIGINT:
            return "SIGINT";
        default:
            return "signal " + std::to_string(sig);
    }
#endif
}

// Classifies a worker's end from its exit and stderr (Design §4 step 4).
Classification classify(const Elm::platform::ChildExit& e, std::string_view stderrTail, bool timedOut,
                        double timeoutSeconds, bool killedBySupervisor) {
    if (timedOut) {
        return {"timeout", "timed out after " + jsNumberToString(timeoutSeconds) + " s"};
    }
    auto has = [&](std::string_view s) { return stderrTail.find(s) != std::string_view::npos; };
    if (e.exited) {
        if (e.code == 1 && has("Debug.todo")) {
            return {"debugTodo", "crashed: Debug.todo"};
        }
        if (has("Elm runtime error:")) {
            return {"runtimeError", "crashed: runtime error"};
        }
        if (e.code == 2 && (has("stack overflow") || has("StackOverflowError"))) {
            return {"stackOverflow", "crashed: stack overflow"};
        }
        return {"exit", "exited with code " + std::to_string(e.code)};
    }
    if (e.signaled) {
#if defined(_WIN32)
        return {"signal", "crashed (" + signalName(e.signal) + ")"};
#else
        switch (e.signal) {
            case SIGSEGV:
                return {"segfault", "crashed (SIGSEGV; a stack overflow is the usual cause)"};
            case SIGABRT:
                if (has("out of memory")) {
                    return {"outOfMemory", "crashed: out of memory (SIGABRT)"};
                }
                return {"fatal", "crashed: fatal error (SIGABRT)"};
            case SIGKILL:
                if (!killedBySupervisor) {
                    return {"killed", "killed (SIGKILL; the system's out-of-memory killer is the usual cause)"};
                }
                return {"killed", "killed by eco-test (SIGKILL)"};
            default:
                return {"signal", "crashed (" + signalName(e.signal) + ")"};
        }
#endif
    }
    return {"exit", "ended in an unknown way"};
}

// Describes how a process ended, for messages.
std::string describeExit(const Elm::platform::ChildExit& e) {
    if (e.exited) {
        return "exit code " + std::to_string(e.code);
    }
    if (e.signaled) {
        return "killed by " + signalName(e.signal);
    }
    return "an unknown end";
}

// The last `lines` lines of `text` (trailing line breaks dropped).
// A worker's stderr without the report a runtime built with statistics prints as it exits: everything from the
// first line that starts with "[gc-stats] " (the native runtime's GC statistics and the summaries after them),
// which would otherwise fill the tail shown for a crash. The full stderr stays in worker-<w>.<gen>.stderr.
std::string_view withoutRuntimeReport(std::string_view text) {
    constexpr std::string_view kMarker = "[gc-stats] ";
    std::size_t at = text.compare(0, kMarker.size(), kMarker) == 0 ? 0 : text.find("\n[gc-stats] ");
    return at == std::string_view::npos ? text : text.substr(0, at);
}

std::string lastLines(std::string_view text, int lines) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    std::size_t at = text.size();
    for (int n = 0; n < lines; ++n) {
        const std::size_t nl = at == 0 ? std::string_view::npos : text.rfind('\n', at - 1);
        if (nl == std::string_view::npos) {
            return std::string(text);
        }
        at = nl;
    }
    return std::string(text.substr(at + 1));
}

// The protocol name of a report.
const char* reportName(RunConfig::Report report) {
    switch (report) {
        case RunConfig::Report::ConsoleColor:
            return "consoleColor";
        case RunConfig::Report::ConsoleNoColor:
            return "consoleNoColor";
        case RunConfig::Report::ConsoleDebug:
            return "consoleDebug";
        case RunConfig::Report::Json:
            return "json";
        case RunConfig::Report::Junit:
            return "junit";
        case RunConfig::Report::Exercism:
            return "exercism";
    }
    return "consoleNoColor";
}

// The supervisor's peak RSS in KiB (0 where unknown).
uint64_t peakRssKb() {
#if defined(_WIN32)
    return 0;
#else
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) != 0) {
        return 0;
    }
#if defined(__APPLE__)
    return static_cast<uint64_t>(ru.ru_maxrss) / 1024;  // Bytes on macOS.
#else
    return static_cast<uint64_t>(ru.ru_maxrss);
#endif
#endif
}

// ========== Workers ==========

/**
 * A test that crashed or timed out, waiting for its labels (or ready to report).
 */
struct PendingCrash {
    int64_t id = 0;
    int32_t sub = -1;
    SlotNs::Phase phase = SlotNs::Phase::Building;
    bool timedOut = false;
    std::string description;
    CrashFields fields;
    std::vector<std::string> logs;
    std::optional<LogRef> log;
    double durationMs = 0;
    std::vector<std::string> fallbackLabels;  // Used when no labels can be asked for.
};

enum class WorkerState {
    Starting,  // Config sent, waiting for `ready`.
    Idle,      // Ready, holding no command.
    Busy,      // Holding `current`.
    Stopping,  // `stop` sent.
    Dead,      // Reaped and its pipes closed.
};

/**
 * One worker process (one generation of worker slot `index`).
 */
struct Worker {
    int index = 0;                       // Its slot.
    int generation = 0;                  // Replacements of the slot get the next one.
    Elm::platform::SpawnedChild child;   // The process.
    int outKey = -1;                     // WorkerIo key of its stdout.
    int errKey = -1;                     // WorkerIo key of its stderr.
    bool outOpen = false;                // Its stdout is watched.
    bool errOpen = false;                // Its stderr is watched.
    fs::path resultsPath;
    fs::path logPath;
    fs::path stderrPath;
    std::string logName;                 // The log file's name in the results directory.
    std::FILE* stderrFile = nullptr;     // Its `.stderr` file.
    uint64_t stderrBytes = 0;            // Bytes written to it.
    uint64_t stderrDropped = 0;          // Bytes over the cap.
    std::string ring;                    // The last kStderrRing bytes of stderr (and stdout noise).
    std::string lineBuffer;              // A partial stdout line.
    bool reaped = false;                 // Its exit status is known.
    Elm::platform::ChildExit exit;       // How it ended.
    Clock::time_point outEofAt{};        // When its stdout ended while it still ran.
    WorkerState state = WorkerState::Starting;
    std::optional<Command> current;      // The command it holds.
    std::deque<Command> privateQueue;    // Requeued work, before the shared queue.
    std::optional<PendingCrash> pendingCrash;  // A crash record waiting for this worker's `labels` answer.
    std::string labelsPayload;           // The last Labels frame's JSON.
    FrameReader frames;                  // Its result file.
    // Progress of the current command, for the requeue after a crash.
    int64_t cmdExpected = 0;             // The id after the last result frame.
    std::optional<std::pair<int64_t, int32_t>> cmdLast;  // The last result (id, sub) of the command.
    std::vector<std::pair<int64_t, int64_t>> cmdGaps;   // Ids of the command skipped by the frames.
    std::optional<std::pair<int64_t, int32_t>> lastCounted;  // The last result counted from this generation.
    // Timing through the slot.
    uint64_t seenStarted = 0;
    SlotNs::Phase seenPhase = SlotNs::Phase::Idle;
    Clock::time_point seenSince{};
    bool timedOutKill = false;           // Killed at the timeout.
    bool supervisorKill = false;         // Killed by the supervisor (timeout, interrupt, protocol error).
    bool retired = false;                // Sent `retire` (JVM, after a caught stack overflow).
};

/**
 * One supervisor run.
 */
class Supervisor {
public:
    Supervisor(const RunConfig& config, const SupervisorOptions& options)
        : config_(config), options_(options), out_(options.outFd), err_(options.errFd) {}

    int run();

private:
    // ========== Messages ==========

    // Prints `text` to the diagnostics descriptor at once.
    void say(const std::string& text) {
        out_.flush();
        err_.write(text);
        err_.flush();
    }

    // Ends the run as a tool error: kills every worker, prints `message`, returns 1.
    int toolError(const std::string& message) {
        say("eco-test: " + message + "\n");
        killAll();
        finishFiles(1, false);
        return 1;
    }

    // ========== Setup ==========

    bool prepareResultsDir(std::string& error);
    bool startWorker(int index, int generation, std::deque<Command> privateQueue,
                     std::optional<PendingCrash> pendingCrash, std::string& error);
    std::string configLine(const Worker& w) const;

    // ========== The loop ==========

    bool isErrKey(int key) const;
    void handleEvent(const WorkerIo::Event& e);
    void appendStderr(Worker& w, std::string_view data);
    bool handleLine(Worker& w, std::string_view line);
    bool onReady(Worker& w, std::string_view rest);
    bool onDone(Worker& w, std::string_view rest);
    bool onRetire(Worker& w, std::string_view rest);
    bool dispatch(Worker& w);
    bool sendCommand(Worker& w, const Command& c);
    void sendStop(Worker& w);
    bool readFrames(Worker& w, uint64_t limit, bool exact, std::string& error);
    void onFrame(Worker& w, const Frames::Frame& f);
    void noteProgress(Worker& w, int64_t id, uint64_t n, int32_t sub);
    bool pollWorkers();
    bool finishWorkerEnd(Worker& w);
    bool handleCrash(Worker& w);
    void checkTimeouts();
    void emitCrash(PendingCrash& pc, const std::vector<std::string>& labels);
    std::vector<std::string> labelsFromPayload(const std::string& payload, int32_t sub) const;
    std::vector<std::string> fallbackLabels(int64_t id) const;
    bool isIndexed(int64_t id) const { return id >= 0 && static_cast<uint64_t>(id) >= ann_.plain; }
    void closeWorkerFiles(Worker& w);
    void killAll();
    bool allDead() const;
    bool anyBusyWithWork() const;

    // ========== The end ==========

    int finishRun();
    void finishFiles(int exitCode, bool deleteDir);
    RunTotals totals() const;

    const RunConfig& config_;
    const SupervisorOptions& options_;
    OutputSink out_;                                 // The report.
    OutputSink err_;                                 // Diagnostics.
    std::unique_ptr<WorkerIo> io_;
    std::vector<std::unique_ptr<Worker>> workers_;   // The current generation of each slot.
    std::vector<MappedFile> slots_;                  // slot-<w>.
    std::vector<int> keyOwner_;                      // WorkerIo key -> slot index.
    int nextKey_ = 0;
    // The run.
    bool announced_ = false;                         // The first `ready` was handled.
    bool noTests_ = false;                           // Invalid or empty: every worker is stopped.
    Announcement ann_;
    IdQueue queue_;
    std::vector<std::pair<uint64_t, uint64_t>> queuedIntervals_;
    uint64_t idsQueued_ = 0;
    ResultStore store_;
    bool storeOpen_ = false;
    Counters counters_;
    RunKind kind_ = RunKind::Plain;
    std::optional<std::string> invalid_;
    bool recordPasses_ = false;                       // Passing records go to records.jsonl too.
    bool workerRecordAll_ = false;                    // The workers' recordAll.
    std::unique_ptr<Reporter> reporter_;
    RunInfo info_;
    int unblamedInARow_ = 0;
    int startupFailuresInARow_ = 0;
    bool firstStartupFailureSaved_ = false;
    std::string firstStartupFailure_;
    uint64_t ignoredFrames_ = 0;                      // Result frames counted twice by a worker (should be 0).
    uint64_t replacements_ = 0;
    // The largest peak RSS of any single reaped worker (its own `wait4` rusage, not RUSAGE_CHILDREN, which would
    // also count the `eco make` runs of the build), and whether any worker's was known.
    uint64_t workersPeakRssKb_ = 0;
    bool workersPeakKnown_ = false;
    void noteWorkerUsage(const Elm::platform::ChildUsage& usage) {
        if (usage.known) {
            workersPeakKnown_ = true;
            workersPeakRssKb_ = std::max(workersPeakRssKb_, usage.peakRssKb);
        }
    }
    Clock::time_point started_ = Clock::now();
    bool pendingError_ = false;                       // A tool error is to end the loop.
    std::string pendingErrorText_;
};

// ========== Setup ==========

bool Supervisor::prepareResultsDir(std::string& error) {
    std::error_code ec;
    const fs::path& dir = config_.resultsDir;
    if (fs::exists(dir, ec)) {
        // A directory of an earlier run (--results-dir reused, --watch) is replaced; any other non-empty directory is
        // refused, so that a mistyped --results-dir never deletes the user's files.
        const bool empty = fs::is_directory(dir, ec) && fs::directory_iterator(dir, ec) == fs::directory_iterator();
        if (!empty) {
            if (!fs::exists(dir / "slot-0", ec) && !fs::exists(dir / "summary.json", ec)) {
                error = "the results directory " + dir.string() +
                        " exists and is not an eco-test results directory; give an empty or new one";
                return false;
            }
            fs::remove_all(dir, ec);
        }
    }
    fs::create_directories(dir, ec);
    if (ec) {
        error = "cannot create the results directory " + dir.string() + ": " + ec.message();
        return false;
    }
    return true;
}

std::string Supervisor::configLine(const Worker& w) const {
    std::string line;
    JsonWriter j(line);
    j.beginObject();
    j.key("version").integer(Frames::kProtocolVersion);
    j.key("worker").integer(w.index);
    j.key("seed").unsignedInteger(config_.seed);
    j.key("fuzz").unsignedInteger(config_.fuzz);
    j.key("filter");
    if (config_.filter) {
        j.string(*config_.filter);
    } else {
        j.null();
    }
    j.key("report").string(reportName(config_.report));
    j.key("verbosity").integer(config_.verbosity);
    j.key("recordAll").boolean(workerRecordAll_);
    j.key("results").string(w.resultsPath.string());
    j.key("log").string(w.logPath.string());
    j.key("slot").string((config_.resultsDir / ("slot-" + std::to_string(w.index))).string());
    j.end();
    return line;
}

bool Supervisor::startWorker(int index, int generation, std::deque<Command> privateQueue,
                             std::optional<PendingCrash> pendingCrash, std::string& error) {
    auto w = std::make_unique<Worker>();
    w->index = index;
    w->generation = generation;
    const std::string stem = "worker-" + std::to_string(index) + "." + std::to_string(generation);
    w->resultsPath = config_.resultsDir / (stem + ".results");
    w->logPath = config_.resultsDir / (stem + ".log");
    w->stderrPath = config_.resultsDir / (stem + ".stderr");
    w->logName = stem + ".log";
    w->privateQueue = std::move(privateQueue);
    w->pendingCrash = std::move(pendingCrash);
    w->stderrFile = std::fopen(w->stderrPath.string().c_str(), "wb");

    // A fresh slot: zero, then the header (the dead generation's slot has been read).
    MappedFile& slot = slots_[static_cast<std::size_t>(index)];
    std::memset(slot.data(), 0, SlotNs::kUsedBytes);
    SlotNs::SlotView(slot.data()).initHeader();

    const Elm::platform::SpawnSpec spec = options_.workerSpec ? *options_.workerSpec : workerCommand(config_);
    w->child = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::Pipes, /*newSession=*/false);
    if (w->child.err != 0) {
        error = "cannot start the test runner " + spec.program + ": " + std::strerror(w->child.err);
        if (w->stderrFile) {
            std::fclose(w->stderrFile);
        }
        return false;
    }
    w->outKey = nextKey_++;
    w->errKey = nextKey_++;
    keyOwner_.push_back(index);
    keyOwner_.push_back(index);
    io_->watch(w->child.stdoutFd, w->outKey);
    io_->watch(w->child.stderrFd, w->errKey);
    w->outOpen = true;
    w->errOpen = true;
    w->state = WorkerState::Starting;
    w->seenSince = Clock::now();
    const std::string line = configLine(*w) + "\n";
    writeAll(w->child.stdinFd, line);  // A worker that died at once is found by the poll.
    workers_[static_cast<std::size_t>(index)] = std::move(w);
    return true;
}

// ========== Events and lines ==========

void Supervisor::appendStderr(Worker& w, std::string_view data) {
    if (data.empty()) {
        return;
    }
    w.ring.append(data);
    if (w.ring.size() > kStderrRing) {
        w.ring.erase(0, w.ring.size() - kStderrRing);
    }
    if (!w.stderrFile) {
        return;
    }
    const uint64_t room = w.stderrBytes < kStderrFileCap ? kStderrFileCap - w.stderrBytes : 0;
    const std::size_t n = static_cast<std::size_t>(std::min<uint64_t>(room, data.size()));
    if (n > 0) {
        std::fwrite(data.data(), 1, n, w.stderrFile);
        w.stderrBytes += n;
    }
    w.stderrDropped += data.size() - n;
}

bool Supervisor::isErrKey(int key) const {
    if (key < 0 || static_cast<std::size_t>(key) >= keyOwner_.size()) {
        return false;
    }
    const Worker* w = workers_[static_cast<std::size_t>(keyOwner_[static_cast<std::size_t>(key)])].get();
    return w && key == w->errKey;
}

void Supervisor::handleEvent(const WorkerIo::Event& e) {
    if (e.key < 0 || static_cast<std::size_t>(e.key) >= keyOwner_.size()) {
        return;
    }
    Worker* wp = workers_[static_cast<std::size_t>(keyOwner_[static_cast<std::size_t>(e.key)])].get();
    if (!wp || (e.key != wp->outKey && e.key != wp->errKey)) {
        return;  // An earlier generation's pipe.
    }
    Worker& w = *wp;
    if (e.key == w.errKey) {
        appendStderr(w, e.data);
        if (e.eof) {
            w.errOpen = false;
            closeFd(w.child.stderrFd);
        }
        return;
    }
    w.lineBuffer.append(e.data);
    std::size_t start = 0;
    for (;;) {
        const std::size_t nl = w.lineBuffer.find('\n', start);
        if (nl == std::string::npos) {
            break;
        }
        const std::string_view line(w.lineBuffer.data() + start, nl - start);
        if (!handleLine(w, line)) {
            return;  // A tool error; the loop ends.
        }
        start = nl + 1;
    }
    w.lineBuffer.erase(0, start);
    if (e.eof) {
        if (!w.lineBuffer.empty()) {
            appendStderr(w, w.lineBuffer + "\n");  // A last line without a newline is never a protocol line.
            w.lineBuffer.clear();
        }
        w.outOpen = false;
        closeFd(w.child.stdoutFd);
        if (!w.reaped) {
            w.outEofAt = Clock::now();
        }
    }
}

bool Supervisor::handleLine(Worker& w, std::string_view line) {
    if (line.substr(0, Frames::kLineMarker.size()) != Frames::kLineMarker) {
        appendStderr(w, std::string(line) + "\n");  // Noise: GC statistics, warnings.
        return true;
    }
    line.remove_prefix(Frames::kLineMarker.size());
    const std::size_t sp = line.find(' ');
    const std::string_view verb = line.substr(0, sp);
    const std::string_view rest = sp == std::string_view::npos ? std::string_view() : line.substr(sp + 1);
    bool ok;
    if (verb == "ready") {
        ok = onReady(w, rest);
    } else if (verb == "done") {
        ok = onDone(w, rest);
    } else if (verb == "retire") {
        ok = onRetire(w, rest);
    } else {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " sent an unknown line: " + std::string(line);
        ok = false;
    }
    if (!ok) {
        pendingError_ = true;
    }
    return ok;
}

bool Supervisor::onReady(Worker& w, std::string_view rest) {
    if (w.state != WorkerState::Starting) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " sent ready twice";
        return false;
    }
    Announcement a;
    std::string error;
    if (!parseReady(rest, a, error)) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + ": " + error;
        return false;
    }
    startupFailuresInARow_ = 0;
    w.state = WorkerState::Idle;
    std::string openError;
    if (!w.frames.open(w.resultsPath, openError)) {
        pendingErrorText_ = openError;
        return false;
    }
    if (announced_) {
        if (a.count != ann_.count || a.raw != ann_.raw) {
            pendingErrorText_ = "worker " + std::to_string(w.index) + " announced " + std::to_string(a.count) +
                                " tests (" + a.raw + "), an earlier worker " + std::to_string(ann_.count) + " (" +
                                ann_.raw + "): the test tree is not deterministic";
            return false;
        }
        return dispatch(w);
    }

    // The first ready: the setup logs, the kind, the queue, the reporter's beginning.
    announced_ = true;
    ann_ = std::move(a);
    std::vector<WorkerIo::Event> events;
    io_->drainNow(w.errKey, events);
    for (const WorkerIo::Event& e : events) {
        handleEvent(e);
    }
    if (w.stderrFile && w.stderrBytes > 0) {
        std::fflush(w.stderrFile);
        std::ifstream in(w.stderrPath, std::ios::binary);
        std::string setup((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!setup.empty()) {
            say("Debug logs captured when setting up tests: -----------\n\n" + setup +
                "\n------------------------------------------------------\n\n");
        }
    }

    info_.report = config_.report;
    info_.seed = config_.seed;
    info_.fuzz = config_.fuzz;
    info_.verbosity = config_.verbosity;
    info_.globs = config_.globs;
    info_.paths = config_.paths;
    info_.resultsDir = config_.resultsDir;
    reporter_ = makeReporter(info_, out_);

    if (ann_.kind == "Invalid" || ann_.count == 0) {
        // elm-test-rs reports such a run as 0 tests, then restarts the reporter with its kind.
        noTests_ = true;
        if (ann_.kind == "Invalid") {
            invalid_ = ann_.error.empty() ? std::string("invalid tests") : ann_.error;
        }
        say("No exposed values of type Test was found. Did you forget to expose them?\n");
        for (auto& other : workers_) {
            if (other && (other->state == WorkerState::Idle)) {
                sendStop(*other);
            }
        }
        return true;
    }

    kind_ = ann_.kind == "Only" ? RunKind::Only : ann_.kind == "Skipping" ? RunKind::Skipping : RunKind::Plain;
    std::vector<std::pair<uint64_t, uint64_t>> base;
    bool anySuiteQueued = false;
    if (ann_.plain > 0) {
        base.emplace_back(0, std::min(ann_.plain, ann_.count));
    }
    for (const SuiteEntry& s : ann_.suites) {
        if (s.queued && s.size > 0) {
            base.emplace_back(s.first, s.first + s.size);
            anySuiteQueued = true;
        }
    }
    normalizeRanges(base);
    queuedIntervals_ = config_.onlyIds.empty() ? base : intersect(base, config_.onlyIds);
    idsQueued_ = 0;
    for (const auto& [x, y] : queuedIntervals_) {
        idsQueued_ += y - x;
    }
    queue_.reset(queuedIntervals_);
    if (!store_.open(config_.resultsDir, ann_.count, error)) {
        pendingErrorText_ = error;
        return false;
    }
    storeOpen_ = true;
    info_.testCount = idsQueued_;
    info_.countIsUpperBound = config_.filter.has_value() && anySuiteQueued;
    reporter_->begin(info_);
    for (auto& other : workers_) {
        if (other && other->state == WorkerState::Idle && !dispatch(*other)) {
            return false;
        }
    }
    return true;
}

bool Supervisor::onDone(Worker& w, std::string_view rest) {
    if (w.state != WorkerState::Busy || !w.current) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " sent done holding no command";
        return false;
    }
    unsigned long long end = 0, rb = 0, lb = 0;
    if (std::sscanf(std::string(rest).c_str(), "%llu %llu %llu", &end, &rb, &lb) != 3) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " sent a bad done line: " + std::string(rest);
        return false;
    }
    if (static_cast<int64_t>(end) != w.current->doneEnd()) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " answered '" + w.current->text() + "' with done " +
                            std::to_string(end);
        return false;
    }
    std::string error;
    if (!readFrames(w, rb, true, error)) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + ": " + error;
        return false;
    }
    unblamedInARow_ = 0;
    const Command finished = *w.current;
    w.current.reset();
    w.state = WorkerState::Idle;
    if (finished.kind == Command::Kind::Labels && w.pendingCrash) {
        PendingCrash pc = std::move(*w.pendingCrash);
        w.pendingCrash.reset();
        std::vector<std::string> labels = labelsFromPayload(w.labelsPayload, pc.sub);
        emitCrash(pc, labels.empty() ? pc.fallbackLabels : labels);
    }
    return dispatch(w);
}

bool Supervisor::onRetire(Worker& w, std::string_view rest) {
    // JVM after a caught StackOverflowError: the result is written, the worker exits 0. Read its frames; the end of
    // the process is then handled as an unblamed end that does not count towards the crash-loop guard.
    unsigned long long rb = 0, lb = 0;
    if (w.state != WorkerState::Busy || std::sscanf(std::string(rest).c_str(), "%llu %llu", &rb, &lb) != 2) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + " sent a bad retire line";
        return false;
    }
    std::string error;
    if (!readFrames(w, rb, true, error)) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + ": " + error;
        return false;
    }
    w.retired = true;
    return true;
}

// ========== Dealing work ==========

bool Supervisor::sendCommand(Worker& w, const Command& c) {
    w.current = c;
    w.state = WorkerState::Busy;
    w.cmdExpected = c.a;
    w.cmdLast.reset();
    w.cmdGaps.clear();
    w.labelsPayload.clear();
    writeAll(w.child.stdinFd, c.text() + "\n");  // EPIPE: the death is found by the poll.
    return true;
}

void Supervisor::sendStop(Worker& w) {
    writeAll(w.child.stdinFd, "stop\n");
    closeFd(w.child.stdinFd);
    w.state = WorkerState::Stopping;
}

bool Supervisor::dispatch(Worker& w) {
    if (noTests_) {
        sendStop(w);
        return true;
    }
    if (!w.privateQueue.empty()) {
        const Command c = w.privateQueue.front();
        w.privateQueue.pop_front();
        return sendCommand(w, c);
    }
    const uint64_t workers = std::max<uint64_t>(1, config_.workers);
    const uint64_t size = std::max<uint64_t>(1, std::min<uint64_t>(kMaxRange, queue_.remaining() / (4 * workers)));
    const auto range = queue_.take(size);
    if (!range) {
        sendStop(w);
        return true;
    }
    Command c;
    c.kind = Command::Kind::Run;
    c.a = static_cast<int64_t>(range->first);
    c.b = static_cast<int64_t>(range->second);
    return sendCommand(w, c);
}

// ========== Results ==========

bool Supervisor::readFrames(Worker& w, uint64_t limit, bool exact, std::string& error) {
    if (!w.frames.isOpen()) {
        std::string openError;
        if (!w.frames.open(w.resultsPath, openError)) {
            if (!exact) {
                return true;  // A worker that died before creating its file has no frame.
            }
            error = openError;
            return false;
        }
    }
    return w.frames.read(limit, exact, [&](const Frames::Frame& f) { onFrame(w, f); }, error);
}

void Supervisor::noteProgress(Worker& w, int64_t id, uint64_t n, int32_t sub) {
    if (w.current && w.current->kind == Command::Kind::Run && id > w.cmdExpected) {
        w.cmdGaps.emplace_back(w.cmdExpected, id);
    }
    w.cmdExpected = std::max<int64_t>(w.cmdExpected, id + static_cast<int64_t>(n));
    w.cmdLast = std::make_pair(id + static_cast<int64_t>(n) - 1, n > 1 ? 0 : sub);
    w.lastCounted = w.cmdLast;
}

void Supervisor::onFrame(Worker& w, const Frames::Frame& f) {
    const Frames::Header& h = f.header;
    const int32_t sub = static_cast<int32_t>(h.sub);
    auto alreadyCounted = [&](int64_t id, int32_t s) {
        return w.lastCounted && std::make_pair(id, s) <= *w.lastCounted;
    };
    switch (h.kind) {
        case Frames::FrameKind::PassRun: {
            if (f.payload.size() < 16) {
                return;
            }
            const auto* p = reinterpret_cast<const unsigned char*>(f.payload.data());
            const uint64_t n = Frames::getU64(p);
            const uint64_t durSum = Frames::getU64(p + 8);
            if (n == 0 || alreadyCounted(h.id, 0)) {
                ignoredFrames_ += n == 0 ? 0 : 1;
                return;
            }
            counters_.passed += n;
            counters_.results += n;
            counters_.durationNs += durSum;
            store_.setRange(h.id, n);
            noteProgress(w, h.id, n, 0);
            return;
        }
        case Frames::FrameKind::Pass:
            if (alreadyCounted(h.id, sub)) {
                ++ignoredFrames_;
                return;
            }
            counters_.passed += 1;
            counters_.results += 1;
            counters_.durationNs += h.durationNs;
            store_.setBit(h.id);
            noteProgress(w, h.id, 1, sub);
            return;
        case Frames::FrameKind::Record: {
            if (alreadyCounted(h.id, sub)) {
                ++ignoredFrames_;
                return;
            }
            WorkerRecord rec;
            std::string error;
            if (!rec.parse(f.payload, error)) {
                pendingError_ = true;
                pendingErrorText_ = "worker " + std::to_string(w.index) + " wrote a bad record for test " +
                                    std::to_string(h.id) + ": " + error;
                return;
            }
            counters_.results += 1;
            counters_.durationNs += h.durationNs;
            if (rec.failed) {
                counters_.failed += 1;
            }
            if (rec.todo) {
                counters_.todo += 1;
            }
            if (!rec.failed && !rec.todo) {
                if (rec.status == "pass") {
                    counters_.passed += 1;
                } else {
                    counters_.failed += 1;
                }
            }
            if (rec.kind && kind_ != RunKind::Only) {
                kind_ = *rec.kind == "Only" ? RunKind::Only : *rec.kind == "Skipping" ? RunKind::Skipping : kind_;
            }
            store_.setBit(h.id);
            if (rec.status != "pass" || recordPasses_ || rec.kind) {
                std::optional<LogRef> log;
                if (h.logBytes > 0) {
                    log = LogRef{w.logName, h.logOffset, h.logBytes};
                }
                store_.writeRecordLine(h.id, sub, rec, static_cast<double>(h.durationNs) / 1e6, log);
            }
            if (rec.hasText && !rec.text.empty() && reporter_) {
                reporter_->result(rec.text);
            }
            noteProgress(w, h.id, 1, sub);
            return;
        }
        case Frames::FrameKind::Labels:
            w.labelsPayload.assign(f.payload.data(), f.payload.size());
            return;
        case Frames::FrameKind::RangeDone: {
            if (f.payload.size() < 16 + 8 * Frames::kHistogramBuckets) {
                return;
            }
            const auto* p = reinterpret_cast<const unsigned char*>(f.payload.data());
            counters_.filtered += Frames::getU64(p);
            for (std::size_t k = 0; k < Frames::kHistogramBuckets; ++k) {
                counters_.histogram[k] += Frames::getU64(p + 16 + 8 * k);
            }
            return;
        }
    }
}

std::vector<std::string> Supervisor::labelsFromPayload(const std::string& payload, int32_t sub) const {
    std::vector<std::string> out;
    if (payload.empty()) {
        return out;
    }
    JsonTape::Document doc;
    std::string error;
    if (!doc.parse(payload.data(), payload.size(), error) || doc.root().type != JsonTape::Type::Array) {
        return out;
    }
    const uint32_t index = sub >= 0 ? static_cast<uint32_t>(sub) : 0;
    uint32_t list = doc.element(doc.root(), index);
    if (list == JsonTape::kNone) {
        list = doc.element(doc.root(), 0);
    }
    if (list == JsonTape::kNone || doc.at(list).type != JsonTape::Type::Array) {
        return out;
    }
    for (uint32_t c = doc.at(list).first; c != JsonTape::kNone; c = doc.at(c).next) {
        out.push_back(doc.at(c).text);
    }
    return out;
}

std::vector<std::string> Supervisor::fallbackLabels(int64_t id) const {
    for (const SuiteEntry& s : ann_.suites) {
        if (id >= 0 && static_cast<uint64_t>(id) >= s.first && static_cast<uint64_t>(id) < s.first + s.size) {
            // Test.Indexed.label: String.trim (name ++ " #" ++ String.fromInt i).
            std::string label = s.name + " #" + std::to_string(static_cast<uint64_t>(id) - s.first);
            const std::size_t a = label.find_first_not_of(" \t\n\r");
            label = a == std::string::npos ? std::string() : label.substr(a);
            return {label};
        }
    }
    return {"test #" + std::to_string(id)};
}

void Supervisor::emitCrash(PendingCrash& pc, const std::vector<std::string>& labels) {
    counters_.results += 1;
    counters_.failed += 1;
    if (pc.timedOut) {
        counters_.timedOut += 1;
    } else {
        counters_.crashed += 1;
    }
    counters_.durationNs += static_cast<uint64_t>(pc.durationMs * 1e6);
    store_.setBit(pc.id);
    store_.writeCrashLine(pc.id, pc.sub, labels, pc.durationMs, pc.description, pc.log, pc.fields);
    if (reporter_) {
        CrashReport r;
        r.labels = labels;
        r.description = pc.description;
        r.logs = pc.logs;
        r.durationMs = pc.durationMs;
        reporter_->crash(r);
    }
}

// ========== Ends, crashes, timeouts ==========

void Supervisor::closeWorkerFiles(Worker& w) {
    if (w.stderrFile) {
        if (w.stderrDropped > 0) {
            const std::string note =
                "\n[eco-test: " + std::to_string(w.stderrDropped) + " more bytes of stderr were dropped]\n";
            std::fwrite(note.data(), 1, note.size(), w.stderrFile);
        }
        std::fclose(w.stderrFile);
        w.stderrFile = nullptr;
    }
    closeFd(w.child.stdinFd);
    w.frames.close();
}

bool Supervisor::pollWorkers() {
    for (auto& wp : workers_) {
        if (!wp || wp->state == WorkerState::Dead) {
            continue;
        }
        Worker& w = *wp;
        if (!w.reaped) {
            Elm::platform::ChildExit e;
            Elm::platform::ChildUsage usage;
            const Elm::platform::ChildState st = Elm::platform::pollChild(w.child, e, &usage);
            if (st == Elm::platform::ChildState::Ended) {
                w.reaped = true;
                w.exit = e;
                noteWorkerUsage(usage);
            } else if (st == Elm::platform::ChildState::Error) {
                w.reaped = true;  // Already reaped or never there; its exit is unknown.
            } else if (!w.outOpen && Clock::now() - w.outEofAt > std::chrono::milliseconds(kEofGraceMs)) {
                // It closed its protocol channel but lives on: end it.
                w.supervisorKill = true;
                Elm::platform::killChild(w.child);
            }
        }
        if (!w.reaped) {
            continue;
        }
        // The process is gone: read what is left in its pipes (a last `done` may be among it), then handle its end.
        for (int round = 0; round < 64 && (w.outOpen || w.errOpen); ++round) {
            std::vector<WorkerIo::Event> events;
            if (w.outOpen) {
                io_->drainNow(w.outKey, events);
            }
            if (w.errOpen) {
                io_->drainNow(w.errKey, events);
            }
            if (events.empty()) {
                break;
            }
            for (const WorkerIo::Event& e : events) {
                handleEvent(e);
                if (pendingError_) {
                    return false;
                }
            }
        }
        if (w.outOpen) {
            io_->unwatch(w.outKey);
            w.outOpen = false;
            closeFd(w.child.stdoutFd);
        }
        if (w.errOpen) {
            io_->unwatch(w.errKey);
            w.errOpen = false;
            closeFd(w.child.stderrFd);
        }
        if (gInterrupted) {
            return true;  // Never classify an end the interrupt caused.
        }
        if (!finishWorkerEnd(w)) {
            return false;
        }
    }
    return true;
}

bool Supervisor::finishWorkerEnd(Worker& w) {
    const WorkerState was = w.state;
    w.state = WorkerState::Dead;
    Elm::platform::releaseChild(w.child);
    switch (was) {
        case WorkerState::Stopping:
            if (!(w.exit.exited && w.exit.code == 0)) {
                say("eco-test: warning: worker " + std::to_string(w.index) + " ended with " + describeExit(w.exit) +
                    " after stop\n");
            }
            closeWorkerFiles(w);
            return true;
        case WorkerState::Starting: {
            closeWorkerFiles(w);
            ++startupFailuresInARow_;
            const std::string failure = "the test runner ended with " + describeExit(w.exit) +
                                        " before it was ready" +
                                        (w.ring.empty() ? std::string(".") : ":\n" + lastLines(withoutRuntimeReport(w.ring), 40));
            if (!firstStartupFailureSaved_) {
                firstStartupFailure_ = failure;
                firstStartupFailureSaved_ = true;
            }
            const bool needed = !w.privateQueue.empty() || w.pendingCrash.has_value();
            if (!announced_ && allDead()) {
                pendingErrorText_ = firstStartupFailure_;
                return false;
            }
            if (startupFailuresInARow_ >= kMaxStartupFailures) {
                pendingErrorText_ = failure + (announced_ ? "" : "\n(" + std::to_string(kMaxStartupFailures) +
                                                                     " workers failed to start)");
                return false;
            }
            if (needed || (announced_ && queue_.remaining() > 0)) {
                std::string error;
                ++replacements_;
                if (!startWorker(w.index, w.generation + 1, std::move(w.privateQueue), std::move(w.pendingCrash),
                                 error)) {
                    pendingErrorText_ = error;
                    return false;
                }
            }
            return true;
        }
        case WorkerState::Idle: {
            closeWorkerFiles(w);
            if (noTests_) {
                return true;
            }
            if (++unblamedInARow_ >= kMaxUnblamed) {
                pendingErrorText_ = "worker " + std::to_string(w.index) + " ended with " + describeExit(w.exit) +
                                    " between tests; " + std::to_string(kMaxUnblamed) +
                                    " workers ended so in a row, which is not a test's doing:\n" + lastLines(withoutRuntimeReport(w.ring), 40);
                return false;
            }
            if (!w.privateQueue.empty() || w.pendingCrash || queue_.remaining() > 0) {
                std::string error;
                ++replacements_;
                if (!startWorker(w.index, w.generation + 1, std::move(w.privateQueue), std::move(w.pendingCrash),
                                 error)) {
                    pendingErrorText_ = error;
                    return false;
                }
            }
            return true;
        }
        case WorkerState::Busy:
            return handleCrash(w);
        case WorkerState::Dead:
            return true;
    }
    return true;
}

bool Supervisor::handleCrash(Worker& w) {
    const Command cmd = *w.current;
    // 1. Every complete frame past the last `done`.
    std::string error;
    if (!readFrames(w, UINT64_MAX, false, error)) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + ": " + error;
        return false;
    }
    if (pendingError_) {
        return false;
    }
    // 2. The slot: which test, in which phase.
    const SlotNs::Snapshot snap = SlotNs::SlotView(slots_[static_cast<std::size_t>(w.index)].data()).read(1000);
    const bool inTest = !snap.torn && snap.phase != SlotNs::Phase::Idle && snap.id >= 0;
    bool blamed = inTest && !w.retired;
    std::deque<Command> requeue;
    std::optional<PendingCrash> pending = std::move(w.pendingCrash);  // An earlier crash still waiting for labels.
    w.pendingCrash.reset();

    if (cmd.kind == Command::Kind::Labels) {
        // The labels request itself crashed: the waiting record takes its fallback labels; nothing is blamed.
        if (pending) {
            emitCrash(*pending, pending->fallbackLabels);
            pending.reset();
        }
        blamed = false;
    } else if (blamed) {
        // The slot must name a test of this command that has no result yet; otherwise it is stale.
        const auto crashed = std::make_pair(snap.id, snap.sub);
        const bool inCommand = cmd.kind == Command::Kind::Run ? snap.id >= cmd.a && snap.id < cmd.b
                                                              : snap.id == cmd.a && snap.sub >= cmd.b;
        if (!inCommand || (w.cmdLast && crashed <= *w.cmdLast)) {
            blamed = false;
        }
    }

    const bool timedOut = w.timedOutKill;
    if (blamed) {
        // 3. Requeue: the ids of the command with no frame before the crashed one, the rest of its runners, the rest
        // of the command.
        const int64_t c = snap.id;
        if (cmd.kind == Command::Kind::Run) {
            for (const auto& [ga, gb] : w.cmdGaps) {
                requeue.push_back(Command{Command::Kind::Run, ga, gb});
            }
            if (c > w.cmdExpected) {
                requeue.push_back(Command{Command::Kind::Run, w.cmdExpected, c});
            }
        }
        if (snap.phase != SlotNs::Phase::Building && snap.sub >= 0 && isIndexed(c)) {
            requeue.push_back(Command{Command::Kind::Resume, c, snap.sub + 1});
        }
        if (cmd.kind == Command::Kind::Run && c + 1 < cmd.b) {
            requeue.push_back(Command{Command::Kind::Run, c + 1, cmd.b});
        }

        // 4. Classify, and make the record.
        const std::string tail = lastLines(withoutRuntimeReport(w.ring), kTailLines);
        const Classification cl =
            classify(w.exit, w.ring, timedOut, config_.timeoutSeconds, w.supervisorKill && !timedOut);
        PendingCrash pc;
        pc.id = c;
        pc.sub = snap.phase == SlotNs::Phase::Building ? -1 : snap.sub;
        pc.phase = snap.phase;
        pc.timedOut = timedOut;
        pc.description = cl.text + (tail.empty() ? std::string() : "\n\n" + tail);
        pc.fields.kind = cl.kind;
        if (w.exit.exited) {
            pc.fields.exit = w.exit.code;
        }
        if (w.exit.signaled) {
            pc.fields.signal = w.exit.signal;
        }
        pc.fields.stderrTail = tail;
        pc.fallbackLabels = fallbackLabels(c);
        if (w.seenStarted == snap.testsStarted) {
            pc.durationMs =
                std::chrono::duration<double, std::milli>(Clock::now() - w.seenSince).count();
        }
        if (snap.phase != SlotNs::Phase::Building) {
            // The logs the test wrote before it crashed (natively the atexit flush wrote them; after a signal they
            // are lost).
            std::error_code ec;
            const uint64_t size = fs::file_size(w.logPath, ec);
            if (!ec && size > snap.logStart) {
                const uint64_t n = std::min<uint64_t>(size - snap.logStart, kMaxCrashLogBytes);
                std::ifstream in(w.logPath, std::ios::binary);
                in.seekg(static_cast<std::streamoff>(snap.logStart));
                std::string text(static_cast<std::size_t>(n), '\0');
                in.read(text.data(), static_cast<std::streamsize>(n));
                text.resize(static_cast<std::size_t>(in.gcount()));
                pc.logs = splitLogLines(text);
                pc.log = LogRef{w.logName, snap.logStart, size - snap.logStart};
            }
        }
        // 5. The replacement asks for the labels first, except after a crash while building (building would crash
        // again): then the fallback labels are used at once.
        if (snap.phase == SlotNs::Phase::Building) {
            emitCrash(pc, pc.fallbackLabels);
        } else {
            requeue.push_front(Command{Command::Kind::Labels, c, 0});
            pending = std::move(pc);
        }
        unblamedInARow_ = 0;
    } else {
        // Unblamed: the worker died between tests (or retired). Every id of the command without a frame is re-run,
        // with the rest of the last id's runners first.
        if (!w.retired && ++unblamedInARow_ >= kMaxUnblamed) {
            pendingErrorText_ = "worker " + std::to_string(w.index) + " ended with " + describeExit(w.exit) +
                                " between tests; " + std::to_string(kMaxUnblamed) +
                                " workers ended so in a row, which is not a test's doing:\n" + lastLines(withoutRuntimeReport(w.ring), 40);
            return false;
        }
        if (cmd.kind == Command::Kind::Run) {
            for (const auto& [ga, gb] : w.cmdGaps) {
                requeue.push_back(Command{Command::Kind::Run, ga, gb});
            }
            if (w.cmdLast && isIndexed(w.cmdLast->first)) {
                requeue.push_back(Command{Command::Kind::Resume, w.cmdLast->first, w.cmdLast->second + 1});
            }
            if (w.cmdExpected < cmd.b) {
                requeue.push_back(Command{Command::Kind::Run, w.cmdExpected, cmd.b});
            }
        } else if (cmd.kind == Command::Kind::Resume) {
            requeue.push_back(Command{Command::Kind::Resume, cmd.a, w.cmdLast ? w.cmdLast->second + 1 : cmd.b});
        }
    }
    // The dead worker's own private queue follows (it was after the command).
    for (Command& c : w.privateQueue) {
        requeue.push_back(c);
    }
    closeWorkerFiles(w);
    if (requeue.empty() && !pending && queue_.remaining() == 0) {
        return true;  // Nothing left for a replacement.
    }
    ++replacements_;
    if (!startWorker(w.index, w.generation + 1, std::move(requeue), std::move(pending), error)) {
        pendingErrorText_ = error;
        return false;
    }
    return true;
}

void Supervisor::checkTimeouts() {
    const Clock::time_point now = Clock::now();
    for (auto& wp : workers_) {
        if (!wp || wp->state != WorkerState::Busy || wp->reaped) {
            continue;
        }
        Worker& w = *wp;
        const SlotNs::Snapshot snap = SlotNs::SlotView(slots_[static_cast<std::size_t>(w.index)].data()).read(1000);
        if (snap.torn) {
            continue;
        }
        if (snap.testsStarted != w.seenStarted || snap.phase != w.seenPhase) {
            w.seenStarted = snap.testsStarted;
            w.seenPhase = snap.phase;
            w.seenSince = now;
            continue;
        }
        if (config_.timeoutSeconds <= 0 || snap.phase == SlotNs::Phase::Idle || w.timedOutKill) {
            continue;
        }
        if (std::chrono::duration<double>(now - w.seenSince).count() > config_.timeoutSeconds) {
            w.timedOutKill = true;
            w.supervisorKill = true;
            Elm::platform::killChild(w.child);
        }
    }
}

void Supervisor::killAll() {
    for (auto& wp : workers_) {
        if (!wp || wp->state == WorkerState::Dead) {
            continue;
        }
        Worker& w = *wp;
        if (!w.reaped) {
            w.supervisorKill = true;
            Elm::platform::killChild(w.child);
            Elm::platform::ChildUsage usage;
            w.exit = Elm::platform::waitChild(w.child, &usage);
            noteWorkerUsage(usage);
            w.reaped = true;
        }
        if (w.outOpen) {
            io_->unwatch(w.outKey);
            w.outOpen = false;
        }
        if (w.errOpen) {
            io_->unwatch(w.errKey);
            w.errOpen = false;
        }
        closeFd(w.child.stdoutFd);
        closeFd(w.child.stderrFd);
        closeWorkerFiles(w);
        Elm::platform::releaseChild(w.child);
        w.state = WorkerState::Dead;
    }
}

bool Supervisor::allDead() const {
    for (const auto& wp : workers_) {
        if (wp && wp->state != WorkerState::Dead) {
            return false;
        }
    }
    return true;
}

// ========== The end ==========

RunTotals Supervisor::totals() const {
    RunTotals t;
    t.passed = counters_.passed;
    t.failed = counters_.failed;
    t.todo = counters_.todo;
    t.results = counters_.results;
    t.durationMs = static_cast<double>(counters_.durationNs) / 1e6;
    t.kind = kind_;
    t.invalid = invalid_;
    t.recordsFile = store_.recordsPath();
    return t;
}

void Supervisor::finishFiles(int exitCode, bool deleteDir) {
    if (storeOpen_) {
        store_.flush();
        store_.close();
        storeOpen_ = false;
    }
    for (MappedFile& s : slots_) {
        s.close();
    }
    const double wallMs = std::chrono::duration<double, std::milli>(Clock::now() - started_).count();
    std::string json;
    JsonWriter j(json, 2);
    j.beginObject();
    j.key("tool").string("eco-test");
    j.key("version").string(versionString());
    j.key("exitCode").integer(exitCode);
    j.key("kind").string(invalid_ ? "Invalid"
                                  : kind_ == RunKind::Only ? "Only"
                                                           : kind_ == RunKind::Skipping ? "Skipping" : "Plain");
    j.key("count").unsignedInteger(ann_.count);
    j.key("idsQueued").unsignedInteger(idsQueued_);
    j.key("results").unsignedInteger(counters_.results);
    j.key("passed").unsignedInteger(counters_.passed);
    j.key("failed").unsignedInteger(counters_.failed);
    j.key("todo").unsignedInteger(counters_.todo);
    j.key("crashed").unsignedInteger(counters_.crashed);
    j.key("timedOut").unsignedInteger(counters_.timedOut);
    j.key("filtered").unsignedInteger(counters_.filtered);
    j.key("seed").unsignedInteger(config_.seed);
    j.key("fuzz").unsignedInteger(config_.fuzz);
    j.key("workers").unsignedInteger(config_.workers);
    j.key("replacements").unsignedInteger(replacements_);
    j.key("wallMs").raw(jsNumberToString(std::round(wallMs)));
    j.key("durationSumMs").raw(jsNumberToString(static_cast<double>(counters_.durationNs) / 1e6));
    j.key("histogramMicros").beginArray();
    for (uint64_t v : counters_.histogram) {
        j.unsignedInteger(v);
    }
    j.end();
    j.key("supervisorPeakRssKb").unsignedInteger(peakRssKb());
    // Absent where the system gives no per-child usage (Windows).
    if (workersPeakKnown_) {
        j.key("workersPeakRssKb").unsignedInteger(workersPeakRssKb_);
    }
    j.end();
    std::string error;
    writeTextFile(config_.resultsDir / "summary.json", json, error);
    std::error_code ec;
    if (deleteDir) {
        fs::remove_all(config_.resultsDir, ec);
    } else {
        say("eco-test: results in " + config_.resultsDir.string() + "\n");
    }
}

int Supervisor::finishRun() {
    if (noTests_) {
        RunTotals t = totals();
        if (reporter_) {
            reporter_->end(t);
        }
        out_.flush();
        finishFiles(2, false);
        return 2;
    }
    if (queue_.remaining() != 0) {
        return toolError("the workers ended with " + std::to_string(queue_.remaining()) + " ids never dealt");
    }
    // Every result counted: each queued id has a result or was filtered out.
    const uint64_t known = store_.popcount();
    if (known + counters_.filtered != idsQueued_) {
        std::string detail;
        if (const auto missing = store_.firstClear(queuedIntervals_); missing && counters_.filtered == 0) {
            detail = "; the first without one is " + std::to_string(*missing);
        }
        return toolError(std::to_string(known) + " ids have a result and " + std::to_string(counters_.filtered) +
                         " were filtered out, of " + std::to_string(idsQueued_) + " queued" + detail);
    }
    if (ignoredFrames_ > 0) {
        say("eco-test: warning: " + std::to_string(ignoredFrames_) + " result frames repeated an earlier result\n");
    }
    if (!store_.flush()) {
        return toolError("cannot write " + store_.recordsPath().string());
    }
    const RunTotals t = totals();
    const bool ended = reporter_->end(t);
    out_.flush();
    if (!ended) {
        finishFiles(1, false);
        return 1;
    }
    int code = 0;
    if (t.results == 0 || kind_ != RunKind::Plain || t.failed + t.todo > 0) {
        code = 2;
    }
    if (config_.verbosity > 0) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started_).count();
        say("Running duration (supervisor): " + std::to_string(ms) + " ms\n");
    }
    finishFiles(code, code == 0 && !config_.keepResults);
    return code;
}

int Supervisor::run() {
    gLastInterrupted = false;
    std::string error;
    if (!prepareResultsDir(error)) {
        say("eco-test: " + error + "\n");
        return 1;
    }
    SignalGuard signals(options_.handleSignals);
    io_ = options_.threadIo ? makeThreadWorkerIo() : makeDefaultWorkerIo();
    recordPasses_ = config_.recordAll || ((config_.report == RunConfig::Report::ConsoleColor ||
                                           config_.report == RunConfig::Report::ConsoleNoColor) &&
                                          config_.verbosity > 0);
    workerRecordAll_ = recordPasses_ || config_.report == RunConfig::Report::Json ||
                       config_.report == RunConfig::Report::Junit || config_.report == RunConfig::Report::Exercism;

    const unsigned n = std::max(1u, config_.workers);
    workers_.resize(n);
    slots_.resize(n);
    for (unsigned i = 0; i < n; ++i) {
        if (!slots_[i].create(config_.resultsDir / ("slot-" + std::to_string(i)), SlotNs::kFileBytes, error)) {
            say("eco-test: " + error + "\n");
            return 1;
        }
        SlotNs::SlotView(slots_[i].data()).initHeader();
    }
    for (unsigned i = 0; i < n; ++i) {
        if (!startWorker(static_cast<int>(i), 0, {}, std::nullopt, error)) {
            return toolError(error);
        }
    }

    std::vector<WorkerIo::Event> events;
    for (;;) {
        if (gInterrupted) {
            break;
        }
        events.clear();
        io_->wait(kTickMs, events);
        // A batch may hold a worker's `ready` and the setup logs it wrote to stderr before it: handle stderr
        // first, so that onReady sees them (each stream keeps its own order).
        std::stable_partition(events.begin(), events.end(), [this](const WorkerIo::Event& e) { return isErrKey(e.key); });
        for (const WorkerIo::Event& e : events) {
            handleEvent(e);
            if (pendingError_) {
                break;
            }
        }
        if (pendingError_) {
            return toolError(pendingErrorText_);
        }
        if (gInterrupted) {
            break;
        }
        if (!pollWorkers()) {
            return toolError(pendingErrorText_);
        }
        if (gInterrupted) {
            break;
        }
        checkTimeouts();
        out_.flush();
        if (allDead()) {
            break;
        }
    }
    if (gInterrupted) {
        gLastInterrupted = true;
        out_.flush();
        killAll();
        say("eco-test: interrupted\n");
        finishFiles(1, false);
        return 1;
    }
    if (!announced_) {
        return toolError(firstStartupFailureSaved_ ? firstStartupFailure_ : "no worker started");
    }
    return finishRun();
}

} // namespace

// ========== Public ==========

Elm::platform::SpawnSpec workerCommand(const RunConfig& config) {
    Elm::platform::SpawnSpec spec;
    spec.shellKind = Elm::platform::kShellNone;
    spec.inheritCwd = false;
    spec.cwd = config.generatedRoot.string();
    spec.envMode = Elm::platform::kEnvInherit;
    spec.killTreeOnRelease = true;
    auto env = [](const char* name) -> std::string {
        const char* v = std::getenv(name);
        return v ? std::string(v) : std::string();
    };
    switch (config.target) {
        case RunConfig::Target::Native:
            spec.program = config.runner.string();
            break;
        case RunConfig::Target::Js: {
            // `node -e <launcher> <runner.js>`: the launcher starts the worker module (plan 12 may move it into a
            // generated bin/runner.run.js). A dev-mode build warns "Compiled in DEV mode" on stderr as it loads,
            // which would show as a setup log; elm-test-rs does not show it, so the launcher drops that one
            // warning and passes every other through.
            const std::string node = env("ECO_TEST_NODE");
            spec.program = node.empty() ? "node" : node;
            spec.args = {"-e",
                         "const w=console.warn;console.warn=(m,...r)=>{if(typeof m==='string'&&"
                         "m.startsWith('Compiled in DEV mode'))return;w(m,...r);};"
                         "const e=require(process.argv[1]);console.warn=w;e.Elm.Runner.init();",
                         config.runner.string()};
            break;
        }
        case RunConfig::Target::Jvm: {
            std::error_code ec;
            std::string java = env("ECO_TEST_JAVA");
            if (java.empty() && !env("JAVA_HOME").empty()) {
                java = (fs::path(env("JAVA_HOME")) / "bin" / "java").string();
            }
#if defined(ECO_TEST_DEV_JAVA)
            if (java.empty() && fs::exists(ECO_TEST_DEV_JAVA, ec)) {
                java = ECO_TEST_DEV_JAVA;
            }
#endif
            spec.program = java.empty() ? "java" : java;
            // A 256 MiB Elm stack instead of the 1 GiB default (EcoMain): a test that overflows it is caught sooner.
            spec.args = {"-XX:+UseSerialGC", "-Deco.stack.mb=256"};
            std::string runtimeJar = env("ECO_TEST_RUNTIME_JAR");
#if defined(ECO_TEST_DEV_RUNTIME_JAR)
            if (runtimeJar.empty() && fs::exists(ECO_TEST_DEV_RUNTIME_JAR, ec)) {
                runtimeJar = ECO_TEST_DEV_RUNTIME_JAR;
            }
#endif
            if (!runtimeJar.empty()) {
#if defined(_WIN32)
                const char* sep = ";";
#else
                const char* sep = ":";
#endif
                spec.args.push_back("-cp");
                spec.args.push_back(runtimeJar + sep + config.runner.string());
                spec.args.push_back("eco.program.Main");
            } else {
                spec.args.push_back("-jar");
                spec.args.push_back(config.runner.string());
            }
            break;
        }
    }
    return spec;
}

int runSupervisorWith(const RunConfig& config, const SupervisorOptions& options) {
    Supervisor s(config, options);
    return s.run();
}

int runSupervisor(const RunConfig& config) { return runSupervisorWith(config, SupervisorOptions{}); }

bool supervisorInterrupted() { return gLastInterrupted; }

} // namespace Elm::EcoTest
