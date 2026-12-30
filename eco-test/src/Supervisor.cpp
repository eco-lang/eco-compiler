//===- Supervisor.cpp - The eco-test supervisor --------------------------------===//
//
// The supervisor is one loop on one thread. Each pass waits a short time for data on the workers' pipes, handles the
// protocol lines among it (ResultFrames.hpp), looks for workers that have ended, and checks the time limit. It is over
// when every worker has ended, or at an interrupt or a tool error.
//
// Dealing. The ids to run are in one shared queue, in ascending order. An id is the number of a test, and one id can
// stand for several runnable tests, called its runners, which are run one after another. A worker holds one command at
// a time. When it is ready for another it gets a range from the front of the queue. The ranges are long at first and
// shorter towards the end, so that the workers finish at about the same time.
//
// Reading. A worker's `done` line says how much of its result file is complete. The frames up to there are read,
// counted, and passed to the store and the reporter.
//
// Ends. When a worker dies holding a command, its complete frames are read first. Then its slot (Slot.hpp) is asked
// which test it was on. If that is a test of the command without a result, the test is normally blamed: its result is a
// crash or a timeout. A test that was being built again to run the rest of its runners is not blamed, however. When no
// test is blamed, the end is unblamed, and several unblamed ends in a row stop the run, because the cause is then
// probably not a test. The end of a worker that announced it with `retire` is not counted.
//
// What is left of the command goes to the worker's replacement, in a private queue that it works through before it
// turns to the shared one. The runners of a blamed id that came before the blamed one are not run again, even if their
// frames were lost with the worker. The private queue keeps the ids to run in ascending order for each process, which
// workers need to find plain tests quickly. Some ids before the last result may have no frame either. Such a gap can be
// an id that the filter removed, but the RangeDone frame that would have counted it is normally missing, so gaps are
// run again.
//
// A blamed test's record needs its labels, which the slot does not hold. The replacement is asked for them first, and
// the record waits for the answer. If the replacement dies over that command, or its answer has no labels, labels are
// made up from the test's id. If the test was still being built, building it for its labels could crash again, so
// labels are made up at once.
//
// Time. The slot holds no clock. The supervisor notes when it sees a change in a slot's count of started ids or in its
// phase, and measures from there with a clock of its own.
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

/// The longest that one pass of the loop waits for pipe data, in milliseconds. Ended workers and the time limit are
/// checked between waits, so this is also about how late they can be noticed.
constexpr int kTickMs = 50;
/// The largest number of ids dealt to a worker at once.
constexpr uint64_t kMaxRange = 4096;
/// The number of bytes of each worker's latest diagnostic output that are kept in memory.
constexpr std::size_t kStderrRing = 64 * 1024;
/// The largest number of bytes of diagnostic output written to one worker's `.stderr` file. The rest is dropped.
constexpr uint64_t kStderrFileCap = 16ull << 20;
/// The largest number of lines of diagnostic output that a crash record quotes.
constexpr int kTailLines = 20;
/// The number of unblamed ends in a row, over all workers, that stops the run. The end of a worker that sent `retire`
/// is not counted.
constexpr int kMaxUnblamed = 3;
/// The number of workers in a row, all ending before they are ready, that stops the run. Fewer do so if no worker is
/// left and none has ever been ready.
constexpr int kMaxStartupFailures = 3;
/// The largest part of a crashed test's log text, in bytes, that is read back for the report.
constexpr std::size_t kMaxCrashLogBytes = 16u << 20;
/// How long a worker may go on running after its stdout has ended, in milliseconds, before it is killed.
constexpr int kEofGraceMs = 5000;

// ========== Signals ==========

/// Set by the signal handler when SIGINT or SIGTERM arrives, and cleared when a `SignalGuard` is created.
volatile std::sig_atomic_t gInterrupted = 0;
/// Whether the last run ended because of an interrupt.
bool gLastInterrupted = false;

/// Records that the run is to end. It is the handler of SIGINT and SIGTERM.
extern "C" void onInterruptSignal(int) { gInterrupted = 1; }

/// The signal handling of a run, in force from construction until destruction.
///
/// SIGINT and SIGTERM set `gInterrupted`, and on POSIX SIGPIPE is ignored. The destructor restores the handlers that
/// were there before. A guard can be neither copied nor moved. Guards must be destroyed in the reverse order of their
/// creation, or the wrong handlers are restored.
class SignalGuard {
public:
    /// Clears `gInterrupted`, and installs the handlers if `install` is true. Otherwise the guard changes no handler.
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
        sa.sa_flags = 0;  // No SA_RESTART: an interrupted system call fails with EINTR.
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

/// A command to a worker, one of those that `ResultFrames.hpp` describes except `stop`.
struct Command {
    enum class Kind { Run, Resume, Labels } kind = Kind::Run;
    int64_t a = 0;  ///< Run: the first id. Resume and Labels: the id.
    int64_t b = 0;  ///< Run: the id after the last. Resume: the first sub to run. Labels: not used.

    /// Returns the line that sends the command, without its newline.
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

    /// Returns the number that must come first in the worker's `done` line for this command.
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

/// The ids of the run that have not yet been dealt to a worker.
///
/// They are dealt in ascending order, each once. The queue is empty until `reset`. Its memory use depends on the number
/// of intervals it was given, not on the number of ids.
class IdQueue {
public:
    /// Replaces the contents with the ids of `intervals`, which are half-open and must be sorted, disjoint and not
    /// empty.
    void reset(std::vector<std::pair<uint64_t, uint64_t>> intervals) {
        intervals_ = std::move(intervals);
        at_ = 0;
        pos_ = intervals_.empty() ? 0 : intervals_[0].first;
        remaining_ = 0;
        for (const auto& [a, b] : intervals_) {
            remaining_ += b - a;
        }
    }

    /// Removes the next ids and returns them as a half-open range, or returns nothing if the queue is empty.
    ///
    /// The range has at most `maxLen` ids, where 0 counts as 1. It is shorter if an interval ends first.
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

    /// Returns the number of ids left.
    uint64_t remaining() const { return remaining_; }

private:
    std::vector<std::pair<uint64_t, uint64_t>> intervals_;  ///< As given to `reset`.
    std::size_t at_ = 0;                                    ///< The interval that holds `pos_`.
    uint64_t pos_ = 0;                                      ///< The next id to deal, unless its interval is used up.
    uint64_t remaining_ = 0;
};

/// Returns the ids that are in both `x` and `y`, which must each be sorted lists of disjoint half-open intervals. The
/// result is such a list too.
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

/// An indexed suite as a `ready` line describes it. Its ids are `first` to `first + size - 1`.
struct SuiteEntry {
    std::string name;
    uint64_t first = 0;
    uint64_t size = 0;
    bool queued = true;  ///< False when the run is restricted to plain tests, so that this suite is not run.
};

/// The contents of a worker's `ready` line: which tests there are.
struct Announcement {
    uint64_t count = 0;            ///< The number of ids.
    std::string raw;               ///< The JSON as sent, with which other workers' are compared.
    std::string kind;              ///< "Plain", "Only", "Skipping" or "Invalid".
    std::string error;             ///< Why the tests are invalid. Empty for the other kinds.
    uint64_t plain = 0;            ///< The number of plain tests. Their ids come first, from 0.
    std::vector<SuiteEntry> suites;
};

/// Reads into `out` what follows `ready` on a worker's line: the count and the JSON.
///
/// Returns false, with the reason in `error`, if the count is not a number, the rest is not a JSON object, or the kind
/// is not one of the four. `out` may then be partly filled. Nothing else is checked. A missing text counts as empty, a
/// missing number as 0, and a missing "queued" as true.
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

/// The cause of a worker's end, as a crash record gives it.
struct Classification {
    std::string kind; ///< A value for `CrashFields::kind`.
    std::string text; ///< The first line of the record's description.
};

/// Returns a name for the signal `sig`: its usual name for the common ones, and otherwise `signal` and the number. On
/// Windows `sig` is an exception code, which is given in hexadecimal.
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

/// Returns the likely cause of a worker's end, judged from `e` and from phrases found in `stderrTail`, the last of its
/// diagnostic output.
///
/// `timedOut` says that it was killed at the time limit, which is `timeoutSeconds`, and then decides alone.
/// `killedBySupervisor` says that the supervisor killed it for another reason.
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

/// Returns a phrase for how a process ended, for messages.
std::string describeExit(const Elm::platform::ChildExit& e) {
    if (e.exited) {
        return "exit code " + std::to_string(e.code);
    }
    if (e.signaled) {
        return "killed by " + signalName(e.signal);
    }
    return "an unknown end";
}

/// Returns `text`, a worker's diagnostic output, without the statistics that some runtimes print as they exit, which
/// would otherwise crowd out the lines that explain a crash.
///
/// Everything is cut from the first line that starts with `[gc-stats] `. The result refers to the memory of `text`. The
/// worker's `.stderr` file still has the statistics, unless they were over its size limit.
std::string_view withoutRuntimeReport(std::string_view text) {
    constexpr std::string_view kMarker = "[gc-stats] ";
    std::size_t at = text.compare(0, kMarker.size(), kMarker) == 0 ? 0 : text.find("\n[gc-stats] ");
    return at == std::string_view::npos ? text : text.substr(0, at);
}

/// Returns the last `lines` lines of `text`, or all of it if it has fewer. Line breaks at its end are dropped first.
/// `lines` must be at least 1.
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

/// Returns the name that the protocol's config line has for `report`. The text is static.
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

/// Returns the peak resident set size of this process in KiB, or 0 if it is not known, as on Windows.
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

/// The result of a test blamed for a crash or a timeout, which may still lack the test's labels.
struct PendingCrash {
    int64_t id = 0;
    int32_t sub = -1;  ///< -1 if the test was still being built.
    SlotNs::Phase phase = SlotNs::Phase::Building;
    bool timedOut = false;
    std::string description;
    CrashFields fields;
    std::vector<std::string> logs;
    std::optional<LogRef> log;  ///< No value if there is no log text. `logs` can hold less than this refers to.
    double durationMs = 0;      ///< An estimate. 0 if the supervisor had not seen the worker start on the id.
    std::vector<std::string> fallbackLabels;  ///< Used if the worker cannot supply the labels.
};

/// What a worker is doing, as far as the supervisor knows.
enum class WorkerState {
    Starting,  ///< It has been sent its config and has not answered `ready`.
    Idle,      ///< It is ready and holds no command.
    Busy,      ///< It holds the command `Worker::current`. A worker that sent `retire` stays in this state.
    Stopping,  ///< It has been sent `stop`.
    Dead,      ///< The process has ended and its end is being, or has been, dealt with. Final.
};

/// One worker process and what the supervisor knows about it.
///
/// Workers are numbered from 0, and a replacement takes over the number of the process it replaces, with the next
/// generation. The number and the generation together name the process's files.
///
/// Destroying a `Worker` closes neither its pipes nor its `.stderr` file, and does not end the process. The supervisor
/// has to do so first.
struct Worker {
    int index = 0;                       ///< The worker's number, which is also that of its slot file.
    int generation = 0;                  ///< 0 for the first process with this number.
    Elm::platform::SpawnedChild child;
    int outKey = -1;                     ///< The `WorkerIo` key of its stdout.
    int errKey = -1;                     ///< The `WorkerIo` key of its stderr.
    bool outOpen = false;                ///< Its stdout is being watched.
    bool errOpen = false;                ///< Its stderr is being watched.
    fs::path resultsPath;
    fs::path logPath;
    fs::path stderrPath;
    std::string logName;                 ///< The name of `logPath` within the results directory.
    /// Its `.stderr` file, owned. Null if it could not be opened or has been closed.
    std::FILE* stderrFile = nullptr;
    uint64_t stderrBytes = 0;            ///< Bytes written to `stderrFile`.
    uint64_t stderrDropped = 0;          ///< Bytes left out of `stderrFile` because of `kStderrFileCap`.
    /// The last `kStderrRing` bytes of its stderr and of stdout text outside the protocol.
    std::string ring;
    std::string lineBuffer;              ///< The start of a stdout line whose end has not arrived.
    bool reaped = false;                 ///< There is no process left to wait for or kill.
    Elm::platform::ChildExit exit;       ///< How it ended, if `reaped`. Both flags are false if that is not known.
    Clock::time_point outEofAt{};        ///< When its stdout ended, if that was before it was reaped.
    WorkerState state = WorkerState::Starting;
    std::optional<Command> current;      ///< The command it holds, if it is `Busy`.
    std::deque<Command> privateQueue;    ///< Work left by earlier generations, done before the shared queue's.
    /// An earlier generation's crash, waiting for the labels from this worker.
    std::optional<PendingCrash> pendingCrash;
    std::string labelsPayload;           ///< The JSON of the current command's Labels frame.
    FrameReader frames;                  ///< The reader of its result file.

    // The progress of the current command, from which the work left after a crash is worked out
    int64_t cmdExpected = 0;             ///< The id after the last one with a result, or the command's first id.
    /// The id and sub of the command's last result. No value before the first.
    std::optional<std::pair<int64_t, int32_t>> cmdLast;
    std::vector<std::pair<int64_t, int64_t>> cmdGaps;   ///< Half-open ranges of ids that the results have passed over.
    std::optional<std::pair<int64_t, int32_t>> lastCounted;  ///< As `cmdLast`, but over all of this process's commands.

    // The state of the slot as last seen, by which the time limit and the duration of a crash are measured
    uint64_t seenStarted = 0;            ///< `Snapshot::testsStarted`.
    SlotNs::Phase seenPhase = SlotNs::Phase::Idle;
    Clock::time_point seenSince{};       ///< When that state was first seen.

    // Why it ended
    bool timedOutKill = false;           ///< The supervisor killed it at the time limit.
    bool supervisorKill = false;         ///< The supervisor killed it, for whatever reason.
    bool retired = false;                ///< It sent `retire`, so its end is expected and no test is to blame.
};

/// One run of the tests, from the empty results directory to the exit code.
class Supervisor {
public:
    /// Prepares a run. `config` and `options` are not copied and must outlive the object.
    Supervisor(const RunConfig& config, const SupervisorOptions& options)
        : config_(config), options_(options), out_(options.outFd), err_(options.errFd) {}

    /// Makes the run and returns its exit code. It may be called only once. No worker is left running when it returns.
    int run();

private:
    // Several of these functions return false when the run must end with a tool error. The reason is then in
    // `pendingErrorText_`, unless the function has an `error` parameter for it.

    // ========== Messages ==========

    /// Writes `text` to the diagnostics descriptor at once, after what has been written of the report.
    void say(const std::string& text) {
        out_.flush();
        err_.write(text);
        err_.flush();
    }

    /// Ends the run as an error of eco-test's own: prints `message`, kills the workers, finishes the files, and returns
    /// the exit code 1. The report stays unfinished.
    int toolError(const std::string& message) {
        say("eco-test: " + message + "\n");
        killAll();
        finishFiles(1, false);
        return 1;
    }

    // ========== Setup ==========

    /// Creates `config_.resultsDir` if it does not exist, and deletes what it holds if it has an entry `slot-0` or
    /// `summary.json`. Returns false, with the reason in `error`, if it cannot be created, or if it is something other
    /// than an empty directory and has neither entry. It is then left alone. A failure to delete is ignored.
    bool prepareResultsDir(std::string& error);
    /// Starts process `generation` of the worker `index`, which is to do the work in `privateQueue` first. If there is
    /// a `pendingCrash`, the first command in `privateQueue` must be the `labels` command for its test, whose answer
    /// completes the record.
    ///
    /// Returns false, with the reason in `error`, if the process cannot be started. On success the `Worker` of the
    /// earlier generation is destroyed, so references to it become invalid.
    bool startWorker(int index, int generation, std::deque<Command> privateQueue,
                     std::optional<PendingCrash> pendingCrash, std::string& error);
    /// Returns the config line for `w`, without its newline.
    std::string configLine(const Worker& w) const;

    // ========== The loop ==========

    /// Returns whether `key` belongs to the stderr of a current worker.
    bool isErrKey(int key) const;
    /// Takes in data from a worker's pipe, or its end. An event from a pipe of an earlier generation is ignored. A tool
    /// error is reported in `pendingError_`.
    void handleEvent(const WorkerIo::Event& e);
    /// Adds `data` to the diagnostic output of `w`, in memory and in its file, within the limits of both.
    void appendStderr(Worker& w, std::string_view data);
    /// Handles `line`, a whole line from the stdout of `w` without its newline. A line that is not part of the protocol
    /// is added to the diagnostic output. Returns false for a tool error, and also sets `pendingError_`. For a
    /// bad record in the result file it sets `pendingError_` but can return true.
    bool handleLine(Worker& w, std::string_view line);
    /// Handles a `ready` line, of which `rest` is what follows the word. Returns false for a tool error.
    ///
    /// The first one of the run decides which ids are queued and, if there are tests, begins the report. The others
    /// must announce the same.
    bool onReady(Worker& w, std::string_view rest);
    /// Handles a `done` line, of which `rest` is what follows the word: reads the results and gives `w` its next
    /// command. Returns false for a tool error, except that a bad record is only reported in `pendingError_`.
    bool onDone(Worker& w, std::string_view rest);
    /// Handles a `retire` line, of which `rest` is what follows the word: reads the results of a worker that is about
    /// to exit with its command unfinished. Returns false for a tool error, except that a bad record is only reported
    /// in `pendingError_`.
    bool onRetire(Worker& w, std::string_view rest);
    /// Gives `w`, which must be ready and hold no command, its next one: from its private queue, or else a range from
    /// the shared queue. With nothing left, or in a run without tests, it is told to stop. Always returns true.
    bool dispatch(Worker& w);
    /// Sends `c` to `w` and makes it the current command. Always returns true: if the worker has died, that is found
    /// when it is next polled.
    bool sendCommand(Worker& w, const Command& c);
    /// Tells `w` to finish, and closes its stdin.
    void sendStop(Worker& w);
    /// Takes in the results of `w` up to byte `limit` of its result file, opening the file if necessary. `limit` and
    /// `exact` are as for `FrameReader::read`.
    ///
    /// Returns false, with the reason in `error`, if that fails. Without `exact`, a file that cannot be opened counts
    /// as empty. A bad record is reported in `pendingError_` instead.
    bool readFrames(Worker& w, uint64_t limit, bool exact, std::string& error);
    /// Takes in one frame from `w`: adds it to the counts, the store and the report. A result that does not come after
    /// the last one from this process is only counted in `ignoredFrames_`. A PassRun or RangeDone frame that is too
    /// short is ignored. The payload of a Labels frame is only kept, in `Worker::labelsPayload`. Sets `pendingError_`
    /// for a record that cannot be parsed.
    void onFrame(Worker& w, const Frames::Frame& f);
    /// Records that `w` has reported results for the `n` ids from `id` on. `sub` is that of the result if `n` is 1. For
    /// more ids it is taken to be 0.
    void noteProgress(Worker& w, int64_t id, uint64_t n, int32_t sub);
    /// Finds the workers that have ended, takes in what can still be read from their pipes, and deals with each end.
    /// Also kills a worker that has outlived its stdout by `kEofGraceMs`. Returns false for a tool error.
    ///
    /// After an interrupt it returns early, so that ends caused by the interrupt are not taken for crashes.
    bool pollWorkers();
    /// Deals with the end of `w`, which must have been reaped and its output read: closes its files, and starts a
    /// replacement if there is work for one. Returns false for a tool error, and the files of a worker that held a
    /// command may then still be open. `w` may have been destroyed on return.
    bool finishWorkerEnd(Worker& w);
    /// Deals with the end of `w` while it held a command: finds the test to blame, if any, makes its record, and gives
    /// the ids without a result, and the runners after the last one known, to a replacement. Runners of a blamed id
    /// before the blamed one are not run again, even if they have no frame. Returns false for a tool error. `w` may
    /// have been destroyed on return.
    bool handleCrash(Worker& w);
    /// Kills each busy worker for which no change in the slot's count of started ids or in its phase has been seen for
    /// longer than the time limit, if there is one. A worker is exempt while its slot is `Idle` or cannot be read
    /// consistently. The runners of one id can share one such period. The end is dealt with when the worker is next
    /// polled.
    void checkTimeouts();
    /// Counts, stores and reports `pc` as a failed test with the given labels, innermost first.
    void emitCrash(PendingCrash& pc, const std::vector<std::string>& labels);
    /// Returns the labels, innermost first, that `payload`, the JSON of a Labels frame, gives for the runner `sub`. For
    /// a negative or unknown `sub` they are those of the first runner. Returns none if there are none or `payload` is
    /// not in the expected form.
    std::vector<std::string> labelsFromPayload(const std::string& payload, int32_t sub) const;
    /// Returns one label for the test `id`, made without asking a worker: the suite's name and the index for a test of
    /// an indexed suite, and otherwise the id.
    std::vector<std::string> fallbackLabels(int64_t id) const;
    /// Returns whether `id` belongs to an indexed suite, so that it can have several runners.
    bool isIndexed(int64_t id) const { return id >= 0 && static_cast<uint64_t>(id) >= ann_.plain; }
    /// Closes the stdin pipe of `w`, its result file and its `.stderr` file, after noting there how much was dropped.
    /// Closing them again does nothing.
    void closeWorkerFiles(Worker& w);
    /// Kills the workers that are still running, waits for them to end, and closes their pipes and files.
    void killAll();
    /// Returns whether every worker started so far is `Dead`.
    bool allDead() const;
    /// Not defined, and not used.
    bool anyBusyWithWork() const;

    // ========== The end ==========

    /// Ends a run in which every worker is `Dead` and there was no interrupt or tool error: completes the report and
    /// the files, and returns the exit code. Ids that were lost are a tool error, as far as their number shows it.
    int finishRun();
    /// Closes the files of the run and writes `summary.json`, with `exitCode` in it. Then deletes the results directory
    /// if `deleteDir`, and otherwise prints where it is. Failures to write the summary or to delete are ignored.
    void finishFiles(int exitCode, bool deleteDir);
    /// Returns the counts so far in the form a reporter takes.
    RunTotals totals() const;

    const RunConfig& config_;                        ///< Not owned. Must outlive this object.
    const SupervisorOptions& options_;               ///< Not owned. Must outlive this object.
    OutputSink out_;                                 ///< The report.
    OutputSink err_;                                 ///< The supervisor's own messages.
    std::unique_ptr<WorkerIo> io_;
    std::vector<std::unique_ptr<Worker>> workers_;   ///< The latest process of each worker, by its number.
    std::vector<MappedFile> slots_;                  ///< The file `slot-<w>` of each worker.
    std::vector<int> keyOwner_;                      ///< The worker's number for each `WorkerIo` key ever used.
    int nextKey_ = 0;

    // The run
    bool announced_ = false;                         ///< A `ready` line has been accepted, and `ann_` holds it.
    /// The tests are invalid or there are none, so workers are only stopped.
    bool noTests_ = false;
    Announcement ann_;
    IdQueue queue_;
    std::vector<std::pair<uint64_t, uint64_t>> queuedIntervals_;  ///< What `queue_` held at first.
    uint64_t idsQueued_ = 0;
    ResultStore store_;
    bool storeOpen_ = false;
    Counters counters_;
    RunKind kind_ = RunKind::Plain;
    /// Why the tests are invalid. No value if they are valid or not yet announced.
    std::optional<std::string> invalid_;
    bool recordPasses_ = false;                       ///< Passing records go to records.jsonl too.
    /// The "recordAll" of the config line: workers send a record for every pass.
    bool workerRecordAll_ = false;
    std::unique_ptr<Reporter> reporter_;              ///< Null until the first `ready`.
    RunInfo info_;
    int unblamedInARow_ = 0;
    int startupFailuresInARow_ = 0;
    bool firstStartupFailureSaved_ = false;
    std::string firstStartupFailure_;
    /// Frames whose result did not come after the last one from the same process. A correct worker writes none.
    uint64_t ignoredFrames_ = 0;
    uint64_t replacements_ = 0;
    /// The largest `ChildUsage::peakRssKb` of the workers reaped so far, which can be more than any worker's own peak.
    /// Unlike the figure for all children of this process, it leaves out children that are not workers.
    uint64_t workersPeakRssKb_ = 0;
    bool workersPeakKnown_ = false;                   ///< At least one worker's figure was known.
    /// Takes the usage of a reaped worker into account.
    void noteWorkerUsage(const Elm::platform::ChildUsage& usage) {
        if (usage.known) {
            workersPeakKnown_ = true;
            workersPeakRssKb_ = std::max(workersPeakRssKb_, usage.peakRssKb);
        }
    }
    Clock::time_point started_ = Clock::now();
    /// A tool error is to end the loop. `pendingErrorText_` says which.
    bool pendingError_ = false;
    std::string pendingErrorText_;
};

// ========== Setup ==========

bool Supervisor::prepareResultsDir(std::string& error) {
    std::error_code ec;
    const fs::path& dir = config_.resultsDir;
    if (fs::exists(dir, ec)) {
        // The two names are taken as the sign of an earlier run's directory. This protects most other directories from
        // a mistyped path, but not one that happens to have a `summary.json`.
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

    // This erases what an earlier generation wrote. If it died holding a command, `handleCrash` has read it by now.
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
    writeAll(w->child.stdinFd, line);  // A failure is ignored. If the worker has died, polling finds that.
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
        return;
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
            return;
        }
        start = nl + 1;
    }
    w.lineBuffer.erase(0, start);
    if (e.eof) {
        if (!w.lineBuffer.empty()) {
            appendStderr(w, w.lineBuffer + "\n");  // A protocol line ends in a newline, so this is not one.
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
        appendStderr(w, std::string(line) + "\n");  // For example statistics or warnings of the runtime.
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

    announced_ = true;
    ann_ = std::move(a);
    // What the worker has written to stderr so far holds the `Debug.log` output of setting up the tests. Every worker
    // sets them up, and only the first one's output is shown.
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
        // The report is not begun: `finishRun` only ends it. The message below is given for invalid tests too.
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
    // A JVM worker retires after a test has overflowed its stack: that result is written, and the process then exits.
    // The worker stays `Busy`, so that `handleCrash` passes on the rest of the command when the process has ended. With
    // `retired` set, that end does not count towards `kMaxUnblamed`.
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
    writeAll(w.child.stdinFd, c.text() + "\n");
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
                return true;  // It may have died before it created the file.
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
            // A record with neither flag is counted by its status.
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
            // This must give the same text as `label` in the Elm module `Test.Indexed`, which trims the whole label.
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
                w.reaped = true;  // It cannot be waited for, so how it ended is not known.
            } else if (!w.outOpen && Clock::now() - w.outEofAt > std::chrono::milliseconds(kEofGraceMs)) {
                w.supervisorKill = true;
                Elm::platform::killChild(w.child);
            }
        }
        if (!w.reaped) {
            continue;
        }
        // A last `done` line may still be in the pipe. The number of rounds is limited because a process that the
        // worker started can hold the pipe open and go on writing.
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
            return true;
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
    std::string error;
    if (!readFrames(w, UINT64_MAX, false, error)) {
        pendingErrorText_ = "worker " + std::to_string(w.index) + ": " + error;
        return false;
    }
    if (pendingError_) {
        return false;
    }
    const SlotNs::Snapshot snap = SlotNs::SlotView(slots_[static_cast<std::size_t>(w.index)].data()).read(1000);
    const bool inTest = !snap.torn && snap.phase != SlotNs::Phase::Idle && snap.id >= 0;
    bool blamed = inTest && !w.retired;
    std::deque<Command> requeue;
    std::optional<PendingCrash> pending = std::move(w.pendingCrash);  // An earlier crash, still without labels.
    w.pendingCrash.reset();

    if (cmd.kind == Command::Kind::Labels) {
        // The worker ended while it held the `labels` command. That is not a result of the test, which already has one.
        if (pending) {
            emitCrash(*pending, pending->fallbackLabels);
            pending.reset();
        }
        blamed = false;
    } else if (blamed) {
        // A test outside the command, or one that has its result, is not what ended the worker. A `resume` that was
        // still building its test has sub -1 in the slot, and so blames nothing either.
        const auto crashed = std::make_pair(snap.id, snap.sub);
        const bool inCommand = cmd.kind == Command::Kind::Run ? snap.id >= cmd.a && snap.id < cmd.b
                                                              : snap.id == cmd.a && snap.sub >= cmd.b;
        if (!inCommand || (w.cmdLast && crashed <= *w.cmdLast)) {
            blamed = false;
        }
    }

    const bool timedOut = w.timedOutKill;
    if (blamed) {
        // Queue again, in ascending order: the ids before the crashed one that have no frame, the runners after the
        // crashed one, and the ids after it.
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
            // A worker writes the log text of an unfinished test as it exits, so there may be none after a signal.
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
        // A worker builds the test to find its labels, which could crash again if building is what crashed.
        if (snap.phase == SlotNs::Phase::Building) {
            emitCrash(pc, pc.fallbackLabels);
        } else {
            requeue.push_front(Command{Command::Kind::Labels, c, 0});
            pending = std::move(pc);
        }
        unblamedInARow_ = 0;
    } else {
        // Queue again what has no result. The last id with a result may have more runners, so it is resumed.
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
    // The rest of the private queue comes after the command that was taken from it.
    for (Command& c : w.privateQueue) {
        requeue.push_back(c);
    }
    closeWorkerFiles(w);
    if (requeue.empty() && !pending && queue_.remaining() == 0) {
        return true;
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
        // Without a time limit the changes above are still noted, because a crash's duration is measured from them.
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
    // Left out where the system does not give the usage of a child, as on Windows.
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
    // The ids with a result and the ids filtered out must add up to the ids queued. A lost runner of an id that has
    // another result is not noticed.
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
        // One batch may hold a worker's `ready` and what it wrote to stderr before that. Stderr is handled first, so
        // that `onReady` finds that output. The order within each stream is kept.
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
            // The program given to `-e` loads the runner, whose path is its argument, and starts it. A build that is
            // not optimized warns "Compiled in DEV mode" as it loads. That would be shown as a log of setting up the
            // tests, so this one warning is dropped while the runner loads.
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
            // The Elm stack is 256 MiB, where the runtime's default is 1 GiB, so that a test that recurses without end
            // is caught sooner.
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
