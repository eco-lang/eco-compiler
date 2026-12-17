//===- SupervisorTest.cpp - The supervisor against eco-test-fake-worker -------===//
//
// plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md, step 8: the supervisor runs in this
// process (`runSupervisorWith`) and starts eco-test-fake-worker (FakeWorker.cpp) as its workers, which pass, fail,
// crash, hang and die on request. Each case checks the exit code, the counters of summary.json, the bitmap, the
// records and facts of the report (never its layout or wording). The fixture cases play the results of the report
// fixture (tests/unit/fixture, FixtureResults.hpp) through every reporter and read each report back
// (ReportCheck.hpp): every test once, with its outcome, in a document that parses.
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

/**
 * The outcome of one supervisor run.
 */
struct FakeRun {
    int code = -1;
    std::string out;       // The report.
    std::string err;       // The diagnostics.
    fs::path results;      // The results directory (kept).
    Elm::JsonTape::Document summary;
    double seconds = 0;

    // A counter of summary.json, or -1.
    long long count(const char* name) const {
        if (summary.nodes.empty()) {
            return -1;
        }
        const uint32_t i = summary.member(summary.root(), name);
        return i == Elm::JsonTape::kNone ? -1 : summary.at(i).integer;
    }

    // The lines of records.jsonl.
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

    // The bits set in bitmap.bin.
    uint64_t bitsSet() const {
        const std::string bits = readFile(results / "bitmap.bin");
        uint64_t n = 0;
        for (unsigned char c : bits) {
            n += static_cast<uint64_t>(std::popcount(static_cast<unsigned>(c)));
        }
        return n;
    }
};

// Runs the supervisor over fake workers started with `args`, after `tweak` adjusts the configuration.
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

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

// Counts the occurrences of `needle`.
std::size_t occurrences(const std::string& haystack, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1)) {
        ++n;
    }
    return n;
}

// Prints the run's diagnostics when a check of it failed, to help the reader.
void dumpOnFailure(const FakeRun& run) {
    if (Unit::failures() > 0) {
        std::cerr << "      exit " << run.code << "\n      stderr: " << run.err.substr(0, 2000)
                  << "\n      stdout: " << run.out.substr(0, 2000) << "\n";
    }
}

} // namespace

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
    // The supervisor's memory: O(workers), not O(tests). The process also holds the test binary itself.
    ECO_CHECK(run.count("supervisorPeakRssKb") > 0);
    ECO_CHECK(run.count("supervisorPeakRssKb") < 64 * 1024);
    // The largest single worker's peak, from its own wait4 rusage (plan 12): a fake worker is a few MiB, far below
    // the supervisor-plus-test-binary figure RUSAGE_CHILDREN-style accounting would not separate.
    ECO_CHECK(run.count("workersPeakRssKb") > 0);
    ECO_CHECK(run.count("workersPeakRssKb") < 64 * 1024);
    std::cerr << "      (10^6 ids, 8 workers: " << run.seconds << " s, summary wallMs " << run.count("wallMs")
              << ", peak RSS "
              << run.count("supervisorPeakRssKb") << " KiB, largest worker " << run.count("workersPeakRssKb")
              << " KiB)\n";
    dumpOnFailure(run);
}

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
        ECO_CHECK(contains(records[0], "\"labels\":[\"t37\",\"fake\"]"));  // Asked of the replacement.
        ECO_CHECK(contains(records[0], "\"kind\":\"debugTodo\",\"exit\":1,\"signal\":null"));
        ECO_CHECK(contains(records[0], "\"reason\":{\"Constructor\":\"Custom\"}"));
        ECO_CHECK(contains(records[0], "\"log\":{\"file\":\"worker-0.0.log\""));
    }
    ECO_CHECK(contains(run.out, "t37"));
    ECO_CHECK(contains(run.out, "crashed: Debug.todo"));
    ECO_CHECK(contains(run.out, "before the crash of 37"));
    // The message is shown; the runtime's exit statistics after it are not.
    ECO_CHECK(contains(run.out, "Debug.todo: fake crash in 37"));
    ECO_CHECK(!contains(run.out, "GC Statistics"));
    ECO_CHECK(!contains(readFile(run.results / "records.jsonl"), "GC Statistics"));
    ECO_CHECK(contains(readFile(run.results / "worker-0.0.stderr"), "GC Statistics"));
    ECO_CHECK(fs::exists(run.results / "worker-0.1.results"));
    dumpOnFailure(run);
}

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
    // The first command was [0, 250): ids 0-49 ran, but their frames died with the worker.
    ECO_CHECK(contains(readFile(run.results / "records.jsonl"), "\"kind\":\"segfault\",\"exit\":null,\"signal\":11"));
    dumpOnFailure(run);
}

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
    // One worker: it is the only one, so its failure ends the run at once.
    TempDir dir1("startup1");
    const FakeRun one = runFake(dir1, {"--count", "10", "--die-before-ready"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(one.code, 1);
    ECO_CHECK(contains(one.err, "exit code 3"));
    dumpOnFailure(one);
}

ECO_UNIT_TEST("supervisor: three unblamed crashes in a row end the run with exit 1") {
    TempDir dir("unblamed");
    const FakeRun run = runFake(dir, {"--count", "100", "--die-idle"}, [](RunConfig& c, SupervisorOptions&) {
        c.workers = 1;
    });
    ECO_CHECK_EQ(run.code, 1);
    ECO_CHECK(contains(run.err, "in a row"));
    dumpOnFailure(run);
}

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
    // The json report of no test: runComplete alone, with zero totals.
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

ECO_UNIT_TEST("supervisor: setup logs and stdout noise") {
    TempDir dir("setup");
    const FakeRun run = runFake(dir, {"--count", "5", "--setup-log", "setting up: 1\n", "--noise"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 0);
    // The setup logs go to stderr, not into the report; stdout noise goes nowhere.
    ECO_CHECK(contains(run.err, "setting up: 1"));
    ECO_CHECK(!contains(run.out, "setting up"));
    ECO_CHECK(!contains(run.out, "gc-stats"));
    dumpOnFailure(run);
}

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
        // 16 MiB of stderr kept per worker generation at most, however much it writes.
        for (const auto& entry : fs::directory_iterator(run.results)) {
            if (entry.path().extension() == ".stderr") {
                ECO_CHECK(entry.file_size() <= 16u * 1024 * 1024 + 4096);
            }
        }
        dumpOnFailure(run);
    }
}

ECO_UNIT_TEST("supervisor: Test.only leaves the indexed suites out, exit 2") {
    TempDir dir("only");
    const FakeRun run = runFake(dir, {"--count", "10", "--plain", "5", "--kind", "Only"});
    ECO_CHECK_EQ(run.code, 2);
    ECO_CHECK_EQ(run.count("results"), 5LL);
    ECO_CHECK(contains(run.out, "5"));
    ECO_CHECK(contains(run.out, "Test.only"));
    dumpOnFailure(run);
}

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
    // No orphan: every child has been reaped (waitpid finds none left).
    ECO_CHECK(::waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD);
    dumpOnFailure(run);
}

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
    // A results directory that is not one is refused.
    fs::create_directories(dir.path() / "other");
    std::ofstream(dir.path() / "other" / "precious.txt") << "keep me\n";
    const FakeRun refused = runFake(dir, {"--count", "1"}, [&](RunConfig& c, SupervisorOptions&) {
        c.resultsDir = dir.path() / "other";
    });
    ECO_CHECK_EQ(refused.code, 1);
    ECO_CHECK(fs::exists(dir.path() / "other" / "precious.txt"));
    // A passing run without --keep-results deletes its directory.
    const FakeRun clean = runFake(dir, {"--count", "10"}, [](RunConfig& c, SupervisorOptions&) {
        c.keepResults = false;
    });
    ECO_CHECK_EQ(clean.code, 0);
    ECO_CHECK(!fs::exists(clean.results));
}

namespace {

/**
 * What one test of the fixture's run must show in every report.
 */
struct Expected {
    std::vector<std::string> labels;     // Outermost first.
    std::string status;                  // "pass", "fail" or "todo".
    std::vector<std::string> fragments;  // Text the failure (or todo) shows, each to be found after the test's label.
    std::string log;                     // The test's Debug.log text, "" for none.
};

// The fixture's tests as FixtureResults.hpp gives them; `failures` turns test ids into failures (a crash or a
// timeout) that show the given text.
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

// Joins `parts[from..]` with `sep`.
std::string join(const std::vector<std::string>& parts, const std::string& sep, std::size_t from = 0) {
    std::string s;
    for (std::size_t i = from; i < parts.size(); ++i) {
        s += (i > from ? sep : "") + parts[i];
    }
    return s;
}

// The number of tests whose status is `status`.
uint64_t countStatus(const std::vector<Expected>& expected, const std::string& status) {
    return static_cast<uint64_t>(std::count_if(expected.begin(), expected.end(),
                                               [&](const Expected& e) { return e.status == status; }));
}

// The json report: NDJSON, runStart first, one testCompleted per test with its status, runComplete last.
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
    std::map<std::string, std::vector<std::string>> seen;  // labels -> statuses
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
        // A failure carries given, message and reason {type, data}; a todo's failures are its texts.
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

// The junit report: well-formed XML, one testcase per test, a failure in each that did not pass.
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
    std::map<std::string, std::vector<const XmlElement*>> byName;  // "classname > name" -> test cases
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

// The exercism report: one JSON document, version 3, an entry per test with its status and the interface's fields.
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
        // The name: every label but the outermost. A todo is a failure with its text as the message.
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

// The console reports: the totals, and each test that did not pass with the text of its failure after its label.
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

// The six reports, by name.
const std::vector<std::pair<std::string, RunConfig::Report>> kAllReports = {
    {"consoleNoColor", RunConfig::Report::ConsoleNoColor}, {"consoleColor", RunConfig::Report::ConsoleColor},
    {"consoleDebug", RunConfig::Report::ConsoleDebug},     {"json", RunConfig::Report::Json},
    {"junit", RunConfig::Report::Junit},                   {"exercism", RunConfig::Report::Exercism},
};

// Runs the fixture through the fake worker in every report, with `args` added, and checks each report.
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

ECO_UNIT_TEST("supervisor: the fixture's run gives every test its outcome in every report") {
    checkFixtureRun({}, fixtureExpected(), [](const FakeRun& run) {
        ECO_CHECK_EQ(run.count("crashed"), 0LL);
        ECO_CHECK_EQ(run.count("timedOut"), 0LL);
    });
}

ECO_UNIT_TEST("supervisor: a crash and a timeout in the fixture's run are failures in every report") {
    // Test 7 ("inner fails <xml> & 'quotes'") crashes its worker after logging; test 9 ("fuzz passes") hangs and
    // is killed at the 1 s timeout. Their records are written by C++, from labels the replacement worker gives.
    checkFixtureRun({"--crash-exit", "7", "--sleep", "9:30"},
                    fixtureExpected({{7, {"Debug.todo: fake crash in 7", "before the crash of 7\n"}},
                                     {9, {"timed out after 1 s", ""}}}),
                    [](const FakeRun& run) {
                        ECO_CHECK_EQ(run.count("crashed"), 1LL);
                        ECO_CHECK_EQ(run.count("timedOut"), 1LL);
                    });
}

ECO_UNIT_TEST("scale: the supervisor alone at 10^8 ids on fake workers (only with ECO_TEST_SCALE=1)") {
    // Plan 12, Design 3: the supervisor's own cost and memory at 10^8 tests, without Elm. A measurement, not a gate:
    // it runs only when asked, prints its numbers, and checks the bars that hold whatever the machine.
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
