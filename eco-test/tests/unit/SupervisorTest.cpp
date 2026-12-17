//===- SupervisorTest.cpp - The supervisor against eco-test-fake-worker -------===//
//
// plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md, step 8: the supervisor runs in this
// process (`runSupervisorWith`) and starts eco-test-fake-worker (FakeWorker.cpp) as its workers, which pass, fail,
// crash, hang and die on request. Each case checks the exit code, the counters of summary.json, the bitmap, the
// records and the report. The golden cases replay result files recorded from a real eco worker (JS target) on the
// golden project and compare the whole report with elm-test-rs's.
//
//===----------------------------------------------------------------------===//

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
#include <thread>

#include <sys/wait.h>

using namespace Elm::EcoTest;
using namespace Elm::EcoTest::TestSupport;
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
    ECO_CHECK(contains(run.out, "Running 1000000 tests."));
    ECO_CHECK(contains(run.out, "TEST RUN PASSED"));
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
        ECO_CHECK(contains(run.out, "TEST RUN FAILED"));
        ECO_CHECK(contains(run.err, "eco-test: results in "));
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
    ECO_CHECK(contains(run.out, "Todo:     1"));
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
    ECO_CHECK(contains(run.out, "↓ fake\n✗ t37\n\n    crashed: Debug.todo\n"));
    ECO_CHECK(contains(run.out, "    with debug logs:\n    \nbefore the crash of 37\n"));
    // The message is shown; the runtime's exit statistics after it are not.
    ECO_CHECK(contains(run.out, "    Debug.todo: fake crash in 37\n"));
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
    ECO_CHECK(contains(run.out, "TEST RUN PASSED"));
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
    ECO_CHECK(contains(run.out, "✗ fake #2\n"));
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
    ECO_CHECK(contains(run.out, "✗ test #7\n"));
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
    ECO_CHECK(contains(run.out, "✗ t3\n\n    timed out after 1 s"));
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
    ECO_CHECK(contains(run.err, "No exposed values of type Test was found. Did you forget to expose them?\n"));
    ECO_CHECK_EQ(run.out, std::string("Your tests are invalid: fake invalid run\n"));
    dumpOnFailure(run);
    TempDir dir2("empty");
    const FakeRun empty = runFake(dir2, {"--count", "0"}, [](RunConfig& c, SupervisorOptions&) {
        c.report = RunConfig::Report::Json;
    });
    ECO_CHECK_EQ(empty.code, 2);
    ECO_CHECK(contains(empty.err, "No exposed values of type Test was found."));
    ECO_CHECK_EQ(maskDurations(empty.out), maskDurations(readFile(goldenDir() / "elm-test-rs" / "json-filter-none.out")));
    dumpOnFailure(empty);
}

ECO_UNIT_TEST("supervisor: setup logs and stdout noise") {
    TempDir dir("setup");
    const FakeRun run = runFake(dir, {"--count", "5", "--setup-log", "setting up: 1\n", "--noise"},
                                [](RunConfig& c, SupervisorOptions&) { c.workers = 1; });
    ECO_CHECK_EQ(run.code, 0);
    ECO_CHECK(contains(run.err, "Debug logs captured when setting up tests: -----------\n\nsetting up: 1\n"));
    ECO_CHECK(contains(run.err, "\n------------------------------------------------------\n"));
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
    ECO_CHECK(contains(run.out, "Running 5 tests."));
    ECO_CHECK(contains(run.out, "TEST RUN INCOMPLETE because Test.only was used"));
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
    ECO_CHECK(contains(run.out, "Running up to 11 tests."));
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

ECO_UNIT_TEST("supervisor: golden replays of a recorded JS worker match elm-test-rs") {
    // Recorded by eco-test on tests/unit/golden/project (--target js --seed 7 --fuzz 100 --workers 1 --record-all
    // --keep-results), one directory per report; the expected output is elm-test-rs's for the same project.
    const std::vector<std::tuple<std::string, RunConfig::Report, int, std::string>> cases = {
        {"console-nocolor", RunConfig::Report::ConsoleNoColor, 0, "console-nocolor.out"},
        {"console-color", RunConfig::Report::ConsoleColor, 0, "console-color.out"},
        {"consoleDebug", RunConfig::Report::ConsoleDebug, 0, "consoleDebug.out"},
        {"json", RunConfig::Report::Json, 0, "json.out"},
        {"junit", RunConfig::Report::Junit, 0, "junit.out"},
        {"exercism", RunConfig::Report::Exercism, 0, "exercism.out"},
        {"console-verbose", RunConfig::Report::ConsoleNoColor, 1, "console-verbose.out"},
    };
    for (const auto& entry : cases) {
        const std::string& name = std::get<0>(entry);
        const RunConfig::Report report = std::get<1>(entry);
        const int verbosity = std::get<2>(entry);
        const std::string& expectedFile = std::get<3>(entry);
        const fs::path recorded = goldenDir() / "recorded" / name;
        if (!fs::exists(recorded / "worker.results")) {
            Unit::reportFailure(__FILE__, __LINE__, "no recording " + recorded.string());
            continue;
        }
        TempDir dir("golden-" + name);
        const FakeRun run = runFake(dir, {"--replay", recorded.string()}, [&](RunConfig& c, SupervisorOptions&) {
            c.workers = 1;
            c.seed = 7;
            c.fuzz = 100;
            c.report = report;
            c.verbosity = verbosity;
            c.paths = {"/work/eco-test/tests/unit/golden/project/tests/GoldenTests.elm"};
        });
        ECO_CHECK_EQ(run.code, 2);
        std::string expected = readFile(goldenDir() / "elm-test-rs" / expectedFile);
        std::string actual = maskDurations(asElmTestRs(run.out));
        expected = maskDurations(expected);
        if (verbosity > 0) {
            // The listing differs by design in the order of a level's tests: compare it as a set of lines.
            const std::string head = "Tests listing:\n\n";
            const std::size_t ea = expected.find(head);
            const std::size_t aa = actual.find(head);
            const std::size_t eb = expected.find("\nTEST RUN");
            const std::size_t ab = actual.find("\nTEST RUN");
            ECO_CHECK(ea != std::string::npos && aa != std::string::npos);
            if (ea != std::string::npos && aa != std::string::npos) {
                ECO_CHECK_EQ(sortedLines(actual.substr(aa, ab - aa)), sortedLines(expected.substr(ea, eb - ea)));
                actual = actual.substr(0, aa) + actual.substr(ab);
                expected = expected.substr(0, ea) + expected.substr(eb);
            }
        }
        ECO_CHECK_EQ(actual, expected);
        dumpOnFailure(run);
    }
}

ECO_UNIT_TEST("supervisor: corpus golden replays (failing, todo, debug-log, distribution) match elm-test-rs") {
    // Recorded by `eco-test/tests/compat/compare.py --record-golden` (plan 12, step 1): for each project of
    // golden/corpus/, elm-test-rs 3.0.1's output with each reporter (--workers 1), and the result files of eco-test's
    // JS worker on the same project with the same report (--record-all --keep-results); meta.json gives the seed, the
    // fuzz count, the test files elm-test-rs saw and its exit code.
    const std::vector<std::pair<std::string, RunConfig::Report>> reports = {
        {"console-nocolor", RunConfig::Report::ConsoleNoColor}, {"console-color", RunConfig::Report::ConsoleColor},
        {"consoleDebug", RunConfig::Report::ConsoleDebug},      {"json", RunConfig::Report::Json},
        {"junit", RunConfig::Report::Junit},                    {"exercism", RunConfig::Report::Exercism},
    };
    const fs::path corpus = goldenDir() / "corpus";
    std::vector<fs::path> projects;
    for (const auto& entry : fs::directory_iterator(corpus)) {
        projects.push_back(entry.path());
    }
    std::sort(projects.begin(), projects.end());
    ECO_CHECK_EQ(projects.size(), std::size_t{4});
    for (const fs::path& project : projects) {
        const std::string metaText = readFile(project / "meta.json");
        Elm::JsonTape::Document meta;
        std::string error;
        if (!meta.parse(metaText.data(), metaText.size(), error)) {
            Unit::reportFailure(__FILE__, __LINE__, "cannot parse " + (project / "meta.json").string());
            continue;
        }
        const auto member = [&](const char* name) { return meta.at(meta.member(meta.root(), name)); };
        const int64_t seed = member("seed").integer;
        const int64_t fuzz = member("fuzz").integer;
        const int expectedCode = static_cast<int>(member("exitCode").integer);
        std::vector<std::string> paths;
        for (uint32_t i = member("paths").first; i != Elm::JsonTape::kNone; i = meta.at(i).next) {
            paths.push_back(meta.at(i).text);
        }
        for (const auto& entry : reports) {
            const std::string& name = entry.first;
            const RunConfig::Report report = entry.second;
            const fs::path recorded = project / "recorded" / name;
            const std::string label = project.filename().string() + "/" + name;
            if (!fs::exists(recorded / "worker.results")) {
                Unit::reportFailure(__FILE__, __LINE__, "no recording " + recorded.string());
                continue;
            }
            std::vector<std::string> args = {"--replay", recorded.string()};
            if (fs::exists(recorded / "setup.txt")) {
                args.push_back("--setup-log");
                args.push_back(readFile(recorded / "setup.txt"));
            }
            TempDir dir("corpus-" + project.filename().string() + "-" + name);
            const FakeRun run = runFake(dir, args, [&](RunConfig& c, SupervisorOptions&) {
                c.workers = 1;
                c.seed = static_cast<uint64_t>(seed);
                c.fuzz = static_cast<uint64_t>(fuzz);
                c.report = report;
                c.paths = paths;
            });
            ECO_CHECK_EQ(run.code, expectedCode);
            const std::string expected = maskDurations(readFile(project / "elm-test-rs" / (name + ".out")));
            const std::string actual = maskDurations(asElmTestRs(run.out));
            if (actual != expected) {
                std::cerr << "      corpus golden " << label << " differs\n";
            }
            ECO_CHECK_EQ(actual, expected);
            dumpOnFailure(run);
        }
    }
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
