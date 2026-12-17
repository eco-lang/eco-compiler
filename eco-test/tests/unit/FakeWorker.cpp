//===- FakeWorker.cpp - eco-test-fake-worker: the worker protocol with no Elm -===//
//
// A tiny worker that speaks the eco-test worker protocol (ResultFrames.hpp, Slot.hpp) without any Elm, so that the
// supervisor can be tested, and measured at 10^8 tests, on its own
// (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md, step 7):
//
//   eco-test-fake-worker --count N [options]
//
//   --count N            the number of ids (default 0)
//   --plain P            ids [0, P) are plain; [P, N) is one indexed suite "fake" (default P = N)
//   --kind K             the announced kind: Plain (default), Only, Skipping, Invalid
//   --fail-every K       id i fails when i % K == K - 1
//   --todo-every K       id i is a todo when i % K == K - 1
//   --fail-todo I        id I is both failed and todo
//   --multi I:N          id I has N runners (subs)
//   --crash-exit I[:S]   exit 1 ("Debug.todo: ...") while running id I (sub S), after the atexit-style flush
//   --crash-segv I       die of SIGSEGV while running id I, losing the unflushed frames
//   --crash-build I      exit 1 while building id I
//   --sleep I:SECONDS    sleep while running id I
//   --kill-self-at I     SIGKILL itself between tests, before id I, losing the unflushed frames (once: see --once)
//   --die-idle           exit 4 on every `run` command before running anything (slot idle)
//   --crash-labels       exit 1 on a `labels` command
//   --die-before-ready   exit 3 before `ready`
//   --once FILE          the crash and kill options act only while FILE does not exist (they create it)
//   --logs               every failing test logs "log of <id>\n"
//   --setup-log TEXT     write TEXT to stderr before `ready` (the setup logs)
//   --noise              write a line that is not a protocol line to stdout before `ready`
//   --flood BYTES        write BYTES to stderr and BYTES of non-protocol lines to stdout on every command, before
//                        running it (a worker that fills its pipes)
//   --replay DIR         replay a recorded worker: DIR/ready.txt (`<count> <table json>`), DIR/worker.results and
//                        DIR/worker.log; ids with no recorded frame pass
//
// It writes the result frames into a buffer and appends them to its result file at the end of each command, as the
// native kernel does; "crash" options that exit through std::exit flush first (the kernel's atexit flush), signals
// do not.
//
//===----------------------------------------------------------------------===//

#include "MappedFile.hpp"
#include <optional>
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
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace {

namespace Frames = EcoTest::Frames;
namespace Slot = EcoTest::Slot;

/**
 * The command-line options.
 */
struct Options {
    uint64_t count = 0;
    std::optional<uint64_t> plain;
    std::string kind = "Plain";
    uint64_t failEvery = 0;
    uint64_t todoEvery = 0;
    std::set<int64_t> failTodo;
    std::map<int64_t, uint32_t> multi;
    std::map<int64_t, int32_t> crashExit;  // id -> sub (-1: any)
    std::set<int64_t> crashSegv;
    std::set<int64_t> crashBuild;
    std::map<int64_t, double> sleeps;
    std::set<int64_t> killSelfAt;
    bool dieIdle = false;
    bool crashLabels = false;
    bool dieBeforeReady = false;
    std::string once;
    bool logs = false;
    std::string setupLog;
    bool noise = false;
    std::string replay;
    uint64_t flood = 0;
};

Options gOpt;
std::string gReport = "consoleNoColor";
int gResultsFd = -1;
int gLogFd = -1;
uint64_t gResultsBytes = 0;
uint64_t gLogBytes = 0;
std::string gBuffer;                 // Frames not yet written.
Slot::SlotView* gSlot = nullptr;
Elm::EcoTest::MappedFile gSlotFile;
// The pending pass run.
int64_t gRunFirst = -1;
uint64_t gRunCount = 0;
uint64_t gRunDurNs = 0;
// The command's RangeDone data.
uint64_t gFiltered = 0;
uint64_t gResults = 0;
uint64_t gHistogram[Frames::kHistogramBuckets] = {};
// Replay.
std::map<int64_t, std::vector<std::pair<Frames::Header, std::string>>> gRecorded;
std::string gRecordedLog;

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

void line(const std::string& text) { writeAllFd(1, std::string(Frames::kLineMarker) + text + "\n"); }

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

void flushBuffer() {
    flushPassRun();
    writeAllFd(gResultsFd, gBuffer);
    gResultsBytes += gBuffer.size();
    gBuffer.clear();
}

void appendLog(const std::string& text) {
    writeAllFd(gLogFd, text);
    gLogBytes += text.size();
}

void slot(int64_t id, int32_t sub, Slot::Phase phase, uint64_t started = 0, uint64_t logStart = Slot::SlotView::kKeep) {
    if (gSlot) {
        gSlot->write(id, sub, phase, started, logStart);
    }
}

void countResult(uint64_t durNs) {
    ++gResults;
    ++gHistogram[Frames::histogramBucket(durNs)];
}

// The record JSON of a fake failing or todo test, with a minimal per-reporter text.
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

// Ends the process as a native `Debug.todo` does: the atexit flush, then exit 1.
[[noreturn]] void crashExit(const std::string& message) {
    flushBuffer();
    std::fprintf(stderr, "Debug.todo: %s\n", message.c_str());
    // A native runtime built with statistics reports them as it exits, after the message.
    std::fprintf(stderr, "\n[gc-stats] normal exit — printing GC statistics\n\n=== GC Statistics ===\n  minor: 0\n");
    std::fflush(stderr);
    std::_Exit(1);
}

[[noreturn]] void dieOfSignal(int sig) {
    std::signal(sig, SIG_DFL);
    std::raise(sig);
    std::_Exit(128 + sig);
}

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
    std::string logs;
    if ((failed || todo) && gOpt.logs) {
        logs = "log of " + std::to_string(id) + "\n";
        appendLog(logs);
    }
    slot(id, static_cast<int32_t>(sub), Slot::Phase::Reporting);
    const uint64_t durNs = 1000;
    countResult(durNs);
    if (!failed && !todo) {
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
    } else {
        flushPassRun();
        Frames::Header h;
        h.kind = Frames::FrameKind::Record;
        h.id = id;
        h.sub = sub;
        h.durationNs = durNs;
        h.logOffset = logStart;
        h.logBytes = logs.size();
        Frames::appendFrame(gBuffer, h, fakeRecord(id, static_cast<int32_t>(sub), failed, todo, logs));
    }
    (void)subs;
    slot(-1, -1, Slot::Phase::Idle);
}

void replayOne(int64_t id) {
    auto it = gRecorded.find(id);
    if (it == gRecorded.end()) {
        runOne(id, 0, 1);
        return;
    }
    for (const auto& [header, payload] : it->second) {
        slot(id, static_cast<int32_t>(header.sub), Slot::Phase::Running, 0, gLogBytes);
        flushPassRun();
        Frames::Header h = header;
        if (h.logBytes > 0) {
            const std::string logs = gRecordedLog.substr(h.logOffset, h.logBytes);
            h.logOffset = gLogBytes;
            appendLog(logs);
        }
        countResult(h.durationNs);
        if (h.kind == Frames::FrameKind::PassRun) {
            // A recorded pass (sub 0): keep it a one-id PassRun.
            Frames::appendFrame(gBuffer, h, payload);
        } else {
            Frames::appendFrame(gBuffer, h, payload);
        }
        slot(-1, -1, Slot::Phase::Idle);
    }
}

void runId(int64_t id, uint32_t fromSub) {
    if (gOpt.killSelfAt.count(id) && onceAllows()) {
        dieOfSignal(SIGKILL);
    }
    slot(id, -1, Slot::Phase::Building, 1);
    if (gOpt.crashBuild.count(id) && onceAllows()) {
        crashExit("cannot build " + std::to_string(id));
    }
    if (!gOpt.replay.empty()) {
        replayOne(id);
        return;
    }
    const uint32_t subs = gOpt.multi.count(id) ? gOpt.multi[id] : 1;
    for (uint32_t s = fromSub; s < subs; ++s) {
        runOne(id, s, subs);
    }
    if (fromSub >= subs) {
        slot(-1, -1, Slot::Phase::Idle);
    }
}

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

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool parseArgs(int argc, char** argv) {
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
        } else if (a == "--replay") {
            gOpt.replay = next();
        } else {
            std::fprintf(stderr, "eco-test-fake-worker: unknown option %s\n", a.c_str());
            return false;
        }
    }
    return true;
}

} // namespace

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
    auto text = [&](const char* name) {
        const uint32_t i = doc.member(doc.root(), name);
        return i == Elm::JsonTape::kNone ? std::string() : doc.at(i).text;
    };
    gReport = text("report");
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

    if (!gOpt.replay.empty()) {
        std::string ready = readFile(gOpt.replay + "/ready.txt");
        while (!ready.empty() && (ready.back() == '\n' || ready.back() == '\r')) {
            ready.pop_back();
        }
        const std::string recorded = readFile(gOpt.replay + "/worker.results");
        gRecordedLog = readFile(gOpt.replay + "/worker.log");
        std::size_t consumed = 0;
        for (const Frames::Frame& f : Frames::decodeFrames(recorded, consumed)) {
            if (f.header.kind == Frames::FrameKind::Record || f.header.kind == Frames::FrameKind::Pass) {
                gRecorded[f.header.id].emplace_back(f.header, std::string(f.payload));
            } else if (f.header.kind == Frames::FrameKind::PassRun) {
                // Split a recorded pass run into one-id runs.
                uint64_t n = Frames::getU64(reinterpret_cast<const unsigned char*>(f.payload.data()));
                for (uint64_t k = 0; k < n; ++k) {
                    Frames::Header h = f.header;
                    h.id = f.header.id + static_cast<int64_t>(k);
                    std::string payload;
                    Frames::appendU64(payload, 1);
                    Frames::appendU64(payload, 0);
                    gRecorded[h.id].emplace_back(h, payload);
                }
            }
        }
        line("ready " + ready);
    } else {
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
            for (uint32_t s = 0; s < subs; ++s) {
                json += std::string(s ? "," : "") + "[\"t" + std::to_string(a) + (s > 0 ? "." + std::to_string(s) : "") +
                        "\",\"fake\"]";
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
