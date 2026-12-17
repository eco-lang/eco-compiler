//===- ReportTest.cpp - Tests of the reporters' C++-rendered text -------------===//
//
// The parts of the reports that C++ writes (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md
// §6): the number format, the listing order, the banners, summaries, crash records and spooled framing, checked
// against the output of the real elm-test-rs 3.0.1 on the golden project (tests/unit/golden/elm-test-rs/, recorded
// with `--seed 7 --fuzz 100 --workers 1`), with durations masked and eco-test's documented differences applied.
// The per-result text comes from the worker; SupervisorTest.cpp replays recorded worker results for the full
// reports.
//
//===----------------------------------------------------------------------===//

#include "ExternalSort.hpp"
#include "Report.hpp"
#include "TestSupport.hpp"
#include "UnitTest.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>

using namespace Elm::EcoTest;
using namespace Elm::EcoTest::TestSupport;
namespace fs = std::filesystem;

namespace {

// The totals of the golden run: 13 results, 6 passed, 6 failed, 1 todo.
RunTotals goldenTotals() {
    RunTotals t;
    t.passed = 6;
    t.failed = 6;
    t.todo = 1;
    t.results = 13;
    t.durationMs = 7.25;
    return t;
}

// Runs `f` with a reporter of `report` writing to a temporary file, and returns what it wrote.
template <class F>
std::string capture(RunConfig::Report report, const fs::path& dir, F&& f) {
    const fs::path outPath = dir / "out.txt";
    std::string text;
    {
        FdFile file(outPath);
        OutputSink sink(file.fd());
        RunInfo info;
        info.report = report;
        info.seed = 7;
        info.fuzz = 100;
        info.testCount = 13;
        info.resultsDir = dir;
        std::unique_ptr<Reporter> r = makeReporter(info, sink);
        f(*r, info);
        sink.flush();
    }
    return readFile(outPath);
}

} // namespace

ECO_UNIT_TEST("report: jsNumberToString matches node") {
    // Values and their String(v) as node v22 prints them.
    const std::pair<double, const char*> cases[] = {
        {0.0, "0"},
        {-0.0, "0"},
        {1.0, "1"},
        {-1.0, "-1"},
        {1.5, "1.5"},
        {0.1 + 0.2, "0.30000000000000004"},
        {1e21, "1e+21"},
        {1e-7, "1e-7"},
        {123456789012345680000.0, "123456789012345680000"},
        {0.000001, "0.000001"},
        {1.234e-7, "1.234e-7"},
        {100.0, "100"},
        {1e20, "100000000000000000000"},
        {5e-324, "5e-324"},
        {1.7976931348623157e308, "1.7976931348623157e+308"},
        {0.00910794699999999, "0.00910794699999999"},
        {-1.5e-10, "-1.5e-10"},
        {123.456, "123.456"},
        {8.687676999999987, "8.687676999999987"},
        {0.0000012, "0.0000012"},
        {999999999999999900000.0, "999999999999999900000"},
        {9007199254740992.0, "9007199254740992"},
    };
    for (const auto& [v, expected] : cases) {
        ECO_CHECK_EQ(jsNumberToString(v), std::string(expected));
    }
    ECO_CHECK_EQ(jsNumberToString(std::nan("")), std::string("NaN"));
    ECO_CHECK_EQ(jsNumberToString(1.0 / 0.0), std::string("Infinity"));
    ECO_CHECK_EQ(jsNumberToString(-1.0 / 0.0), std::string("-Infinity"));
}

ECO_UNIT_TEST("report: UTF-16 label order and the listing comparator") {
    // U+10000 is a surrogate pair (D800 DC00), which sorts before U+E000 in UTF-16 but after it in UTF-8 bytes.
    ECO_CHECK(compareUtf16("\xF0\x90\x80\x80", "\xEE\x80\x80") < 0);
    ECO_CHECK(std::string("\xF0\x90\x80\x80") > std::string("\xEE\x80\x80"));
    ECO_CHECK(compareUtf16("a", "b") < 0);
    ECO_CHECK(compareUtf16("ab", "a") > 0);
    ECO_CHECK(compareUtf16("", "") == 0);
    ECO_CHECK(compareUtf16("Z", "a") < 0);
    // A test sorts before the groups of its level, whatever the labels.
    ListingEntry leaf{{"Golden", "zzz"}, true};
    ListingEntry group{{"Golden", "aaa", "inner"}, true};
    ECO_CHECK(compareListing(leaf, group) < 0);
    ECO_CHECK(compareListing(group, leaf) > 0);
    ListingEntry top{{"Golden"}, false};  // A todo at the top level (its labels are its group's).
    ECO_CHECK(compareListing(top, leaf) < 0);
    ListingEntry a{{"G", "a"}, true};
    ListingEntry b{{"G", "b"}, false};
    ECO_CHECK(compareListing(a, b) < 0);
    ECO_CHECK(compareListing(a, a) == 0);
}

ECO_UNIT_TEST("report: the -v listing has elm-test-rs's tree, sorted, and sorts the same on disk") {
    TempDir dir("listing");
    // The golden project's records (status, labels innermost first), in elm-test-rs's arrival order.
    const std::vector<std::pair<std::string, std::vector<std::string>>> records = {
        {"pass", {"passes", "Golden"}},
        {"fail", {"fails on equality", "Golden"}},
        {"fail", {"fails with a message", "Golden"}},
        {"fail", {"logs then fails", "Golden"}},
        {"pass", {"logs then passes", "Golden"}},
        {"todo", {"Golden"}},
        {"pass", {"inner passes", "nested", "Golden"}},
        {"fail", {"inner fails <xml> & 'quotes'", "nested", "Golden"}},
        {"pass", {"deepest passes", "deeper", "nested", "Golden"}},
        {"pass", {"fuzz passes", "Golden"}},
        {"fail", {"fuzz fails on every input", "Golden"}},
        {"fail", {"list differs", "Golden"}},
        {"pass", {"ünïcödé → label 🎉", "Golden"}},
    };
    {
        std::ofstream out(dir.path() / "records.jsonl", std::ios::binary);
        for (const auto& [status, labels] : records) {
            out << "{\"id\":0,\"sub\":0,\"status\":\"" << status << "\",\"labels\":[";
            for (std::size_t i = 0; i < labels.size(); ++i) {
                out << (i ? "," : "") << "\"" << labels[i] << "\"";
            }
            out << "],\"durationMs\":1}\n";
        }
    }
    // elm-test-rs's listing (console-verbose.out), with the tests of each level sorted by label.
    const std::string expected =
        "✗ FAILED: Golden\n"
        "↓ Golden\n"
        "  ✗ FAILED: fails on equality\n"
        "  ✗ FAILED: fails with a message\n"
        "  ✗ FAILED: fuzz fails on every input\n"
        "  ✓ PASSED: fuzz passes\n"
        "  ✗ FAILED: list differs\n"
        "  ✗ FAILED: logs then fails\n"
        "  ✓ PASSED: logs then passes\n"
        "  ✓ PASSED: passes\n"
        "  ✓ PASSED: ünïcödé → label 🎉\n"
        "  ↓ nested\n"
        "    ✗ FAILED: inner fails <xml> & 'quotes'\n"
        "    ✓ PASSED: inner passes\n"
        "    ↓ deeper\n"
        "      ✓ PASSED: deepest passes\n";
    for (std::size_t cap : {std::size_t{64} * 1024 * 1024, std::size_t{300}, std::size_t{1}}) {
        const fs::path outPath = dir.path() / "listing.txt";
        {
            FdFile file(outPath);
            OutputSink sink(file.fd());
            std::string error;
            ECO_CHECK(writeListing(dir.path() / "records.jsonl", dir.path(), false, sink, error, cap));
            ECO_CHECK_EQ(error, std::string());
        }
        ECO_CHECK_EQ(readFile(outPath), expected);
        // The run files of the external sort are removed.
        ECO_CHECK(!fs::exists(dir.path() / "listing-run-0"));
    }
    // The same lines as elm-test-rs, as a set (it lists in arrival order).
    const std::string golden = readFile(goldenDir() / "elm-test-rs" / "console-verbose.out");
    const std::size_t from = golden.find("Tests listing:\n\n") + std::string("Tests listing:\n\n").size();
    const std::size_t to = golden.find("\nTEST RUN FAILED");
    ECO_CHECK_EQ(sortedLines(golden.substr(from, to - from)), sortedLines(expected));
}

ECO_UNIT_TEST("report: console begin and summary match elm-test-rs (monochrome and colour)") {
    TempDir dir("console");
    const std::string mono = capture(RunConfig::Report::ConsoleNoColor, dir.path(), [](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.end(goldenTotals());
    });
    const std::string goldenMono = readFile(goldenDir() / "elm-test-rs" / "console-nocolor.out");
    const std::string banner = "\nRunning 13 tests. To reproduce these results later,\nrun elm-test-rs with --seed 7 and --fuzz 100\n\n";
    ECO_CHECK(goldenMono.rfind(banner, 0) == 0);
    const std::string summary = goldenMono.substr(goldenMono.find("\nTEST RUN FAILED"));
    ECO_CHECK_EQ(maskDurations(asElmTestRs(mono)), maskDurations(banner + summary));

    const std::string color = capture(RunConfig::Report::ConsoleColor, dir.path(), [](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.end(goldenTotals());
    });
    const std::string goldenColor = readFile(goldenDir() / "elm-test-rs" / "console-color.out");
    const std::string colorSummary = goldenColor.substr(goldenColor.find("\x1b[4m\x1b[31m\nTEST RUN FAILED"));
    ECO_CHECK_EQ(maskDurations(asElmTestRs(color)), maskDurations(banner + colorSummary));

    // The other headlines (ConsoleColor.elm formatSummary), monochrome.
    auto headline = [&](RunKind kind, uint64_t failed, uint64_t todo) {
        RunTotals t;
        t.kind = kind;
        t.failed = failed;
        t.todo = todo;
        t.passed = 1;
        t.results = 1 + failed + todo;
        const std::string s = capture(RunConfig::Report::ConsoleNoColor, dir.path(),
                                      [&](Reporter& r, const RunInfo&) { r.end(t); });
        return s.substr(0, s.find("\n\n", 1));
    };
    ECO_CHECK_EQ(headline(RunKind::Plain, 0, 0), std::string("\nTEST RUN PASSED"));
    ECO_CHECK_EQ(headline(RunKind::Plain, 0, 1), std::string("\nTEST RUN INCOMPLETE because there is 1 TODO remaining"));
    ECO_CHECK_EQ(headline(RunKind::Plain, 0, 3), std::string("\nTEST RUN INCOMPLETE because there are 3 TODOs remaining"));
    ECO_CHECK_EQ(headline(RunKind::Only, 0, 0), std::string("\nTEST RUN INCOMPLETE because Test.only was used"));
    ECO_CHECK_EQ(headline(RunKind::Skipping, 0, 2), std::string("\nTEST RUN INCOMPLETE because Test.skip was used"));
    ECO_CHECK_EQ(headline(RunKind::Only, 1, 0), std::string("\nTEST RUN FAILED"));

    // No result: nothing at all; invalid: the message.
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleNoColor, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }),
                 readFile(goldenDir() / "elm-test-rs" / "console-filter-none.out"));
    RunTotals invalid;
    invalid.invalid = std::string("bad");
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleNoColor, dir.path(),
                         [&](Reporter& r, const RunInfo&) { r.end(invalid); }),
                 std::string("Your tests are invalid: bad\n"));
}

ECO_UNIT_TEST("report: crash records in the console layouts") {
    TempDir dir("crash");
    CrashReport c;
    c.labels = {"three", "", "plain"};  // Innermost first; the empty label is left out by formatLabels.
    c.description = "crashed: Debug.todo\n\nDebug.todo: crash in three";
    c.logs = {"before: 1\n"};
    c.durationMs = 2.5;
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleNoColor, dir.path(), [&](Reporter& r, const RunInfo&) { r.crash(c); }),
                 std::string("↓ plain\n✗ three\n\n    crashed: Debug.todo\n    \n    Debug.todo: crash in three\n\n"
                             "    with debug logs:\n    \nbefore: 1\n\n"));
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleColor, dir.path(), [&](Reporter& r, const RunInfo&) { r.crash(c); }),
                 std::string("\x1b[2m↓ plain\n\x1b[22m\x1b[31m✗ three\n\x1b[39m\n    crashed: Debug.todo\n    \n"
                             "    Debug.todo: crash in three\n\n    with debug logs:\n    \nbefore: 1\n\n"));
    c.labels = {"three", "plain"};
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleDebug, dir.path(), [&](Reporter& r, const RunInfo&) { r.crash(c); }),
                 std::string("\n| plain\nX three\n\n"
                             "    with todos: []\n"
                             "    with failures: [{ description = \"crashed: Debug.todo\\n\\nDebug.todo: crash in three\", "
                             "given = Nothing, reason = Custom }]\n"
                             "    with distribution reports: []\n"
                             "    with debug logs:\n    \n    before: 1\n    \n    "));
}

ECO_UNIT_TEST("report: consoleDebug begin and summary match elm-test-rs") {
    TempDir dir("debug");
    const std::string golden = readFile(goldenDir() / "elm-test-rs" / "consoleDebug.out");
    const std::string s = capture(RunConfig::Report::ConsoleDebug, dir.path(), [](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.end(goldenTotals());
    });
    const std::string banner = golden.substr(0, golden.find("\n\n", 1) + 1);
    const std::string summary = golden.substr(golden.rfind("\nTEST RUN "));
    ECO_CHECK_EQ(maskDurations(asElmTestRs(s)), maskDurations(banner + summary));
    // Zero tests: the summary all the same.
    ECO_CHECK_EQ(capture(RunConfig::Report::ConsoleDebug, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }),
                 readFile(goldenDir() / "elm-test-rs" / "consoleDebug-filter-none.out"));
}

ECO_UNIT_TEST("report: json begin, crash and end match elm-test-rs's form") {
    TempDir dir("json");
    const std::string golden = readFile(goldenDir() / "elm-test-rs" / "json.out");
    const std::string s = capture(RunConfig::Report::Json, dir.path(), [](Reporter& r, RunInfo& i) {
        i.paths = {"/work/eco-test/tests/unit/golden/project/tests/GoldenTests.elm"};
        r.begin(i);
        r.end(goldenTotals());
    });
    const std::string first = golden.substr(0, golden.find('\n') + 1);
    const std::string last = golden.substr(golden.rfind("{\"event\":\"runComplete\""));
    ECO_CHECK_EQ(maskDurations(s), maskDurations(first + last));
    ECO_CHECK_EQ(capture(RunConfig::Report::Json, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }),
                 readFile(goldenDir() / "elm-test-rs" / "json-filter-none.out"));
    CrashReport c;
    c.labels = {"t \"q\"", "outer"};
    c.description = "timed out after 1 s\n\ttab \x01 é";
    c.durationMs = 1000.5;
    ECO_CHECK_EQ(capture(RunConfig::Report::Json, dir.path(), [&](Reporter& r, const RunInfo&) { r.crash(c); }),
                 std::string("{\"event\":\"testCompleted\",\"status\":\"fail\",\"labels\":[\"outer\",\"t \\\"q\\\"\"],"
                             "\"failures\":[{\"given\":null,\"message\":\"timed out after 1 s\\n\\ttab \\u0001 é\","
                             "\"reason\":{\"type\":\"Custom\",\"data\":\"timed out after 1 s\\n\\ttab \\u0001 é\"}}],"
                             "\"distributionReports\":[{\"type\":\"NoDistribution\",\"data\":null}],"
                             "\"duration\":\"1000.5\"}\n"));
    RunTotals only;
    only.kind = RunKind::Only;
    ECO_CHECK(capture(RunConfig::Report::Json, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(only); })
                  .find("\"autoFail\":\"Test.only was used\"") != std::string::npos);
}

ECO_UNIT_TEST("report: junit framing, spooling and crash test case") {
    TempDir dir("junit");
    const std::string golden = readFile(goldenDir() / "elm-test-rs" / "junit.out");
    // The golden body, fed back as the worker's per-test texts, comes out framed as elm-test-rs frames it.
    const std::size_t bodyFrom = golden.find("\n<testcase") + 1;
    const std::size_t bodyTo = golden.rfind("\n</testsuite>");
    const std::string body = golden.substr(bodyFrom, bodyTo - bodyFrom);
    std::vector<std::string> cases;
    for (std::size_t at = 0; at < body.size();) {
        std::size_t next = body.find("\n<testcase", at);
        if (next == std::string::npos) {
            next = body.size();
        }
        cases.push_back(body.substr(at, next - at));
        at = next + 1;
    }
    ECO_CHECK_EQ(cases.size(), std::size_t{13});
    const std::string s = capture(RunConfig::Report::Junit, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        for (const std::string& c : cases) {
            r.result(c);
        }
        r.end(goldenTotals());
    });
    ECO_CHECK_EQ(maskDurations(asElmTestRs(s)), maskDurations(golden));
    ECO_CHECK(fs::exists(dir.path() / "junit.body"));
    std::string emptyGolden = readFile(goldenDir() / "elm-test-rs" / "junit-filter-none.out");
    ECO_CHECK_EQ(asElmTestRs(capture(RunConfig::Report::Junit, dir.path(),
                                     [](Reporter& r, const RunInfo&) { r.end({}); })),
                 emptyGolden);
    CrashReport c;
    c.labels = {"name", "mid", "Outer"};
    c.description = "crashed (SIGSEGV; a stack overflow is the usual cause)";
    c.logs = {"a\n", "b\n"};
    c.durationMs = 12;
    const std::string crash = capture(RunConfig::Report::Junit, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.crash(c);
        RunTotals t;
        t.failed = 1;
        t.results = 1;
        t.durationMs = 12;
        r.end(t);
    });
    ECO_CHECK_EQ(crash, std::string("<?xml version=\"1.0\"?>\n<testsuite errors=\"0\" failures=\"1\" hostname=\"localhost\" "
                                    "name=\"eco-test\" skipped=\"0\" tests=\"1\" time=\"0.012\">\n<testcase "
                                    "classname=\"Outer > mid\" name=\"name\" system-out=\"a\n\nb\n\" time=\"0.012\">\n"
                                    "<failure message=\"crashed (SIGSEGV; a stack overflow is the usual cause)\">"
                                    "</failure>\n</testcase>\n</testsuite>"));
}

ECO_UNIT_TEST("report: exercism framing, re-indenting and crash object") {
    TempDir dir("exercism");
    const std::string golden = readFile(goldenDir() / "elm-test-rs" / "exercism.out");
    // Cut the golden "tests" array back into per-test objects as the worker renders them (depth 0).
    const std::size_t from = golden.find("\"tests\": [\n") + std::string("\"tests\": [\n").size();
    const std::size_t to = golden.rfind("\n  ]\n}");
    const std::string body = golden.substr(from, to - from);
    std::vector<std::string> objects;
    std::string current;
    std::size_t at = 0;
    while (at < body.size()) {
        std::size_t nl = body.find('\n', at);
        if (nl == std::string::npos) {
            nl = body.size();
        }
        std::string lineText = body.substr(at, nl - at);
        at = nl + 1;
        lineText = lineText.substr(std::min<std::size_t>(4, lineText.size()));  // Undo the re-indent.
        if (lineText == "},") {
            objects.push_back(current + "}");
            current.clear();
            continue;
        }
        current += lineText + (lineText == "}" ? "" : "\n");
    }
    objects.push_back(current);
    ECO_CHECK_EQ(objects.size(), std::size_t{13});
    const std::string s = capture(RunConfig::Report::Exercism, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        for (const std::string& o : objects) {
            r.result(o);
        }
        r.end(goldenTotals());
    });
    ECO_CHECK_EQ(s, golden);
    ECO_CHECK_EQ(capture(RunConfig::Report::Exercism, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }),
                 readFile(goldenDir() / "elm-test-rs" / "exercism-filter-none.out"));
    RunTotals invalid;
    invalid.invalid = std::string("no");
    ECO_CHECK_EQ(capture(RunConfig::Report::Exercism, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(invalid); }),
                 std::string("{\n  \"version\": 3,\n  \"status\": \"error\",\n  \"message\": \"no\"\n}"));
    CrashReport c;
    c.labels = {"4", "task", "Exercise"};
    c.description = "crashed: Debug.todo";
    const std::string crash = capture(RunConfig::Report::Exercism, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.crash(c);
        RunTotals t;
        t.failed = 1;
        t.results = 1;
        r.end(t);
    });
    ECO_CHECK_EQ(crash, std::string("{\n  \"version\": 3,\n  \"status\": \"fail\",\n  \"tests\": [\n    {\n"
                                    "      \"name\": \"task > 4\",\n      \"task_id\": 4,\n      \"status\": \"fail\",\n"
                                    "      \"message\": \"\\n    crashed: Debug.todo\\n\\n\",\n      \"output\": null,\n"
                                    "      \"test_code\": null\n    }\n  ]\n}"));
}

ECO_UNIT_TEST("report: text helpers") {
    ECO_CHECK_EQ(indentLines("a\nb"), std::string("    a\n    b"));
    ECO_CHECK_EQ(indentLines(""), std::string("    "));
    ECO_CHECK_EQ(debugToStringString("a\"b\\c\n\t\r\v"), std::string("\"a\\\"b\\\\c\\n\\t\\r\\v\""));
    ECO_CHECK_EQ(splitLogLines("a\nb\nc").size(), std::size_t{3});
    ECO_CHECK_EQ(splitLogLines("a\n").size(), std::size_t{1});
    ECO_CHECK(splitLogLines("").empty());
    ECO_CHECK(elmStringToInt("12") == std::optional<long long>(12));
    ECO_CHECK(elmStringToInt("-3") == std::optional<long long>(-3));
    ECO_CHECK(!elmStringToInt("1a").has_value());
    ECO_CHECK(!elmStringToInt("-").has_value());
    ECO_CHECK(!elmStringToInt("").has_value());
    ECO_CHECK_EQ(consoleFailureLabels({}, false), std::string());
    ECO_CHECK_EQ(consoleFailureLabels({"t", "m", "o"}, false), std::string("↓ o\n↓ m\n✗ t\n"));
}
