//===- SupervisorTest.cpp - The supervisor against eco-test-fake-worker -------===//
//
// The supervisor (Supervisor.hpp) has to give each test one result even when workers crash, hang or are killed. A fault
// there loses results, counts them twice or hangs the run, and ordinary test projects, whose workers live, would seldom
// show it. Many of these tests make workers die on purpose.
//
// Most cases call `runFake`, which runs the supervisor in this process, through `runSupervisorWith`. Its workers are
// processes of eco-test-fake-worker (FakeWorker.cpp), a program without Elm that speaks the worker protocol and passes,
// fails, crashes or hangs as its arguments say. Its tests have ids from 0 and, unless noted, the labels `t<id>` inside
// `fake`. They are plain tests, except that `--plain P` puts the ids from P on into one indexed suite. An id of that
// suite can have several runners, numbered by a "sub". A crash is "blamed" if the supervisor puts it down to a test,
// which then fails.
//
// Two of the last cases use the report fixture: the 13 tests of tests/unit/fixture with the results listed in
// FixtureResults.hpp, which the fake worker plays back. ReportCheck.hpp reads the reports.
//
// What the cases check, in order:
//
//   - a run of 10^6 passing tests: the counts, the bitmap, and a bound on the memory used;
//   - failing tests, with both ways of reading the workers' pipes; a result that is both failed and todo;
//   - a crash with exit code 1, with a signal, between tests, while a test is built, in one runner of several, and
//     while the supervisor asks for labels;
//   - a test that hangs, with a time limit;
//   - workers that die before they are ready, or on every command: the run stops with exit code 1;
//   - an invalid run and an empty one;
//   - what workers write outside the protocol, and in large amounts;
//   - a run restricted by `Test.only`, and one restricted by `RunConfig::onlyIds`;
//   - an interrupt;
//   - several runs in one process, and which results directories are reused, refused or deleted;
//   - the fixture in each of the six report formats, without and with a crash and a timeout;
//   - 10^8 tests, only if the environment variable `ECO_TEST_SCALE` is 1.
//
// Some cases compare parts of messages, so a change of wording can fail them. Several depend on time: the interrupt
// comes after a fixed delay, and three cases have a limit on the run's duration.
//
// Among what is not tested: the command that `workerCommand` builds, and real test runners; workers that announce
// different tests, send malformed lines or retire; a run with `Test.skip`; `-v`; SIGTERM; and Windows.
//
//===----------------------------------------------------------------------===//

#include "FixtureResults.hpp"
#include "ReportCheck.hpp"
#include "Supervisor.hpp"
#include "TestSupport.hpp"
#include "UnitTest.hpp"

#include "json/JsonTape.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <filesystem>
#include <functional>
#include <map>
#include <thread>

#include <sys/wait.h>

using namespace Elm::EcoTest;
using namespace Elm::EcoTest::TestSupport;
using namespace Elm::EcoTest::ReportCheck;
namespace fs = std::filesystem;

namespace {

/// What one run of the supervisor left behind.
///
/// `records` and `bitsSet` read files of the results directory each time they are called, so they need it to exist
/// still.
struct FakeRun {
    int code = -1;         ///< The exit code.
    std::string out;       ///< The report.
    std::string err;       ///< The supervisor's own messages.
    fs::path results;      ///< The results directory, which the run may have deleted.
    Elm::JsonTape::Document summary;  ///< `summary.json`. Without nodes if it is missing or does not parse.
    double seconds = 0;    ///< The wall-clock time of the run.

    /// Returns the integer member `name` of `summary.json`, or -1 if there is no summary or no such member.
    long long count(const char* name) const {
        if (summary.nodes.empty()) {
            return -1;
        }
        const uint32_t i = summary.member(summary.root(), name);
        return i == Elm::JsonTape::kNone ? -1 : summary.at(i).integer;
    }

    /// Returns the lines of `records.jsonl`, without their newlines, or none if it cannot be read. The file must be
    /// empty or end with a newline: on an unterminated last line this does not return.
    std::vector<std::string> records() const {
        std::vector<std::string> lines;
        const std::string text = readFile(results / "records.jsonl");
        std::size_t at = 0;
        while (at < text.size()) {
            const std::size_t nl = text.find('\n', at);
            lines.push_back(text.substr(at, nl - at));
            at = nl + 1;
        }
        return lines;
    }

    /// Returns the number of bits set in `bitmap.bin`, which has one bit for each id, set once the id has a result. A
    /// file that cannot be read counts as 0.
    uint64_t bitsSet() const {
        const std::string bits = readFile(results / "bitmap.bin");
        uint64_t n = 0;
        for (unsigned char c : bits) {
            n += static_cast<uint64_t>(std::popcount(static_cast<unsigned>(c)));
        }
        return n;
    }
};

/// Runs the supervisor with fake workers that are started with the arguments `args`, and returns what the run left.
///
/// The defaults are 2 workers, seed 1, the console report without colour, and results kept in `results` under `dir`.
/// `tweak`, if given, is called once before the run and can change them. It should leave `outFd` and `errFd` alone,
/// which are set after it. The output of the run goes through files in `dir`, which a later run in the same `dir`
/// overwrites.
FakeRun runFake(const TempDir& dir, const std::vector<std::string>& args,
                const std::function<void(RunConfig&, SupervisorOptions&)>& tweak = {}) {
    RunConfig config;
    config.generatedRoot = dir.path();
    config.runner = ECO_TEST_FAKE_WORKER;
    config.resultsDir = dir.path() / "results";
    config.workers = 2;
    config.seed = 1;
    config.report = RunConfig::Report::ConsoleNoColor;
    config.keepResults = true;
    SupervisorOptions options;
    Elm::platform::SpawnSpec spec;
    spec.program = ECO_TEST_FAKE_WORKER;
    spec.args = args;
    spec.shellKind = Elm::platform::kShellNone;
    spec.inheritCwd = false;
    spec.cwd = dir.path().string();
    options.workerSpec = spec;
    if (tweak) {
        tweak(config, options);
    }
    FakeRun run;
    const auto t0 = std::chrono::steady_clock::now();
    {
        FdFile out(dir.path() / "out.txt");
        FdFile err(dir.path() / "err.txt");
        options.outFd = out.fd();
        options.errFd = err.fd();
        run.code = runSupervisorWith(config, options);
    }
    run.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    run.out = readFile(dir.path() / "out.txt");
    run.err = readFile(dir.path() / "err.txt");
    run.results = config.resultsDir;
    const std::string summary = readFile(config.resultsDir / "summary.json");
    std::string error;
    if (!summary.empty() && !run.summary.parse(summary.data(), summary.size(), error)) {
        run.summary.nodes.clear();
    }
    return run;
}

/// Returns whether `needle` occurs in `haystack`.
bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

/// Returns the number of places in `haystack` where `needle`, which must not be empty, starts.
std::size_t occurrences(const std::string& haystack, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1)) {
        ++n;
    }
    return n;
}

/// Prints the exit code of `run` and the start of its output on stderr if any check of the current test case has failed
/// so far, even one about an earlier run.
void dumpOnFailure(const FakeRun& run) {
    if (Unit::failures() > 0) {
        std::cerr << "      exit " << run.code << "\n      stderr: " << run.err.substr(0, 2000)
                  << "\n      stdout: " << run.out.substr(0, 2000) << "\n";
    }
}

} // namespace

/// Checks the exit code, the counts in the summary and the report, and that every id has its bit and no record was
/// written.
///
/// The supervisor must use less than 64 MiB, since it does not keep results in memory. That figure is the peak of this
/// whole process, so it includes the test program and the cases that ran before. The largest worker's peak has the same
/// limit. On Linux it can really be the peak of this process, which a child's figure can include.
ECO_UNIT_TEST("supervisor: 10^6 passing ids on 8 workers") {
    TempDir dir("million");
    const FakeRun run = runFake(dir, {"--count", "1000000"}, [](RunConfig& c, SupervisorOptions&) { c.workers = 8; });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK_EQ(run.count("passed"), 1000000LL);
    ECO_CHECK_EQ(run.count("results"), 1000000LL);
    ECO_CHECK_EQ(run.count("failed"), 0LL);
    ECO_CHECK_EQ(run.bitsSet(), uint64_t{1000000});
    ECO_CHECK(run.records().empty());
    ECO_CHECK(contains(run.out, "1000000"));
    ECO_CHECK_EQ(consoleCount(run.out, "Passed"), 1000000LL);
    ECO_CHECK_EQ(consoleCount(run.out, "Failed"), 0LL);
    ECO_CHECK(run.count("supervisorPeakRssKb") > 0);
    ECO_CHECK(run.count("supervisorPeakRssKb") < 64 * 1024);
    ECO_CHECK(run.count("workersPeakRssKb") > 0);
    ECO_CHECK(run.count("workersPeakRssKb") < 64 * 1024);
    std::cerr << "      (10^6 ids, 8 workers: " << run.seconds << " s, summary wallMs " << run.count("wallMs")
              << ", peak RSS "
              << run.count("supervisorPeakRssKb") << " KiB, largest worker " << run.count("workersPeakRssKb")
              << " KiB)\n";
    dumpOnFailure(run);
}

/// Runs 100 failures among 100,000 tests twice: with the default way of reading the workers' pipes, and with reader
/// threads. Checks the counts, that there is a record and a line in the report for each failure, that the first record
/// refers to a log file, and that the messages name the results directory. The logged text itself is not checked.
ECO_UNIT_TEST("supervisor: a failure every 1000th id, records and exit 2") {
    for (bool threads : {false, true}) {
        TempDir dir("failures");
        const FakeRun run = runFake(dir, {"--count", "100000", "--fail-every", "1000", "--logs"},
                                    [&](RunConfig& c, SupervisorOptions& o) {
                                        c.workers = 4;
                                        o.threadIo = threads;
                                    });
        ECO_CHECK_EQ(run.code, 2);
        ECO_CHECK_EQ(run.count("failed"), 100LL);
        ECO_CHECK_EQ(run.count("passed"), 99900LL);
        ECO_CHECK_EQ(run.records().size(), std::size_t{100});
        ECO_CHECK_EQ(occurrences(run.out, "FAIL t"), std::size_t{100});
        ECO_CHECK(contains(run.records()[0], "\"log\":{\"file\":\"worker-"));
        ECO_CHECK_EQ(consoleCount(run.out, "Failed"), 100LL);
        ECO_CHECK(contains(run.err, run.results.string()));
        dumpOnFailure(run);
    }
}

/// Checks that the test adds 1 to the failures and 1 to the todos, but only 1 to the results.
ECO_UNIT_TEST("supervisor: a result both failed and todo counts in both") {
    TempDir dir("failtodo");
    const FakeRun run = runFake(dir, {"--count", "10", "--fail-todo", "3"});
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("failed"), 1LL);
    ECO_CHECK_EQ(run.count("todo"), 1LL);
    ECO_CHECK_EQ(run.count("passed"), 9LL);
    ECO_CHECK_EQ(run.count("results"), 10LL);
    ECO_CHECK_EQ(consoleCount(run.out, "Todo"), 1LL);
    dumpOnFailure(run);
}

/// Test 37 ends its only worker as a native `Debug.todo` does, with exit code 1.
///
/// Checks that it counts as crashed and failed, that the other 99 tests pass, and that one replacement was started. The
/// record must hold the labels, which only the replacement can have given, the kind of crash, the exit code and a
/// reference to the log. The report must show the label, the message and the text the test logged. The runtime
/// statistics that the worker prints after the message must be in its `.stderr` file, but neither in the report nor in
/// the record.
ECO_UNIT_TEST("supervisor: a crash with exit 1 is blamed, labelled and replaced") {
    TempDir dir("crashexit");
    const FakeRun run = runFake(dir, {"--count", "100", "--crash-exit", "37"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("crashed"), 1LL);
    ECO_CHECK_EQ(run.count("failed"), 1LL);
    ECO_CHECK_EQ(run.count("passed"), 99LL);
    ECO_CHECK_EQ(run.count("replacements"), 1LL);
    ECO_CHECK_EQ(run.bitsSet(), uint64_t{100});
    const std::vector<std::string> records = run.records();
    ECO_CHECK_EQ(records.size(), std::size_t{1});
    if (!records.empty()) {
        ECO_CHECK(contains(records[0], "\"id\":37,\"sub\":0"));
        ECO_CHECK(contains(records[0], "\"labels\":[\"t37\",\"fake\"]"));
        ECO_CHECK(contains(records[0], "\"kind\":\"debugTodo\",\"exit\":1,\"signal\":null"));
        ECO_CHECK(contains(records[0], "\"reason\":{\"Constructor\":\"Custom\"}"));
        ECO_CHECK(contains(records[0], "\"log\":{\"file\":\"worker-0.0.log\""));
    }
    ECO_CHECK(contains(run.out, "t37"));
    ECO_CHECK(contains(run.out, "crashed: Debug.todo"));
    ECO_CHECK(contains(run.out, "before the crash of 37"));
    ECO_CHECK(contains(run.out, "Debug.todo: fake crash in 37"));
    ECO_CHECK(!contains(run.out, "GC Statistics"));
    ECO_CHECK(!contains(readFile(run.results / "records.jsonl"), "GC Statistics"));
    ECO_CHECK(contains(readFile(run.results / "worker-0.0.stderr"), "GC Statistics"));
    ECO_CHECK(fs::exists(run.results / "worker-0.1.results"));
    dumpOnFailure(run);
}

/// Checks that the crash of test 50 is reported as a segmentation fault, and that each of the other 999 tests is
/// counted once as passed. The worker writes its results at the end of a command, so those of tests 0 to 49, in the
/// same command, are lost with it, and the tests have to run again.
ECO_UNIT_TEST("supervisor: a SIGSEGV loses the unflushed frames, which are re-run") {
    TempDir dir("segv");
    const FakeRun run = runFake(dir, {"--count", "1000", "--crash-segv", "50"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("crashed"), 1LL);
    ECO_CHECK_EQ(run.count("passed"), 999LL);
    ECO_CHECK_EQ(run.count("results"), 1000LL);
    ECO_CHECK_EQ(run.bitsSet(), uint64_t{1000});
    ECO_CHECK(contains(run.out, "crashed (SIGSEGV; a stack overflow is the usual cause)"));
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"kind\":\"segfault\",\"exit\":null,\"signal\":11"));
    dumpOnFailure(run);
}

/// The worker kills itself once, just before test 120. No test was running, so none may be blamed. Checks that all 1000
/// tests pass, that nothing counts as crashed, and that one replacement was started.
ECO_UNIT_TEST("supervisor: a worker SIGKILLed between tests is unblamed; its ids are re-run") {
    TempDir dir("killself");
    const std::string once = (dir.path() / "once").string();
    const FakeRun run = runFake(dir, {"--count", "1000", "--kill-self-at", "120", "--once", once},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK_EQ(run.count("passed"), 1000LL);
    ECO_CHECK_EQ(run.count("crashed"), 0LL);
    ECO_CHECK_EQ(run.count("replacements"), 1LL);
    ECO_CHECK_EQ(consoleCount(run.out, "Failed"), 0LL);
    dumpOnFailure(run);
}

/// Test 5, which has index 2 in the suite `fake`, crashes before any of its runners starts. A worker finds a test's
/// labels by building it, which could crash again, so the supervisor does not ask for them. Checks that the report and
/// the record give a label made from the suite's name and the index, that the record has sub -1, and that the other 9
/// tests pass.
ECO_UNIT_TEST("supervisor: a crash while building gets the fallback labels") {
    TempDir dir("crashbuild");
    const FakeRun run = runFake(dir, {"--count", "10", "--plain", "3", "--crash-build", "5"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("crashed"), 1LL);
    ECO_CHECK_EQ(run.count("passed"), 9LL);
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"id\":5,\"sub\":-1"));
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"labels\":[\"fake #2\"]"));
    ECO_CHECK(contains(run.out, "fake #2"));
    dumpOnFailure(run);
}

/// Id 4 has three runners, and the one with sub 1 crashes. Checks that this runner alone is recorded as crashed, with
/// its own labels, and that the other two runners and the other 9 ids pass.
ECO_UNIT_TEST("supervisor: a crash inside a multi-runner id resumes at the next runner") {
    TempDir dir("resume");
    const FakeRun run = runFake(dir, {"--count", "10", "--plain", "0", "--multi", "4:3", "--crash-exit", "4:1"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("results"), 12LL);
    ECO_CHECK_EQ(run.count("passed"), 11LL);
    ECO_CHECK_EQ(run.count("crashed"), 1LL);
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"id\":4,\"sub\":1"));
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"labels\":[\"t4.1\",\"fake\"]"));
    dumpOnFailure(run);
}

/// Test 7 crashes, and so does the replacement worker when it is asked for the test's labels. Checks that the report
/// shows the test by its number, and that only one crash is counted, since the second is not a result.
ECO_UNIT_TEST("supervisor: a labels request that crashes falls back") {
    TempDir dir("labelscrash");
    const FakeRun run = runFake(dir, {"--count", "20", "--crash-exit", "7", "--crash-labels"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("crashed"), 1LL);
    ECO_CHECK_EQ(run.count("passed"), 19LL);
    ECO_CHECK(contains(run.out, "test #7"));
    dumpOnFailure(run);
}

/// Test 3 sleeps for 30 seconds, with a time limit of 1 second. Checks that it counts as timed out and not as crashed,
/// that the report says so, that the record gives signal 9, that the other 9 tests pass, and that the run takes less
/// than 10 seconds.
ECO_UNIT_TEST("supervisor: a test that hangs is killed at --timeout") {
    TempDir dir("timeout");
    const FakeRun run = runFake(dir, {"--count", "10", "--sleep", "3:30"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 2;
        c.timeoutSeconds = 1;
    });
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("timedOut"), 1LL);
    ECO_CHECK_EQ(run.count("crashed"), 0LL);
    ECO_CHECK_EQ(run.count("passed"), 9LL);
    ECO_CHECK(contains(run.out, "t3"));
    ECO_CHECK(contains(run.out, "timed out after 1 s"));
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"kind\":\"timeout\",\"exit\":null,\"signal\":9"));
    ECO_CHECK(run.seconds < 10);
    dumpOnFailure(run);
}

/// No worker gets ready. With 4 workers, checks that the run ends with an error that quotes what the worker wrote, and
/// that the report is empty. How many failures it took is not checked. With 1 worker, the first failure is enough,
/// because no worker is left. For that run the exit code and the worker's exit code in the message are checked.
ECO_UNIT_TEST("supervisor: three start-up crashes end the run with exit 1") {
    TempDir dir("startup");
    const FakeRun run = runFake(dir, {"--count", "10", "--die-before-ready"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 4;
    });
    ECO_CHECK_EQ(run.code, 1);
    ECO_CHECK(contains(run.err, "before it was ready"));
    ECO_CHECK(contains(run.err, "cannot start (as asked)"));
    ECO_CHECK(run.out.empty());
    dumpOnFailure(run);
    TempDir dir1("startup1");
    const FakeRun one = runFake(dir1, {"--count", "10", "--die-before-ready"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(one.code, 1);
    ECO_CHECK(contains(one.err, "exit code 3"));
    dumpOnFailure(one);
}

/// The worker and each replacement exit when they get a command, before they run a test. Checks that the run ends with
/// an error instead of starting replacements for ever. The message is checked only for "in a row", not for the number.
ECO_UNIT_TEST("supervisor: three unblamed crashes in a row end the run with exit 1") {
    TempDir dir("unblamed");
    const FakeRun run = runFake(dir, {"--count", "100", "--die-idle"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(run.code, 1);
    ECO_CHECK(contains(run.err, "in a row"));
    dumpOnFailure(run);
}

/// Checks the exit code of both runs and that the message about exposed values is printed. For the invalid run the
/// report must also give the worker's reason. For the empty run, with the json report, it must be a single
/// `runComplete` event in which `passed` and `failed` are 0.
ECO_UNIT_TEST("supervisor: an invalid run and an empty run print both messages and exit 2") {
    TempDir dir("invalid");
    const FakeRun run = runFake(dir, {"--kind", "Invalid"});
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK(contains(run.err, "No exposed values of type Test was found."));
    ECO_CHECK(contains(run.out, "fake invalid run"));
    dumpOnFailure(run);
    TempDir dir2("empty");
    const FakeRun empty = runFake(dir2, {"--count", "0"}, [](RunConfig& c, SupervisorOptions&) {
        c.report = RunConfig::Report::Json;
    });
    ECO_CHECK_EQ(empty.code, 2);
    ECO_CHECK(contains(empty.err, "No exposed values of type Test was found."));
    const Ndjson report = readNdjson(empty.out);
    ECO_CHECK(report.errors.empty());
    ECO_CHECK_EQ(report.lines.size(), std::size_t{1});
    if (report.lines.size() == 1) {
        const Document& d = report.lines[0]->doc;
        ECO_CHECK(stringMember(d, d.root(), "event") == std::optional<std::string>("runComplete"));
        ECO_CHECK(stringMember(d, d.root(), "passed") == std::optional<std::string>("0"));
        ECO_CHECK(stringMember(d, d.root(), "failed") == std::optional<std::string>("0"));
    }
    dumpOnFailure(empty);
}

/// Before it is ready, the worker writes a line to stderr and one that is not part of the protocol to stdout. Checks
/// that the first appears among the supervisor's messages, and that neither appears in the report. Where the second
/// goes is not checked.
ECO_UNIT_TEST("supervisor: setup logs and stdout noise") {
    TempDir dir("setup");
    const FakeRun run = runFake(dir, {"--count", "5", "--setup-log", "setting up: 1\n", "--noise"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK(contains(run.err, "setting up: 1"));
    ECO_CHECK(!contains(run.out, "setting up"));
    ECO_CHECK(!contains(run.out, "gc-stats"));
    dumpOnFailure(run);
}

/// For each command, a worker first writes 4 MiB to stderr and 4 MiB of lines outside the protocol to stdout, more than
/// a pipe holds. Checks, with both ways of reading the pipes, that all tests pass within 60 seconds, and that no
/// `.stderr` file is larger than its limit of 16 MiB. The 4096 bytes on top allow for the note, added at the end, that
/// says how much was dropped. Whether the limit was reached is not checked.
ECO_UNIT_TEST("supervisor: workers that flood both pipes do not deadlock; the stderr file is capped") {
    for (bool threads : {false, true}) {
        TempDir dir("flood");
        const FakeRun run = runFake(dir, {"--count", "2000", "--flood", "4194304"},
                                    [&](RunConfig& c, SupervisorOptions& o) {
                                        c.workers = 2;
                                        o.threadIo = threads;
                                    });
        ECO_CHECK_EQ(run.code, 0);
        ECO_CHECK_EQ(run.count("passed"), 2000LL);
        ECO_CHECK(run.seconds < 60);
        for (const auto& entry : fs::directory_iterator(run.results)) {
            if (entry.path().extension() == ".stderr") {
                ECO_CHECK(entry.file_size() <= 16u * 1024 * 1024 + 4096);
            }
        }
        dumpOnFailure(run);
    }
}

/// The worker announces a run restricted by `Test.only`, with 5 plain tests and an indexed suite of 5 that is not to
/// run. Checks that there are 5 results and that the report mentions `Test.only`.
ECO_UNIT_TEST("supervisor: Test.only leaves the indexed suites out, exit 2") {
    TempDir dir("only");
    const FakeRun run = runFake(dir, {"--count", "10", "--plain", "5", "--kind", "Only"});
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("results"), 5LL);
    ECO_CHECK(contains(run.out, "5"));
    ECO_CHECK(contains(run.out, "Test.only"));
    dumpOnFailure(run);
}

/// Checks that exactly 11 ids are run, and that the report says "up to 11", because a filter could still leave out some
/// tests of an indexed suite. The fake worker ignores the filter, so filtering itself is not tested.
ECO_UNIT_TEST("supervisor: --only-id and --filter's banner") {
    TempDir dir("onlyid");
    const FakeRun run = runFake(dir, {"--count", "100", "--plain", "50"}, [](RunConfig& c, SupervisorOptions&) {
        c.onlyIds = {{10, 20}, {60, 61}};
        c.filter = std::string("x");
    });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK_EQ(run.count("results"), 11LL);
    ECO_CHECK(contains(run.out, "up to 11"));
    dumpOnFailure(run);
}

/// Two tests sleep for 60 seconds, and after 800 ms a thread sends SIGINT to this process. Checks the exit code, the
/// message, `supervisorInterrupted`, that the run ends within 10 seconds, and that this process has no child left,
/// running or not waited for.
///
/// The run must have installed its signal handler when the signal comes. If not, and SIGINT has its default action, the
/// signal ends the whole test program.
ECO_UNIT_TEST("supervisor: SIGINT kills the workers, prints interrupted, exits 1") {
    TempDir dir("interrupt");
    const std::string pids = (dir.path() / "pids").string();
    std::thread interrupter([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        ::kill(::getpid(), SIGINT);
    });
    const FakeRun run = runFake(dir, {"--count", "10", "--sleep", "0:60", "--sleep", "5:60"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 2; });
    interrupter.join();
    ECO_CHECK_EQ(run.code, 1);
    ECO_CHECK(contains(run.err, "eco-test: interrupted\n"));
    ECO_CHECK(supervisorInterrupted());
    ECO_CHECK(run.seconds < 10);
    ECO_CHECK(::waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD);
    dumpOnFailure(run);
}

/// Makes three equal runs with one results directory, and checks that each has 10 failures and 10 records, so that
/// neither adds up from run to run, and that none is taken for interrupted. Watch mode itself is not run.
///
/// Then checks that a directory with an unrelated file is refused with exit code 1 and the file is kept, and that a
/// passing run that does not keep its results deletes the directory.
ECO_UNIT_TEST("supervisor: safe to call again (--watch), reusing a results directory") {
    TempDir dir("again");
    for (int i = 0; i < 3; ++i) {
        const FakeRun run = runFake(dir, {"--count", "1000", "--fail-every", "100"});
        ECO_CHECK_EQ(run.code, 2);
        ECO_CHECK_EQ(run.count("failed"), 10LL);
        ECO_CHECK_EQ(run.records().size(), std::size_t{10});
        ECO_CHECK(!supervisorInterrupted());
        dumpOnFailure(run);
    }
    fs::create_directories(dir.path() / "other");
    std::ofstream(dir.path() / "other" / "precious.txt") << "keep me\n";
    const FakeRun refused = runFake(dir, {"--count", "1"}, [&](RunConfig& c, SupervisorOptions&) {
        c.resultsDir = dir.path() / "other";
    });
    ECO_CHECK_EQ(refused.code, 1);
    ECO_CHECK(fs::exists(dir.path() / "other" / "precious.txt"));
    const FakeRun clean = runFake(dir, {"--count", "10"}, [](RunConfig& c, SupervisorOptions&) {
        c.keepResults = false;
    });
    ECO_CHECK_EQ(clean.code, 0);
    ECO_CHECK(!fs::exists(clean.results));
}

namespace {

/// What the reports of a run of the fixture must say about one test. Not every report's check uses every member.
struct Expected {
    std::vector<std::string> labels;     ///< Outermost first.
    std::string status;                  ///< "pass", "fail" or "todo".
    std::vector<std::string> fragments;  ///< Pieces of the text of the failure or todo. None for a pass.
    std::string log;                     ///< The test's `Debug.log` text. If empty, the log is not checked.
};

/// Returns what is expected of each test of the fixture, in id order, according to FixtureResults.hpp.
///
/// The tests whose ids are keys of `failures` are expected to crash or time out instead. The value for an id is a text
/// that the failure shows, and then the test's log.
std::vector<Expected> fixtureExpected(const std::map<std::size_t, std::pair<std::string, std::string>>& failures = {}) {
    std::vector<Expected> out;
    const auto& tests = Fixture::fixtureTests();
    for (std::size_t id = 0; id < tests.size(); ++id) {
        const Fixture::FixtureTest& t = tests[id];
        Expected e;
        e.labels.assign(t.labels.rbegin(), t.labels.rend());
        e.status = t.outcome == Fixture::Outcome::Pass ? "pass" : t.outcome == Fixture::Outcome::Fail ? "fail" : "todo";
        e.log = t.log;
        if (t.outcome != Fixture::Outcome::Pass) {
            for (std::size_t at = 0; at <= t.message.size();) {
                const std::size_t nl = std::min(t.message.find('\n', at), t.message.size());
                e.fragments.push_back(t.message.substr(at, nl - at));
                at = nl + 1;
            }
        }
        if (auto f = failures.find(id); f != failures.end()) {
            e.status = "fail";
            e.fragments = {f->second.first};
            e.log = f->second.second;
        }
        out.push_back(std::move(e));
    }
    return out;
}

/// Returns the elements of `parts` from index `from` on, joined by `sep`.
std::string join(const std::vector<std::string>& parts, const std::string& sep, std::size_t from = 0) {
    std::string s;
    for (std::size_t i = from; i < parts.size(); ++i) {
        s += (i > from ? sep : "") + parts[i];
    }
    return s;
}

/// Returns the number of tests in `expected` whose status is `status`.
uint64_t countStatus(const std::vector<Expected>& expected, const std::string& status) {
    return static_cast<uint64_t>(std::count_if(expected.begin(), expected.end(),
                                               [&](const Expected& e) { return e.status == status; }));
}

/// Checks that `out` is a json report of the tests in `expected`: a `runStart` event with their number, a
/// `testCompleted` event for each, and a `runComplete` event with the totals and a null `autoFail`.
///
/// Each test must be there once, with its labels and status. For its failures only the form is checked, not the text,
/// and logs are not checked.
void checkJsonReport(const std::string& out, const std::vector<Expected>& expected) {
    const Ndjson report = readNdjson(out);
    ECO_CHECK(report.errors.empty());
    for (const std::string& e : report.errors) {
        std::cerr << "      " << e << "\n";
    }
    if (report.lines.size() < 2) {
        Unit::reportFailure(__FILE__, __LINE__, "the json report has fewer than two events");
        return;
    }
    const Document& start = report.lines.front()->doc;
    ECO_CHECK(stringMember(start, start.root(), "event") == std::optional<std::string>("runStart"));
    ECO_CHECK(stringMember(start, start.root(), "testCount") ==
              std::optional<std::string>(std::to_string(expected.size())));
    const Document& end = report.lines.back()->doc;
    ECO_CHECK(stringMember(end, end.root(), "event") == std::optional<std::string>("runComplete"));
    ECO_CHECK(stringMember(end, end.root(), "passed") ==
              std::optional<std::string>(std::to_string(countStatus(expected, "pass"))));
    ECO_CHECK(stringMember(end, end.root(), "failed") ==
              std::optional<std::string>(std::to_string(countStatus(expected, "fail"))));
    const Node* autoFail = member(end, end.root(), "autoFail");
    ECO_CHECK(autoFail && autoFail->type == Type::Null);
    std::map<std::string, std::vector<std::string>> seen;  // Joined labels to the statuses reported for them.
    for (std::size_t i = 1; i + 1 < report.lines.size(); ++i) {
        const Document& d = report.lines[i]->doc;
        const Node& ev = d.root();
        ECO_CHECK(stringMember(d, ev, "event") == std::optional<std::string>("testCompleted"));
        const std::optional<std::string> status = stringMember(d, ev, "status");
        const std::optional<std::vector<std::string>> labels = stringsMember(d, ev, "labels");
        const Node* failures = member(d, ev, "failures");
        const Node* dist = member(d, ev, "distributionReports");
        ECO_CHECK(status && labels && failures && failures->type == Type::Array && dist && dist->type == Type::Array &&
                  stringMember(d, ev, "duration"));
        if (!status || !labels || !failures) {
            continue;
        }
        seen[joinLabels(*labels)].push_back(*status);
        // The failures of a todo are its texts, not objects.
        for (const Node* f : elements(d, *failures)) {
            if (*status == "todo") {
                ECO_CHECK(f->type == Type::String);
            } else {
                const Node* reason = member(d, *f, "reason");
                ECO_CHECK(member(d, *f, "given") && stringMember(d, *f, "message") && reason &&
                          stringMember(d, *reason, "type") && member(d, *reason, "data"));
            }
        }
        ECO_CHECK(*status == "pass" ? failures->count == 0 : failures->count > 0);
    }
    for (const Expected& e : expected) {
        const auto it = seen.find(joinLabels(e.labels));
        if (it == seen.end() || it->second.size() != 1 || it->second[0] != e.status) {
            Unit::reportFailure(__FILE__, __LINE__, "json: " + joinLabels(e.labels) + " is not reported once as " +
                                                        e.status);
        }
    }
    ECO_CHECK_EQ(report.lines.size(), expected.size() + 2);
}

/// Checks that `out` is a junit report of the tests in `expected`: XML that `readXml` accepts, with the totals and one
/// `testcase` for each test. One that did not pass must hold one `failure`, a todo included, whose message has all the
/// expected fragments. The log must match where one is expected.
void checkJunitReport(const std::string& out, const std::vector<Expected>& expected) {
    const Xml xml = readXml(out);
    ECO_CHECK_EQ(xml.error, std::string());
    if (!xml.ok()) {
        return;
    }
    ECO_CHECK_EQ(xml.root.name, std::string("testsuite"));
    ECO_CHECK(xml.root.attribute("tests") == std::optional<std::string>(std::to_string(expected.size())));
    ECO_CHECK(xml.root.attribute("failures") ==
              std::optional<std::string>(std::to_string(countStatus(expected, "fail"))));
    const auto cases = xml.root.childrenNamed("testcase");
    ECO_CHECK_EQ(cases.size(), expected.size());
    std::map<std::string, std::vector<const XmlElement*>> byName;  // Keyed by "classname > name".
    for (const XmlElement* c : cases) {
        const std::string classname = c->attribute("classname").value_or("");
        const std::string name = c->attribute("name").value_or("");
        byName[classname.empty() ? name : classname + " > " + name].push_back(c);
    }
    for (const Expected& e : expected) {
        const auto it = byName.find(join(e.labels, " > "));
        if (it == byName.end() || it->second.size() != 1) {
            Unit::reportFailure(__FILE__, __LINE__, "junit: no single testcase for " + join(e.labels, " > "));
            continue;
        }
        const XmlElement& c = *it->second[0];
        ECO_CHECK_EQ(c.childrenNamed("failure").size(), std::size_t{e.status == "pass" ? 0u : 1u});
        if (!e.log.empty()) {
            ECO_CHECK(c.attribute("system-out") == std::optional<std::string>(e.log));
        }
        for (const XmlElement* f : c.childrenNamed("failure")) {
            for (const std::string& fragment : e.fragments) {
                ECO_CHECK(f->attribute("message").value_or("").find(fragment) != std::string::npos);
            }
        }
    }
}

/// Checks that `out` is an exercism report of the tests in `expected`: one JSON document of version 3 with the status
/// `fail` and an entry for each test, which has all six fields, the status `pass` or, for a failure or a todo, `fail`,
/// and all the expected fragments. The log must match where one is expected.
///
/// The overall status is right only if some test in `expected` did not pass.
void checkExercismReport(const std::string& out, const std::vector<Expected>& expected) {
    const Json json = readJson(out);
    ECO_CHECK_EQ(json.error, std::string());
    if (!json.ok()) {
        return;
    }
    const Document& d = json.doc;
    const Node* version = member(d, d.root(), "version");
    ECO_CHECK(version && version->type == Type::Int && version->integer == 3);
    ECO_CHECK(stringMember(d, d.root(), "status") == std::optional<std::string>("fail"));
    const Node* tests = member(d, d.root(), "tests");
    if (!tests || tests->type != Type::Array) {
        Unit::reportFailure(__FILE__, __LINE__, "exercism: no tests array");
        return;
    }
    ECO_CHECK_EQ(std::size_t{tests->count}, expected.size());
    std::map<std::string, std::vector<const Node*>> byName;
    for (const Node* t : elements(d, *tests)) {
        for (const char* field : {"name", "task_id", "status", "message", "output", "test_code"}) {
            ECO_CHECK(member(d, *t, field) != nullptr);
        }
        byName[stringMember(d, *t, "name").value_or("<none>")].push_back(t);
    }
    for (const Expected& e : expected) {
        // This report leaves the outermost label out of the name, and gives a todo the status `fail`.
        const auto it = byName.find(join(e.labels, " > ", 1));
        if (it == byName.end() || it->second.size() != 1) {
            Unit::reportFailure(__FILE__, __LINE__, "exercism: no single entry for " + join(e.labels, " > "));
            continue;
        }
        const Node& t = *it->second[0];
        ECO_CHECK(stringMember(d, t, "status") == std::optional<std::string>(e.status == "pass" ? "pass" : "fail"));
        for (const std::string& fragment : e.fragments) {
            ECO_CHECK(stringMember(d, t, "message").value_or("").find(fragment) != std::string::npos);
        }
        if (!e.log.empty()) {
            ECO_CHECK(stringMember(d, t, "output") == std::optional<std::string>(e.log));
        }
    }
}

/// Checks the totals in `raw`, a console report of the tests in `expected`, with or without colour, and that it shows
/// the tests that did not pass. `debug` says that it is the consoleDebug report, which does not give the number of
/// todos.
///
/// The check of a test is loose: its innermost label must occur somewhere, and each expected fragment somewhere after
/// the first such place, which can be in the text of another test. Tests that passed are not looked for, and neither
/// the order of the tests nor the logs are checked.
void checkConsoleReport(const std::string& raw, const std::vector<Expected>& expected, bool debug) {
    const std::string out = stripAnsi(raw);
    ECO_CHECK_EQ(consoleCount(out, "Passed"), static_cast<long long>(countStatus(expected, "pass")));
    ECO_CHECK_EQ(consoleCount(out, "Failed"), static_cast<long long>(countStatus(expected, "fail")));
    if (!debug) {
        ECO_CHECK_EQ(consoleCount(out, "Todo"), static_cast<long long>(countStatus(expected, "todo")));
    }
    for (const Expected& e : expected) {
        if (e.status == "pass") {
            continue;
        }
        const std::size_t at = out.find(e.labels.back());
        if (at == std::string::npos) {
            Unit::reportFailure(__FILE__, __LINE__, "console: " + e.labels.back() + " is not listed");
            continue;
        }
        for (const std::string& fragment : e.fragments) {
            if (out.find(fragment, at) == std::string::npos) {
                Unit::reportFailure(__FILE__, __LINE__, "console: no \"" + fragment + "\" after " + e.labels.back());
            }
        }
    }
}

/// The six report formats, each with a name for messages and directories.
const std::vector<std::pair<std::string, RunConfig::Report>> kAllReports = {
    {"consoleNoColor", RunConfig::Report::ConsoleNoColor}, {"consoleColor", RunConfig::Report::ConsoleColor},
    {"consoleDebug", RunConfig::Report::ConsoleDebug},     {"json", RunConfig::Report::Json},
    {"junit", RunConfig::Report::Junit},                   {"exercism", RunConfig::Report::Exercism},
};

/// Runs the fixture once in each report format, with a time limit of 1 second, and checks the exit code, the counts in
/// the summary and the report against `expected`, in which some test must not pass.
///
/// `args` are further arguments for the fake worker. `checkSummary` is called after each run to make further checks.
void checkFixtureRun(const std::vector<std::string>& args, const std::vector<Expected>& expected,
                     const std::function<void(const FakeRun&)>& checkSummary) {
    for (const auto& [name, report] : kAllReports) {
        TempDir dir("fixture-" + name);
        std::vector<std::string> workerArgs = {"--fixture"};
        workerArgs.insert(workerArgs.end(), args.begin(), args.end());
        const FakeRun run = runFake(dir, workerArgs, [&, report = report](RunConfig& c, SupervisorOptions&) {
            c.workers = 2;
            c.seed = 7;
            c.fuzz = 100;
            c.timeoutSeconds = 1;
            c.report = report;
            c.paths = {(fixtureDir() / "tests" / "FixtureTests.elm").string()};
        });
        const int before = Unit::failures();
        ECO_CHECK_EQ(run.code, 2);
        ECO_CHECK_EQ(run.count("results"), static_cast<long long>(expected.size()));
        ECO_CHECK_EQ(run.count("passed"), static_cast<long long>(countStatus(expected, "pass")));
        ECO_CHECK_EQ(run.count("failed"), static_cast<long long>(countStatus(expected, "fail")));
        ECO_CHECK_EQ(run.count("todo"), static_cast<long long>(countStatus(expected, "todo")));
        checkSummary(run);
        if (report == RunConfig::Report::Json) {
            checkJsonReport(run.out, expected);
        } else if (report == RunConfig::Report::Junit) {
            checkJunitReport(run.out, expected);
        } else if (report == RunConfig::Report::Exercism) {
            checkExercismReport(run.out, expected);
        } else {
            checkConsoleReport(run.out, expected, report == RunConfig::Report::ConsoleDebug);
        }
        if (Unit::failures() > before) {
            std::cerr << "      (in the " << name << " report)\n";
        }
        dumpOnFailure(run);
    }
}

} // namespace

/// Checks also that nothing counts as crashed or timed out. What each report is checked for is said at
/// `checkJsonReport` and the three functions after it.
ECO_UNIT_TEST("supervisor: the fixture's run gives every test its outcome in every report") {
    checkFixtureRun({}, fixtureExpected(), [](const FakeRun& run) {
        ECO_CHECK_EQ(run.count("crashed"), 0LL);
        ECO_CHECK_EQ(run.count("timedOut"), 0LL);
    });
}

/// Test 7, "inner fails <xml> & 'quotes'", crashes its worker after logging, and test 9, "fuzz passes", hangs until the
/// time limit. The supervisor itself writes these two into the reports, not a worker, with labels that it gets from a
/// replacement. Checks that each report shows both as failures, as far as the check of that format goes, and that the
/// summary counts one crash and one timeout.
ECO_UNIT_TEST("supervisor: a crash and a timeout in the fixture's run are failures in every report") {
    checkFixtureRun({"--crash-exit", "7", "--sleep", "9:30"},
                    fixtureExpected({{7, {"Debug.todo: fake crash in 7", "before the crash of 7\n"}},
                                     {9, {"timed out after 1 s", ""}}}),
                    [](const FakeRun& run) {
                        ECO_CHECK_EQ(run.count("crashed"), 1LL);
                        ECO_CHECK_EQ(run.count("timedOut"), 1LL);
                    });
}

/// Measures the time and memory that the supervisor needs for 10^8 passing tests, with one worker for each hardware
/// thread, and prints them. Checks only the exit code, the number of results, the bitmap, and that this process stays
/// below 64 MiB.
///
/// Unless the environment variable `ECO_TEST_SCALE` is 1, it prints that it is skipped and counts as passed.
ECO_UNIT_TEST("scale: the supervisor alone at 10^8 ids on fake workers (only with ECO_TEST_SCALE=1)") {
    const char* on = std::getenv("ECO_TEST_SCALE");
    if (!on || std::string(on) != "1") {
        std::cerr << "      (skipped: set ECO_TEST_SCALE=1)\n";
        return;
    }
    const unsigned workers = std::max(1u, std::thread::hardware_concurrency());
    TempDir dir("scale");
    const FakeRun run = runFake(dir, {"--count", "100000000"}, [&](RunConfig& c, SupervisorOptions&) {
        c.workers = workers;
    });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK_EQ(run.count("results"), 100000000LL);
    ECO_CHECK_EQ(run.bitsSet(), uint64_t{100000000});
    ECO_CHECK(run.count("supervisorPeakRssKb") < 64 * 1024);
    std::cerr << "      (10^8 ids, " << workers << " fake workers: " << run.seconds << " s, summary wallMs "
              << run.count("wallMs") << ", supervisor peak RSS " << run.count("supervisorPeakRssKb")
              << " KiB (in the unit binary), largest worker " << run.count("workersPeakRssKb") << " KiB)\n";
    dumpOnFailure(run);
}
