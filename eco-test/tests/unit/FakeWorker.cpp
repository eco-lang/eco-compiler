//===- FakeWorker.cpp - eco-test-fake-worker: the worker protocol with no Elm -===//
//
// A worker is a process that eco-test's supervisor starts to run tests. This program is a worker that has no tests and
// no Elm in it. It makes up its results, and it fails, crashes, hangs or floods its pipes when its options say so. With
// it the supervisor can be tested against such workers, and its own cost measured, without an Elm project to compile.
//
// ResultFrames.hpp describes the protocol and its terms (id, sub, runner, plain test, indexed suite, frame), and
// Slot.hpp the slot. The program follows them as far as the supervisor's side needs. Among the differences:
//   - of the config it reads only "report", "recordAll", "results", "log" and "slot". No test is filtered out, and the
//     protocol version is not checked;
//   - every result has the same made-up duration, 1000 ns;
//   - a record never has a "kind", and `retire` is never sent;
//   - without --fixture a pass is never a Record frame, whatever "recordAll" says.
//
// Frames are collected in a buffer and appended to the result file at the end of each command. Log text is written at
// once. A death by --crash-exit or --crash-build writes the buffer out first, as a native worker on a POSIX system
// does in its `atexit` handler. A death by signal loses the frames of the command so far, but not their log text.
//
//   eco-test-fake-worker --count N [options]
//
// What it announces:
//   --count N            The number of ids (default 0).
//   --plain P            The ids [0, P) are plain tests, and [P, N) is one indexed suite, "fake" (default P = N).
//   --kind K             The announced kind: Plain (the default), Only, Skipping or Invalid. Invalid announces 0 ids.
//
// What the tests do. An option about id I applies when I is run by `run` or by `resume`:
//   --fail-every K       Id i fails when i % K == K - 1.
//   --todo-every K       Id i is a todo when i % K == K - 1.
//   --fail-todo I        Id I is both failed and a todo.
//   --multi I:N          Id I has N runners. They all have the same outcome.
//   --logs               Every test that fails or is a todo logs "log of <id>\n".
//   --sleep I:SECONDS    Sleep while running sub 0 of id I.
//   --fixture            Play the 13 results of FixtureResults.hpp, with their labels, outcomes, failure messages and
//                        Debug.log lines. The reporter text of a result is modelled on a real worker's, but can
//                        differ from it. A pass is a Record when "recordAll" is set. --fail-every, --todo-every,
//                        --fail-todo and --logs then have no effect, and --multi repeats a result. The option sets
//                        the count, which a later --count changes. Running an id past the 13 ends the program with an
//                        uncaught exception.
//
// How it dies:
//   --crash-exit I[:S]   Exit with status 1 and a "Debug.todo: ..." message while running id I, at sub S, or at the
//                        first sub that is run if S is not given. A line is logged first.
//   --crash-segv I       Die of SIGSEGV while running sub 0 of id I.
//   --crash-build I      Exit with status 1 and a "Debug.todo: ..." message while building id I, before any of its
//                        runners.
//   --kill-self-at I     Die of SIGKILL before the slot says that id I has been started.
//   --once FILE          The four options above act only while FILE does not exist, and create it when they act. In
//                        workers that run one after another, only the first of them to be reached acts, and only once.
//                        The options below ignore it.
//   --die-idle           Exit with status 4 on every `run` command, before any test.
//   --crash-labels       Exit with status 1 on a `labels` command.
//   --die-before-ready   Exit with status 3 after reading the config, in place of sending `ready`.
//
// What else it writes to its pipes:
//   --setup-log TEXT     Write TEXT to stderr before `ready`.
//   --noise              Write a line that is not a protocol line to stdout before `ready`.
//   --flood BYTES        Before carrying out each command except `stop`, write BYTES to stderr and BYTES of lines that
//                        are not protocol lines to stdout, both rounded up to a multiple of 1024.
//
//===----------------------------------------------------------------------===//

#include "FixtureResults.hpp"
#include "JsonWrite.hpp"
#include "MappedFile.hpp"
#include "ResultFrames.hpp"
#include "Slot.hpp"

#include "json/JsonTape.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace {

namespace Frames = EcoTest::Frames;
namespace Slot = EcoTest::Slot;
using Elm::EcoTest::Fixture::FixtureTest;
using Elm::EcoTest::Fixture::Outcome;
using Elm::EcoTest::Fixture::fixtureTests;

/// The command-line options, which the comment at the top of this file describes.
struct Options {
    uint64_t count = 0;
    std::optional<uint64_t> plain;         ///< Empty when not given: every id is then plain.
    std::string kind = "Plain";
    uint64_t failEvery = 0;                ///< 0 for no such failures.
    uint64_t todoEvery = 0;                ///< 0 for no such todos.
    std::set<int64_t> failTodo;
    std::map<int64_t, uint32_t> multi;     ///< From an id to its number of runners. An id not here has one.
    std::map<int64_t, int32_t> crashExit;  ///< From an id to the sub to crash at, or -1 for any.
    std::set<int64_t> crashSegv;
    std::set<int64_t> crashBuild;
    std::map<int64_t, double> sleeps;      ///< From an id to a number of seconds.
    std::set<int64_t> killSelfAt;
    bool dieIdle = false;
    bool crashLabels = false;
    bool dieBeforeReady = false;
    std::string once;                      ///< Empty when not given.
    bool logs = false;
    std::string setupLog;
    bool noise = false;
    bool fixture = false;
    uint64_t flood = 0;                    ///< In bytes. 0 for no flood.
};

// The program has one thread, and its state is in these globals.

Options gOpt;
/// The config's "report". `main` replaces the initial value, with an empty string if the config has no "report".
std::string gReport = "consoleNoColor";
bool gRecordAll = false;             ///< The config's "recordAll". Only fixture results heed it.
int gResultsFd = -1;
int gLogFd = -1;
uint64_t gResultsBytes = 0;          ///< The bytes given to the result file so far, as `done` reports them.
uint64_t gLogBytes = 0;              ///< The bytes given to the log file so far, as `done` reports them.
std::string gBuffer;                 ///< Frames not yet written. The pending pass run is not among them.
/// The worker's slot, or null if the config names none. It points to a static object in `main`, whose memory is the
/// mapping that `gSlotFile` holds.
Slot::SlotView* gSlot = nullptr;
Elm::EcoTest::MappedFile gSlotFile;

// The pending pass run: consecutive ids that passed at sub 0 and are not in a frame yet. There is none when the count
// is 0.
int64_t gRunFirst = -1;
uint64_t gRunCount = 0;
uint64_t gRunDurNs = 0;

// What the RangeDone frame of the present command will say.
uint64_t gFiltered = 0;              ///< Nothing raises it, because no test is filtered out.
uint64_t gResults = 0;
uint64_t gHistogram[Frames::kHistogramBuckets] = {};

/// Returns whether a crash or kill option that has been reached may act, and creates the --once file if it may.
///
/// Without --once the answer is always yes. A file that cannot be created is not reported, and the option then acts
/// again the next time. The test and the creation are separate steps, so two workers that share a file can both act.
bool onceAllows() {
    if (gOpt.once.empty()) {
        return true;
    }
    if (::access(gOpt.once.c_str(), F_OK) == 0) {
        return false;
    }
    std::ofstream(gOpt.once) << "x\n";
    return true;
}

/// Writes all of `s` to `fd`. At the first error it gives up on the rest, and does not report it.
void writeAllFd(int fd, const std::string& s) {
    std::size_t at = 0;
    while (at < s.size()) {
        const ssize_t n = ::write(fd, s.data() + at, s.size() - at);
        if (n <= 0) {
            return;
        }
        at += static_cast<std::size_t>(n);
    }
}

/// Sends `text` to the supervisor as one protocol line, adding the marker and the newline.
void line(const std::string& text) { writeAllFd(1, std::string(Frames::kLineMarker) + text + "\n"); }

/// Moves the pending pass run, if there is one, into the buffer as a PassRun frame.
void flushPassRun() {
    if (gRunCount == 0) {
        return;
    }
    Frames::Header h;
    h.kind = Frames::FrameKind::PassRun;
    h.id = gRunFirst;
    std::string payload;
    Frames::appendU64(payload, gRunCount);
    Frames::appendU64(payload, gRunDurNs);
    Frames::appendFrame(gBuffer, h, payload);
    gRunFirst = -1;
    gRunCount = 0;
    gRunDurNs = 0;
}

/// Appends everything that is pending to the result file, the pass run included.
///
/// `gResultsBytes` grows by the whole size even if the write failed.
void flushBuffer() {
    flushPassRun();
    writeAllFd(gResultsFd, gBuffer);
    gResultsBytes += gBuffer.size();
    gBuffer.clear();
}

/// Appends `text` to the log file at once. `gLogBytes` grows by the whole size even if the write failed.
void appendLog(const std::string& text) {
    writeAllFd(gLogFd, text);
    gLogBytes += text.size();
}

/// Writes the slot as `SlotView::write` does, or does nothing if the worker has no slot.
void slot(int64_t id, int32_t sub, Slot::Phase phase, uint64_t started = 0, uint64_t logStart = Slot::SlotView::kKeep) {
    if (gSlot) {
        gSlot->write(id, sub, phase, started, logStart);
    }
}

/// Counts one result of `durNs` nanoseconds for the RangeDone frame of the present command.
void countResult(uint64_t durNs) {
    ++gResults;
    ++gHistogram[Frames::histogramBucket(durNs)];
}

/// Returns the record JSON of a made-up result that failed, is a todo, or both.
///
/// `logs` must be empty or one line that ends in a newline and has nothing else to escape in JSON. The reporter text is
/// a short stand-in: a cut-down entry in the format of the config's report for "json", "junit" and "exercism", and the
/// line `FAIL <name>` for any other report. Only the text for "json" tells a todo from a failure.
std::string fakeRecord(int64_t id, int32_t sub, bool failed, bool todo, const std::string& logs) {
    const std::string name = "t" + std::to_string(id) + (sub > 0 ? "." + std::to_string(sub) : "");
    std::string text;
    if (gReport == "json") {
        text = std::string("{\\\"event\\\":\\\"testCompleted\\\",\\\"status\\\":\\\"") + (todo ? "todo" : "fail") +
               "\\\",\\\"labels\\\":[\\\"fake\\\",\\\"" + name + "\\\"]}\\n";
    } else if (gReport == "junit") {
        text = "<testcase classname=\\\"fake\\\" name=\\\"" + name + "\\\"><failure message=\\\"fake\\\"></failure></testcase>";
    } else if (gReport == "exercism") {
        text = "{\\n  \\\"name\\\": \\\"" + name + "\\\",\\n  \\\"status\\\": \\\"fail\\\"\\n}";
    } else {
        text = "FAIL " + name + "\\n";
    }
    std::string logsJson = "[]";
    if (!logs.empty()) {
        logsJson = "[\"" + logs.substr(0, logs.size() - 1) + "\\n\"]";
    }
    return std::string("{\"status\":\"") + (todo ? "todo" : "fail") + "\",\"failed\":" + (failed ? "true" : "false") +
           ",\"todo\":" + (todo ? "true" : "false") + ",\"labels\":[\"" + name +
           "\",\"fake\"],\"durationMs\":0.001,\"failures\":" +
           (failed ? "[{\"given\":null,\"description\":\"fake failure\",\"reason\":{\"Constructor\":\"Custom\"}}]"
                   : "[]") +
           ",\"todos\":" + (todo ? "[\"fake todo\"]" : "[]") + ",\"distributionReports\":[],\"logs\":" + logsJson +
           ",\"text\":\"" + text + "\"}";
}

// ========== The report fixture (--fixture) ==========

/// Returns `text` with four spaces before every line, as the `indent` of the Elm reporters does. A line is what comes
/// before, between or after newlines, so an empty text and an empty last line get the spaces too.
std::string indent4(const std::string& text) {
    std::string out = "    ";
    for (char c : text) {
        out += c;
        if (c == '\n') {
            out += "    ";
        }
    }
    return out;
}

/// Returns `text` escaped for use in a double-quoted XML attribute.
///
/// The characters that are replaced are replaced as the Elm worker's `XmlEncode` module replaces them. Other
/// characters below U+0020, for which that module writes U+FFFD, are left as they are.
std::string xmlAttribute(const std::string& text) {
    std::string out;
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            case '\n': out += "&#10;"; break;
            case '\r': out += "&#13;"; break;
            case '\t': out += "&#9;"; break;
            default: out += c;
        }
    }
    return out;
}

/// Returns the reporter text of fixture test `t` for the config's report, modelled on what the Elm reporters give.
///
/// The result is empty for a pass in the three console reports. A report name that is not known counts as
/// "consoleNoColor". The text for "json" gives every failure the reason "Custom", which is that of `Expect.fail`. The
/// text for "exercism" gives the log of a pass too, where the Elm reporter gives null. The text for "consoleDebug" has
/// no line for the distribution reports.
std::string fixtureText(const FixtureTest& t) {
    const std::vector<std::string>& l = t.labels;
    const std::string& name = l.front();
    std::string text;
    if (gReport == "json") {
        Elm::EcoTest::JsonWriter w(text);
        w.beginObject();
        w.key("event").string("testCompleted");
        w.key("status").string(t.outcome == Outcome::Pass ? "pass" : t.outcome == Outcome::Fail ? "fail" : "todo");
        w.key("labels").beginArray();
        for (std::size_t i = l.size(); i-- > 0;) {
            w.string(l[i]);
        }
        w.end();
        w.key("failures").beginArray();
        if (t.outcome == Outcome::Todo) {
            w.string(t.message);
        } else if (t.outcome == Outcome::Fail) {
            w.beginObject();
            w.key("given");
            if (t.given) {
                w.string(*t.given);
            } else {
                w.null();
            }
            w.key("message").string(t.message);
            w.key("reason").beginObject().key("type").string("Custom").key("data").string(t.message).end();
            w.end();
        }
        w.end();
        w.key("distributionReports").beginArray();
        if (t.outcome != Outcome::Todo) {
            w.beginObject().key("type").string("NoDistribution").key("data").null().end();
        }
        w.end();
        w.key("duration").string("0.001");
        w.end();
        return text + "\n";
    }
    if (gReport == "junit") {
        std::string classname;
        for (std::size_t i = l.size(); i-- > 1;) {
            classname += (classname.empty() ? "" : " > ") + l[i];
        }
        text = "<testcase classname=\"" + xmlAttribute(classname) + "\" name=\"" + xmlAttribute(name) +
               "\" system-out=\"" + xmlAttribute(t.log) + "\" time=\"0.000001\">";
        if (t.outcome != Outcome::Pass) {
            const std::string message = t.outcome == Outcome::Todo ? "TODO: " + t.message
                                        : t.given ? "Given " + *t.given + "\n\n" + t.message
                                                  : t.message;
            text += "\n<failure message=\"" + xmlAttribute(message) + "\"></failure>\n";
        }
        return text + "</testcase>";
    }
    if (gReport == "exercism") {
        std::string testName;
        for (std::size_t i = l.size() - 1; i-- > 0;) {
            testName += (testName.empty() ? "" : " > ") + l[i];
        }
        Elm::EcoTest::JsonWriter w(text, 2);
        w.beginObject();
        w.key("name").string(l.size() > 1 ? testName : "");
        w.key("task_id").null();
        w.key("status").string(t.outcome == Outcome::Pass ? "pass" : "fail");
        w.key("message");
        if (t.outcome == Outcome::Pass) {
            w.null();
        } else if (t.outcome == Outcome::Todo) {
            w.string(t.message);
        } else {
            w.string((t.given ? "\nGiven " + *t.given + "\n" : std::string()) + "\n" + indent4(t.message) + "\n\n");
        }
        w.key("output");
        if (t.log.empty()) {
            w.null();
        } else {
            w.string(t.log);
        }
        w.key("test_code").null();
        w.end();
        return text;
    }
    if (t.outcome == Outcome::Pass) {
        return "";
    }
    if (gReport == "consoleDebug") {
        for (std::size_t i = l.size(); i-- > 1;) {
            text += "| " + l[i] + "\n";
        }
        text += "X " + name + "\n\n    with todos: [" +
                (t.outcome == Outcome::Todo ? "\"" + t.message + "\"" : std::string()) + "]\n    with failures: [" +
                (t.outcome == Outcome::Fail ? "{ description = " + t.message + " }" : std::string()) +
                "]\n    with debug logs:\n    \n" + indent4(t.log) + "\n";
        return "\n" + text;
    }
    const bool color = gReport == "consoleColor";
    if (t.outcome == Outcome::Todo) {
        std::string path;
        for (std::size_t i = l.size(); i-- > 0;) {
            path += l[i] + " → ";
        }
        return "◦ " + path + "TODO: " + t.message + "\n";
    }
    for (std::size_t i = l.size(); i-- > 1;) {
        text += (color ? "\x1b[2m↓ " + l[i] + "\n\x1b[22m" : "↓ " + l[i] + "\n");
    }
    text += color ? "\x1b[31m✗ " + name + "\n\x1b[39m" : "✗ " + name + "\n";
    if (t.given) {
        text += "\nGiven " + *t.given + "\n";
    }
    text += "\n" + indent4(t.message) + "\n\n";
    if (!t.log.empty()) {
        text += "    with debug logs:\n    \n" + t.log + "\n";
    }
    return text;
}

/// Returns the record JSON of fixture test `t`, with its reporter text, or null in place of a text that is empty.
///
/// All of a test's log text is one entry of "logs". The distribution reports are left empty.
std::string fixtureRecord(const FixtureTest& t) {
    std::string out;
    Elm::EcoTest::JsonWriter w(out);
    w.beginObject();
    w.key("status").string(t.outcome == Outcome::Pass ? "pass" : t.outcome == Outcome::Fail ? "fail" : "todo");
    w.key("failed").boolean(t.outcome == Outcome::Fail);
    w.key("todo").boolean(t.outcome == Outcome::Todo);
    w.key("labels").beginArray();
    for (const std::string& label : t.labels) {
        w.string(label);
    }
    w.end();
    w.key("durationMs").raw("0.001");
    w.key("failures").beginArray();
    if (t.outcome == Outcome::Fail) {
        w.beginObject();
        w.key("given");
        if (t.given) {
            w.string(*t.given);
        } else {
            w.null();
        }
        w.key("description").string(t.message);
        w.key("reason").beginObject().key("Constructor").string("Custom").end();
        w.end();
    }
    w.end();
    w.key("todos").beginArray();
    if (t.outcome == Outcome::Todo) {
        w.string(t.message);
    }
    w.end();
    w.key("distributionReports").beginArray().end();
    w.key("logs").beginArray();
    if (!t.log.empty()) {
        w.string(t.log);
    }
    w.end();
    const std::string text = fixtureText(t);
    w.key("text");
    if (text.empty()) {
        w.null();
    } else {
        w.string(text);
    }
    w.end();
    return out;
}

/// Ends the process as `Debug.todo` with `message` ends a native worker on a POSIX system: what is pending goes to
/// the result file, the message to stderr, and the exit status is 1. The command gets no RangeDone frame and no `done`.
[[noreturn]] void crashExit(const std::string& message) {
    flushBuffer();
    std::fprintf(stderr, "Debug.todo: %s\n", message.c_str());
    // A native runtime built with statistics announces them on stderr as it exits, after the message. It prints the
    // figures themselves on stdout, and here they are on stderr too.
    std::fprintf(stderr, "\n[gc-stats] normal exit — printing GC statistics\n\n=== GC Statistics ===\n  minor: 0\n");
    std::fflush(stderr);
    std::_Exit(1);
}

/// Ends the process by the default action of `sig`, writing nothing out. Should the signal not end it, it exits with
/// status 128 + `sig`.
[[noreturn]] void dieOfSignal(int sig) {
    std::signal(sig, SIG_DFL);
    std::raise(sig);
    std::_Exit(128 + sig);
}

/// Adds a passing result to what is pending: to a pass run if `sub` is 0, and otherwise as a Pass frame.
///
/// At sub 0 the pending run is extended if `id` is the next id after it. If not, that run becomes a frame and a new one
/// begins.
void emitPass(int64_t id, uint32_t sub, uint64_t durNs) {
    if (sub == 0 && gRunCount > 0 && gRunFirst + static_cast<int64_t>(gRunCount) == id) {
        ++gRunCount;
        gRunDurNs += durNs;
    } else if (sub == 0) {
        flushPassRun();
        gRunFirst = id;
        gRunCount = 1;
        gRunDurNs = durNs;
    } else {
        flushPassRun();
        Frames::Header h;
        h.kind = Frames::FrameKind::Pass;
        h.id = id;
        h.sub = sub;
        h.durationNs = durNs;
        Frames::appendFrame(gBuffer, h, "");
    }
}

/// Adds a Record frame to the buffer, with `record` as its JSON.
///
/// `logStart` and `logBytes` say where in the log file the result's text is.
void emitRecord(int64_t id, uint32_t sub, uint64_t durNs, uint64_t logStart, uint64_t logBytes,
                const std::string& record) {
    flushPassRun();
    Frames::Header h;
    h.kind = Frames::FrameKind::Record;
    h.id = id;
    h.sub = sub;
    h.durationNs = durNs;
    h.logOffset = logStart;
    h.logBytes = logBytes;
    Frames::appendFrame(gBuffer, h, record);
}

/// Runs runner `sub` of `id`: crashes or sleeps if an option asks for it here, then makes up a result and adds it to
/// what is pending.
///
/// The slot goes through the phases Running, Reporting and Idle. A crash or a sleep happens in Running. `subs` is not
/// used.
void runOne(int64_t id, uint32_t sub, uint32_t subs) {
    const uint64_t logStart = gLogBytes;
    slot(id, static_cast<int32_t>(sub), Slot::Phase::Running, 0, logStart);
    auto crashSub = gOpt.crashExit.find(id);
    if (crashSub != gOpt.crashExit.end() && (crashSub->second < 0 || crashSub->second == static_cast<int32_t>(sub)) &&
        onceAllows()) {
        appendLog("before the crash of " + std::to_string(id) + "\n");
        crashExit("fake crash in " + std::to_string(id));
    }
    if (gOpt.crashSegv.count(id) && sub == 0 && onceAllows()) {
        dieOfSignal(SIGSEGV);
    }
    if (auto s = gOpt.sleeps.find(id); s != gOpt.sleeps.end() && sub == 0) {
        std::this_thread::sleep_for(std::chrono::duration<double>(s->second));
    }
    const bool failed = (gOpt.failEvery && id % static_cast<int64_t>(gOpt.failEvery) ==
                                               static_cast<int64_t>(gOpt.failEvery) - 1) ||
                        gOpt.failTodo.count(id);
    const bool todo = (gOpt.todoEvery && id % static_cast<int64_t>(gOpt.todoEvery) ==
                                             static_cast<int64_t>(gOpt.todoEvery) - 1) ||
                      gOpt.failTodo.count(id);
    const uint64_t durNs = 1000;
    if (gOpt.fixture) {
        const FixtureTest& t = fixtureTests().at(static_cast<std::size_t>(id));
        if (!t.log.empty()) {
            appendLog(t.log);
        }
        slot(id, static_cast<int32_t>(sub), Slot::Phase::Reporting);
        countResult(durNs);
        if (t.outcome == Outcome::Pass && !gRecordAll) {
            emitPass(id, sub, durNs);
        } else {
            emitRecord(id, sub, durNs, logStart, t.log.size(), fixtureRecord(t));
        }
        slot(-1, -1, Slot::Phase::Idle);
        return;
    }
    std::string logs;
    if ((failed || todo) && gOpt.logs) {
        logs = "log of " + std::to_string(id) + "\n";
        appendLog(logs);
    }
    slot(id, static_cast<int32_t>(sub), Slot::Phase::Reporting);
    countResult(durNs);
    if (!failed && !todo) {
        emitPass(id, sub, durNs);
    } else {
        emitRecord(id, sub, durNs, logStart, logs.size(),
                   fakeRecord(id, static_cast<int32_t>(sub), failed, todo, logs));
    }
    (void)subs;
    slot(-1, -1, Slot::Phase::Idle);
}

/// Runs the runners of `id` from `fromSub` on, or none if the id has no such runner. The slot is idle afterwards.
///
/// --kill-self-at acts before the slot is written, so the slot then does not name `id`. --crash-build acts in the phase
/// Building.
void runId(int64_t id, uint32_t fromSub) {
    if (gOpt.killSelfAt.count(id) && onceAllows()) {
        dieOfSignal(SIGKILL);
    }
    slot(id, -1, Slot::Phase::Building, 1);
    if (gOpt.crashBuild.count(id) && onceAllows()) {
        crashExit("cannot build " + std::to_string(id));
    }
    const uint32_t subs = gOpt.multi.count(id) ? gOpt.multi[id] : 1;
    for (uint32_t s = fromSub; s < subs; ++s) {
        runOne(id, s, subs);
    }
    if (fromSub >= subs) {
        slot(-1, -1, Slot::Phase::Idle);
    }
}

/// Adds the RangeDone frame of a command to the buffer and sets the counts back to 0 for the next one.
///
/// `end` is the number that the command's `done` line will give.
void rangeDone(int64_t end) {
    flushPassRun();
    Frames::Header h;
    h.kind = Frames::FrameKind::RangeDone;
    h.id = end;
    std::string payload;
    Frames::appendU64(payload, gFiltered);
    Frames::appendU64(payload, gResults);
    for (uint64_t v : gHistogram) {
        Frames::appendU64(payload, v);
    }
    Frames::appendFrame(gBuffer, h, payload);
    gFiltered = 0;
    gResults = 0;
    std::memset(gHistogram, 0, sizeof gHistogram);
}

/// Reads the command line into `gOpt`. Returns false, after a message on stderr, at the first unknown option.
///
/// An option that lacks its value ends the program with status 2. A number that cannot be read, including one missing
/// after the colon of --multi or --sleep, throws an exception of the standard conversion functions.
bool parseArgs(int argc, char** argv) {
    // Splits "ID:REST". `rest` is empty if there is no colon.
    auto pair = [](const std::string& v, int64_t& a, std::string& rest) {
        const std::size_t c = v.find(':');
        a = std::stoll(v.substr(0, c));
        rest = c == std::string::npos ? "" : v.substr(c + 1);
    };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "eco-test-fake-worker: %s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        int64_t id;
        std::string rest;
        if (a == "--count") {
            gOpt.count = std::stoull(next());
        } else if (a == "--plain") {
            gOpt.plain = std::stoull(next());
        } else if (a == "--kind") {
            gOpt.kind = next();
        } else if (a == "--fail-every") {
            gOpt.failEvery = std::stoull(next());
        } else if (a == "--todo-every") {
            gOpt.todoEvery = std::stoull(next());
        } else if (a == "--fail-todo") {
            gOpt.failTodo.insert(std::stoll(next()));
        } else if (a == "--multi") {
            pair(next(), id, rest);
            gOpt.multi[id] = static_cast<uint32_t>(std::stoul(rest));
        } else if (a == "--crash-exit") {
            pair(next(), id, rest);
            gOpt.crashExit[id] = rest.empty() ? -1 : std::stoi(rest);
        } else if (a == "--crash-segv") {
            gOpt.crashSegv.insert(std::stoll(next()));
        } else if (a == "--crash-build") {
            gOpt.crashBuild.insert(std::stoll(next()));
        } else if (a == "--sleep") {
            pair(next(), id, rest);
            gOpt.sleeps[id] = std::stod(rest);
        } else if (a == "--kill-self-at") {
            gOpt.killSelfAt.insert(std::stoll(next()));
        } else if (a == "--die-idle") {
            gOpt.dieIdle = true;
        } else if (a == "--crash-labels") {
            gOpt.crashLabels = true;
        } else if (a == "--die-before-ready") {
            gOpt.dieBeforeReady = true;
        } else if (a == "--once") {
            gOpt.once = next();
        } else if (a == "--logs") {
            gOpt.logs = true;
        } else if (a == "--setup-log") {
            gOpt.setupLog = next();
        } else if (a == "--noise") {
            gOpt.noise = true;
        } else if (a == "--flood") {
            gOpt.flood = std::stoull(next());
        } else if (a == "--fixture") {
            gOpt.fixture = true;
            gOpt.count = fixtureTests().size();
        } else {
            std::fprintf(stderr, "eco-test-fake-worker: unknown option %s\n", a.c_str());
            return false;
        }
    }
    return true;
}

} // namespace

/// Reads the config from the first line of stdin, announces the tests, and carries out commands until `stop` or the end
/// of stdin.
///
/// Returns 0 then, and also if stdin is empty. Returns 2, after a message on stderr, for an unknown option, a config
/// that is not JSON, a file or slot that cannot be opened, or a bad command. The deaths that the options ask for have
/// the statuses given at the top of this file.
int main(int argc, char** argv) {
    if (!parseArgs(argc, argv)) {
        return 2;
    }
    std::string config;
    if (!std::getline(std::cin, config)) {
        return 0;
    }
    Elm::JsonTape::Document doc;
    std::string error;
    if (!doc.parse(config.data(), config.size(), error)) {
        std::fprintf(stderr, "eco-test-fake-worker: bad config: %s\n", error.c_str());
        return 2;
    }
    // Returns the text of the config's member `name`, or an empty string if it is absent or not a string.
    auto text = [&](const char* name) {
        const uint32_t i = doc.member(doc.root(), name);
        return i == Elm::JsonTape::kNone ? std::string() : doc.at(i).text;
    };
    gReport = text("report");
    if (const uint32_t r = doc.member(doc.root(), "recordAll"); r != Elm::JsonTape::kNone) {
        gRecordAll = doc.at(r).boolean;
    }
    gResultsFd = ::open(text("results").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    gLogFd = ::open(text("log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (gResultsFd < 0 || gLogFd < 0) {
        std::fprintf(stderr, "eco-test-fake-worker: cannot open its files\n");
        return 2;
    }
    if (!text("slot").empty()) {
        if (!gSlotFile.openExisting(text("slot"), Slot::kFileBytes, error)) {
            std::fprintf(stderr, "eco-test-fake-worker: %s\n", error.c_str());
            return 2;
        }
        static Slot::SlotView view(gSlotFile.data());
        gSlot = &view;
    }
    if (!gOpt.setupLog.empty()) {
        std::fprintf(stderr, "%s", gOpt.setupLog.c_str());
        std::fflush(stderr);
    }
    if (gOpt.noise) {
        writeAllFd(1, "[gc-stats] a line that is not a protocol line\n");
    }
    if (gOpt.dieBeforeReady) {
        std::fprintf(stderr, "eco-test-fake-worker: cannot start (as asked)\n");
        return 3;
    }

    {
        const uint64_t plain = gOpt.plain ? *gOpt.plain : gOpt.count;
        std::string table = "{\"kind\":\"" + gOpt.kind + "\",\"plain\":" + std::to_string(plain) + ",\"suites\":[";
        if (gOpt.count > plain) {
            table += "{\"name\":\"fake\",\"first\":" + std::to_string(plain) +
                     ",\"size\":" + std::to_string(gOpt.count - plain) + ",\"queued\":" +
                     (gOpt.kind == "Only" ? "false" : "true") + "}";
        }
        table += "]";
        if (gOpt.kind == "Invalid") {
            table += ",\"error\":\"fake invalid run\"";
        }
        table += "}";
        line("ready " + std::to_string(gOpt.kind == "Invalid" ? 0 : gOpt.count) + " " + table);
    }

    std::string cmd;
    while (std::getline(std::cin, cmd)) {
        if (cmd == "stop") {
            break;
        }
        char verb[16] = {};
        long long a = 0;
        long long b = 0;
        const int n = std::sscanf(cmd.c_str(), "%15s %lld %lld", verb, &a, &b);
        const std::string v = verb;
        if (gOpt.flood > 0) {
            const std::string chunk(1023, 'x');
            for (uint64_t written = 0; written < gOpt.flood; written += 1024) {
                writeAllFd(2, chunk + "\n");
                writeAllFd(1, "noise " + chunk.substr(6) + "\n");
            }
        }
        if (v == "run" && n == 3) {
            if (gOpt.dieIdle) {
                std::fprintf(stderr, "eco-test-fake-worker: dying between tests (as asked)\n");
                std::_Exit(4);
            }
            for (long long id = a; id < b; ++id) {
                runId(id, 0);
            }
            rangeDone(b);
            flushBuffer();
            line("done " + std::to_string(b) + " " + std::to_string(gResultsBytes) + " " + std::to_string(gLogBytes));
        } else if (v == "resume" && n == 3) {
            runId(a, static_cast<uint32_t>(b));
            rangeDone(a + 1);
            flushBuffer();
            line("done " + std::to_string(a + 1) + " " + std::to_string(gResultsBytes) + " " +
                 std::to_string(gLogBytes));
        } else if (v == "labels" && n >= 2) {
            if (gOpt.crashLabels) {
                std::fprintf(stderr, "eco-test-fake-worker: crashing on labels (as asked)\n");
                std::_Exit(1);
            }
            const uint32_t subs = gOpt.multi.count(a) ? gOpt.multi[a] : 1;
            std::string json = "[";
            if (gOpt.fixture) {
                Elm::EcoTest::JsonWriter w(json);
                w.beginArray();
                for (const std::string& label : fixtureTests().at(static_cast<std::size_t>(a)).labels) {
                    w.string(label);
                }
                w.end();
            } else {
                for (uint32_t s = 0; s < subs; ++s) {
                    json += std::string(s ? "," : "") + "[\"t" + std::to_string(a) +
                            (s > 0 ? "." + std::to_string(s) : "") + "\",\"fake\"]";
                }
            }
            json += "]";
            Frames::Header h;
            h.kind = Frames::FrameKind::Labels;
            h.id = a;
            Frames::appendFrame(gBuffer, h, json);
            flushBuffer();
            line("done " + std::to_string(a) + " " + std::to_string(gResultsBytes) + " " + std::to_string(gLogBytes));
        } else {
            std::fprintf(stderr, "eco-test-fake-worker: bad command %s\n", cmd.c_str());
            return 2;
        }
    }
    flushBuffer();
    return 0;
}
