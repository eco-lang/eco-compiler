//===- ReportTest.cpp - Tests of the reporters' C++-rendered parts -------------===//
//
// A report of eco-test is written partly by the workers, the processes that run the tests, and partly by the
// supervisor in C++. The workers render the text of most results. The C++ code writes the beginning and the end of the
// report, the results of tests that crashed or ran out of time, and the `-v` listing. These tests check the C++ parts
// on their own. Without them, a report that a tool cannot parse, or one with wrong totals, could go unnoticed until a
// whole run is made.
//
// Most cases drive a `Reporter` directly, let it write to a file in a temporary directory, read the file back, and
// check the text with the help of ReportCheck.hpp. No worker runs. Where a case needs text that a worker would render,
// it uses a string written here, so it does not show that a worker writes such text. The totals and labels are also
// made up here.
//
// What the tests establish:
//
//   - `jsNumberToString` gives the expected text for 22 finite values, among them -0, the smallest and the largest
//     positive double and values around the limits for an exponent, and for NaN and both infinities.
//   - `compareUtf16` puts a character above U+FFFF before U+E000, and gives the right result for four pairs of short
//     strings. `compareListing` puts a test before a group of its level, orders two tests of a group by label when
//     only the first has passed, and gives 0 for an entry and itself.
//   - `writeListing` gives the same text whether it sorts in memory or through files, and leaves no `listing-run-0`
//     behind. The label of each of the 12 tests that passed or failed is on exactly one line of its own. Without label
//     and indentation, the lines of the passing tests are all alike, those of the failing tests are all alike, and the
//     two differ.
//   - The console report, with and without colour, gives the number of tests, the seed, the fuzz count and the three
//     totals. The rest is checked without colour: the summary of a run with no failure names `Test.only` or
//     `Test.skip` if that was used, a run without results gets no count of passed tests, and an invalid run gets the
//     reason.
//   - A crashed test's description and log line, and the label of the outer of its two groups, are in the console and
//     consoleDebug reports.
//   - The consoleDebug report gives the number of tests, the seed, the fuzz count and the totals of passed and failed
//     tests, and for a run without results both totals as 0.
//   - The json report has a `runStart`, a `testCompleted` for a crash and a `runComplete`, each on a line that parses,
//     with the members checked below. A run without results that never began gives `runComplete` alone, and
//     `autoFail` is null for a plain run and a fixed text for `Test.only`.
//   - The junit report parses with `readXml`, which is not a full check of well-formed XML. Its attributes
//     `tests`, `failures`, `errors` and `skipped` have the expected values, and there is a `testcase` for each of three
//     results. The crashed test's name, groups, description and logs read back unescaped as expected. Without results
//     the suite is empty, and `Test.only` makes `skipped` 1.
//   - The exercism report is one JSON document of version 3 with an object for each of three results, all with the
//     same six members. The members of the crashed test are checked, except that `test_code` need only be there.
//     Without results `tests` is empty, and an invalid run gives the status `error` and the reason.
//   - The text helpers give the expected results for the inputs tried, which for `debugToStringString` and
//     `xmlAttributeValue` is one each. For `splitLogLines` only the number of lines is checked, and for
//     `consoleFailureLabels`, without colour, only that the labels are there or the result is empty.
//
// Among what is not tested: the order, indentation and group lines of the listing, and the line of a todo in it; that
// a crashed test's own label is in the console reports, because the label checked is also a word of the description;
// that the coloured report has escape sequences, since they are removed before the checks; the layout of the console
// reports; an output or a spool file that cannot be written; and whether the reports agree with those of elm-test-rs,
// whose formats they follow. SupervisorTest.cpp checks the reports of whole runs, with a fake worker.
//
//===----------------------------------------------------------------------===//

#include "ExternalSort.hpp"
#include "Report.hpp"
#include "ReportCheck.hpp"
#include "TestSupport.hpp"
#include "UnitTest.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

using namespace Elm::EcoTest;
using namespace Elm::EcoTest::TestSupport;
using namespace Elm::EcoTest::ReportCheck;
namespace fs = std::filesystem;

namespace {

/// Returns the totals of a made-up run with 13 results: 6 passed, 6 failed and 1 todo.
RunTotals fixtureTotals() {
    RunTotals t;
    t.passed = 6;
    t.failed = 6;
    t.todo = 1;
    t.results = 13;
    t.durationMs = 7.25;
    return t;
}

/// Calls `f` with a new reporter for the format `report`, and returns everything the reporter wrote.
///
/// `f` is called once, as `f(reporter, info)`. `capture` itself calls neither `begin` nor `end` on the reporter. `info`
/// describes a run of 13 tests with seed 7 and fuzz count 100. `f` may change it before passing it on. Both arguments
/// are gone when this returns. `dir` must be an existing directory. The reporter may create files in it, and `out.txt`
/// there is replaced. A failure to open or write it is not reported.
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
    // Each value with the text that JavaScript's `String(value)` should give for it.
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
    // `leaf` is a test in the group `Fixture`, and `group` is a test in a group inside it. The labels alone would put
    // `group` first.
    ListingEntry leaf{{"Fixture", "zzz"}, true};
    ListingEntry group{{"Fixture", "aaa", "inner"}, true};
    ECO_CHECK(compareListing(leaf, group) < 0);
    ECO_CHECK(compareListing(group, leaf) > 0);
    ListingEntry top{{"Fixture"}, false};  // As for a todo in the group `Fixture`, which has only the group's label.
    ECO_CHECK(compareListing(top, leaf) < 0);
    ListingEntry a{{"G", "a"}, true};
    ListingEntry b{{"G", "b"}, false};
    ECO_CHECK(compareListing(a, b) < 0);
    ECO_CHECK(compareListing(a, a) == 0);
}

ECO_UNIT_TEST("report: the -v listing names every test once with its outcome, however little memory the sort has") {
    TempDir dir("listing");
    // The status and the labels, innermost first, of each test. The order is not that of the listing.
    const std::vector<std::pair<std::string, std::vector<std::string>>> records = {
        {"pass", {"passes", "Fixture"}},
        {"fail", {"fails on equality", "Fixture"}},
        {"fail", {"fails with a message", "Fixture"}},
        {"fail", {"logs then fails", "Fixture"}},
        {"pass", {"logs then passes", "Fixture"}},
        {"todo", {"Fixture"}},
        {"pass", {"inner passes", "nested", "Fixture"}},
        {"fail", {"inner fails <xml> & 'quotes'", "nested", "Fixture"}},
        {"pass", {"deepest passes", "deeper", "nested", "Fixture"}},
        {"pass", {"fuzz passes", "Fixture"}},
        {"fail", {"fuzz fails on every input", "Fixture"}},
        {"fail", {"list differs", "Fixture"}},
        {"pass", {"ünïcödé → label 🎉", "Fixture"}},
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
    std::string first;  // The listing made with the first cap.
    // The first cap is large enough to sort in memory. The second makes runs of a few tests, the third one run a test.
    for (std::size_t cap : {std::size_t{64} * 1024 * 1024, std::size_t{300}, std::size_t{1}}) {
        const fs::path outPath = dir.path() / "listing.txt";
        {
            FdFile file(outPath);
            OutputSink sink(file.fd());
            std::string error;
            ECO_CHECK(writeListing(dir.path() / "records.jsonl", dir.path(), false, sink, error, cap));
            ECO_CHECK_EQ(error, std::string());
        }
        const std::string listing = readFile(outPath);
        if (first.empty()) {
            first = listing;
        }
        ECO_CHECK_EQ(listing, first);
        ECO_CHECK(!fs::exists(dir.path() / "listing-run-0"));
    }
    // A test's label can be part of another label, as "passes" is of "fuzz passes". So a line counts as the test's only
    // if it holds the label and no longer label that contains it. The todo has no label of its own and is left out.
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < first.size();) {
        const std::size_t nl = std::min(first.find('\n', at), first.size());
        lines.push_back(first.substr(at, nl - at));
        at = nl + 1;
    }
    std::set<std::string> allLabels;
    for (const auto& r : records) {
        allLabels.insert(r.second.begin(), r.second.end());
    }
    std::map<std::string, std::set<std::string>> shapes;  // By status, the tests' lines without label and indentation.
    for (const auto& [status, labels] : records) {
        if (status == "todo") {
            continue;
        }
        const std::string& label = labels[0];
        std::vector<std::string> found;
        for (const std::string& l : lines) {
            if (l.find(label) == std::string::npos) {
                continue;
            }
            bool longer = false;
            for (const std::string& other : allLabels) {
                longer = longer || (other.size() > label.size() && other.find(label) != std::string::npos &&
                                    l.find(other) != std::string::npos);
            }
            if (!longer) {
                found.push_back(l);
            }
        }
        ECO_CHECK_EQ(found.size(), std::size_t{1});
        if (found.size() == 1) {
            std::string shape = found[0];
            shape.erase(shape.find(label), label.size());
            shape.erase(0, shape.find_first_not_of(' '));
            shapes[status].insert(shape);
        }
    }
    ECO_CHECK_EQ(shapes["pass"].size(), std::size_t{1});
    ECO_CHECK_EQ(shapes["fail"].size(), std::size_t{1});
    ECO_CHECK(shapes["pass"] != shapes["fail"]);
}

ECO_UNIT_TEST("report: the console banner and summary give the run's facts (monochrome and colour)") {
    TempDir dir("console");
    for (RunConfig::Report report : {RunConfig::Report::ConsoleNoColor, RunConfig::Report::ConsoleColor}) {
        const std::string out = stripAnsi(capture(report, dir.path(), [](Reporter& r, const RunInfo& i) {
            r.begin(i);
            r.end(fixtureTotals());
        }));
        ECO_CHECK(out.find("13") != std::string::npos);
        ECO_CHECK(out.find("--seed 7") != std::string::npos);
        ECO_CHECK(out.find("--fuzz 100") != std::string::npos);
        ECO_CHECK_EQ(consoleCount(out, "Passed"), 6LL);
        ECO_CHECK_EQ(consoleCount(out, "Failed"), 6LL);
        ECO_CHECK_EQ(consoleCount(out, "Todo"), 1LL);
    }
    // Returns the summary of a run of `kind` with one passed test, `todo` todos and no failure.
    auto summary = [&](RunKind kind, uint64_t todo) {
        RunTotals t;
        t.kind = kind;
        t.todo = todo;
        t.passed = 1;
        t.results = 1 + todo;
        return capture(RunConfig::Report::ConsoleNoColor, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(t); });
    };
    ECO_CHECK_EQ(consoleCount(summary(RunKind::Plain, 0), "Failed"), 0LL);
    ECO_CHECK_EQ(consoleCount(summary(RunKind::Plain, 3), "Todo"), 3LL);
    ECO_CHECK(summary(RunKind::Only, 0).find("Test.only") != std::string::npos);
    ECO_CHECK(summary(RunKind::Skipping, 0).find("Test.skip") != std::string::npos);
    // For a run without results the reporter writes no summary, so there is no count to find.
    ECO_CHECK_EQ(consoleCount(capture(RunConfig::Report::ConsoleNoColor, dir.path(),
                                      [](Reporter& r, const RunInfo&) { r.end({}); }),
                              "Passed"),
                 -1LL);
    RunTotals invalid;
    invalid.invalid = std::string("bad reason");
    ECO_CHECK(capture(RunConfig::Report::ConsoleNoColor, dir.path(), [&](Reporter& r, const RunInfo&) {
                  r.end(invalid);
              }).find("bad reason") != std::string::npos);
}

ECO_UNIT_TEST("report: a crash record in the console layouts names the test, its message and its logs") {
    TempDir dir("crash");
    CrashReport c;
    c.labels = {"three", "", "plain"};  // Innermost first. The inner of the two groups has an empty label.
    c.description = "crashed: Debug.todo\n\nDebug.todo: crash in three";
    c.logs = {"before: 1\n"};
    c.durationMs = 2.5;
    for (RunConfig::Report report :
         {RunConfig::Report::ConsoleNoColor, RunConfig::Report::ConsoleColor, RunConfig::Report::ConsoleDebug}) {
        const std::string out =
            stripAnsi(capture(report, dir.path(), [&](Reporter& r, const RunInfo&) { r.crash(c); }));
        ECO_CHECK(out.find("three") != std::string::npos);
        ECO_CHECK(out.find("plain") != std::string::npos);
        ECO_CHECK(out.find("crashed: Debug.todo") != std::string::npos);
        ECO_CHECK(out.find("Debug.todo: crash in three") != std::string::npos);
        ECO_CHECK(out.find("before: 1") != std::string::npos);
    }
}

ECO_UNIT_TEST("report: the consoleDebug banner and summary give the run's facts") {
    TempDir dir("debug");
    const std::string out = capture(RunConfig::Report::ConsoleDebug, dir.path(), [](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.end(fixtureTotals());
    });
    ECO_CHECK(out.find("13") != std::string::npos);
    ECO_CHECK(out.find("--seed 7") != std::string::npos);
    ECO_CHECK(out.find("--fuzz 100") != std::string::npos);
    ECO_CHECK_EQ(consoleCount(out, "Passed"), 6LL);
    ECO_CHECK_EQ(consoleCount(out, "Failed"), 6LL);
    // Unlike the console report, this one has a summary even without results.
    const std::string empty =
        capture(RunConfig::Report::ConsoleDebug, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); });
    ECO_CHECK_EQ(consoleCount(empty, "Passed"), 0LL);
    ECO_CHECK_EQ(consoleCount(empty, "Failed"), 0LL);
}

ECO_UNIT_TEST("report: json events are JSON lines with elm-test-rs's fields") {
    TempDir dir("json");
    CrashReport c;
    c.labels = {"t \"q\" <x> & 'y'", "outer"};
    c.description = "timed out after 1 s\n\ttab \x01 é \"quoted\" \\";
    c.durationMs = 1000.5;
    const fs::path testFile = fixtureDir() / "tests" / "FixtureTests.elm";
    const std::string s = capture(RunConfig::Report::Json, dir.path(), [&](Reporter& r, RunInfo& i) {
        i.paths = {testFile.string()};
        r.begin(i);
        r.crash(c);
        r.end(fixtureTotals());
    });
    const Ndjson report = readNdjson(s);
    ECO_CHECK_EQ(report.errors.size(), std::size_t{0});
    for (const std::string& e : report.errors) {
        std::cerr << "      " << e << "\n";
    }
    ECO_CHECK_EQ(report.lines.size(), std::size_t{3});
    if (report.lines.size() == 3) {
        // The numbers in this event are strings.
        const Document& start = report.lines[0]->doc;
        ECO_CHECK(stringMember(start, start.root(), "event") == std::optional<std::string>("runStart"));
        ECO_CHECK(stringMember(start, start.root(), "testCount") == std::optional<std::string>("13"));
        ECO_CHECK(stringMember(start, start.root(), "initialSeed") == std::optional<std::string>("7"));
        ECO_CHECK(stringMember(start, start.root(), "fuzzRuns") == std::optional<std::string>("100"));
        ECO_CHECK(stringsMember(start, start.root(), "globs").has_value());
        ECO_CHECK(stringsMember(start, start.root(), "paths") ==
                  std::optional<std::vector<std::string>>(std::vector<std::string>{testFile.string()}));
        // The report has the labels outermost first, while `CrashReport` has them innermost first.
        const Document& done = report.lines[1]->doc;
        const Node& ev = done.root();
        ECO_CHECK(stringMember(done, ev, "event") == std::optional<std::string>("testCompleted"));
        ECO_CHECK(stringMember(done, ev, "status") == std::optional<std::string>("fail"));
        ECO_CHECK(stringsMember(done, ev, "labels") ==
                  std::optional<std::vector<std::string>>(std::vector<std::string>{"outer", c.labels[0]}));
        ECO_CHECK(stringMember(done, ev, "duration").has_value());
        const Node* dist = member(done, ev, "distributionReports");
        ECO_CHECK(dist && dist->type == Type::Array);
        const Node* failures = member(done, ev, "failures");
        ECO_CHECK(failures && elements(done, *failures).size() == 1);
        if (failures && elements(done, *failures).size() == 1) {
            const Node& f = *elements(done, *failures)[0];
            const Node* given = member(done, f, "given");
            ECO_CHECK(given && given->type == Type::Null);
            ECO_CHECK(stringMember(done, f, "message") == std::optional<std::string>(c.description));
            const Node* reason = member(done, f, "reason");
            ECO_CHECK(reason && stringMember(done, *reason, "type") == std::optional<std::string>("Custom"));
            ECO_CHECK(reason && stringMember(done, *reason, "data") == std::optional<std::string>(c.description));
        }
        const Document& end = report.lines[2]->doc;
        ECO_CHECK(stringMember(end, end.root(), "event") == std::optional<std::string>("runComplete"));
        ECO_CHECK(stringMember(end, end.root(), "passed") == std::optional<std::string>("6"));
        ECO_CHECK(stringMember(end, end.root(), "failed") == std::optional<std::string>("6"));
        ECO_CHECK(stringMember(end, end.root(), "duration").has_value());
        const Node* autoFail = member(end, end.root(), "autoFail");
        ECO_CHECK(autoFail && autoFail->type == Type::Null);
    }
    // A run that the workers announce to have no tests gets no `begin`.
    const Ndjson empty = readNdjson(
        capture(RunConfig::Report::Json, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }));
    ECO_CHECK(empty.errors.empty() && empty.lines.size() == 1);
    if (empty.lines.size() == 1) {
        const Document& d = empty.lines[0]->doc;
        ECO_CHECK(stringMember(d, d.root(), "event") == std::optional<std::string>("runComplete"));
        ECO_CHECK(stringMember(d, d.root(), "passed") == std::optional<std::string>("0"));
    }
    RunTotals only;
    only.kind = RunKind::Only;
    const Ndjson onlyReport = readNdjson(
        capture(RunConfig::Report::Json, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(only); }));
    ECO_CHECK(onlyReport.errors.empty() && onlyReport.lines.size() == 1);
    if (onlyReport.lines.size() == 1) {
        const Document& d = onlyReport.lines[0]->doc;
        ECO_CHECK(stringMember(d, d.root(), "autoFail") == std::optional<std::string>("Test.only was used"));
    }
}

ECO_UNIT_TEST("report: junit is well-formed XML with a testcase per result, failures where expected") {
    TempDir dir("junit");
    // Two test cases in the form a worker renders, with the attribute values already escaped. The reporter escapes
    // those of the crash itself. Its labels, description and logs have between them all five characters XML reserves.
    const std::string passing =
        "<testcase classname=\"Fixture\" name=\"passes\" system-out=\"\" time=\"0.001\"></testcase>";
    const std::string failing =
        "<testcase classname=\"Fixture &gt; nested\" name=\"a &lt;b&gt; &amp; &apos;c&apos;\" system-out=\"\" "
        "time=\"0.001\">\n<failure message=\"a &quot;quoted&quot;&#10;message\"></failure>\n</testcase>";
    CrashReport c;
    c.labels = {"name <xml> & 'quotes' \"dq\"", "mid", "Outer"};
    c.description = "crashed (SIGSEGV; <a> & \"b\")";
    c.logs = {"a < b\n", "c & d\n"};
    c.durationMs = 12;
    RunTotals t;
    t.failed = 2;
    t.passed = 1;
    t.results = 3;
    t.durationMs = 14;
    const std::string s = capture(RunConfig::Report::Junit, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.result(passing);
        r.result(failing);
        r.crash(c);
        r.end(t);
    });
    // The reporter collects the test cases in this file until the end, and does not remove it.
    ECO_CHECK(fs::exists(dir.path() / "junit.body"));
    const Xml xml = readXml(s);
    ECO_CHECK_EQ(xml.error, std::string());
    if (xml.ok()) {
        const XmlElement& suite = xml.root;
        ECO_CHECK_EQ(suite.name, std::string("testsuite"));
        ECO_CHECK(suite.attribute("tests") == std::optional<std::string>("3"));
        ECO_CHECK(suite.attribute("failures") == std::optional<std::string>("2"));
        ECO_CHECK(suite.attribute("errors") == std::optional<std::string>("0"));
        ECO_CHECK(suite.attribute("skipped") == std::optional<std::string>("0"));
        ECO_CHECK(suite.attribute("time").has_value());
        const auto cases = suite.childrenNamed("testcase");
        ECO_CHECK_EQ(cases.size(), std::size_t{3});
        if (cases.size() == 3) {
            ECO_CHECK(cases[0]->childrenNamed("failure").empty());
            ECO_CHECK_EQ(cases[1]->childrenNamed("failure").size(), std::size_t{1});
            const XmlElement& crash = *cases[2];
            ECO_CHECK(crash.attribute("name") == std::optional<std::string>(c.labels[0]));
            ECO_CHECK(crash.attribute("classname") == std::optional<std::string>("Outer > mid"));
            ECO_CHECK(crash.attribute("system-out") == std::optional<std::string>("a < b\n\nc & d\n"));
            ECO_CHECK(crash.attribute("time").has_value());
            const auto failure = crash.childrenNamed("failure");
            ECO_CHECK_EQ(failure.size(), std::size_t{1});
            if (failure.size() == 1) {
                ECO_CHECK(failure[0]->attribute("message") == std::optional<std::string>(c.description));
            }
        }
    }
    const Xml empty =
        readXml(capture(RunConfig::Report::Junit, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }));
    ECO_CHECK_EQ(empty.error, std::string());
    ECO_CHECK(empty.root.attribute("tests") == std::optional<std::string>("0"));
    ECO_CHECK(empty.root.childrenNamed("testcase").empty());
    RunTotals only;
    only.kind = RunKind::Only;
    const Xml onlyXml =
        readXml(capture(RunConfig::Report::Junit, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(only); }));
    ECO_CHECK(onlyXml.root.attribute("skipped") == std::optional<std::string>("1"));
}

ECO_UNIT_TEST("report: exercism is one JSON document with the test runner interface's fields") {
    TempDir dir("exercism");
    // Two objects in the form a worker renders, starting at the left margin. The reporter writes that of the crash.
    const std::string passing = "{\n  \"name\": \"passes\",\n  \"task_id\": null,\n  \"status\": \"pass\",\n"
                                "  \"message\": null,\n  \"output\": null,\n  \"test_code\": null\n}";
    const std::string failing = "{\n  \"name\": \"nested > fails\",\n  \"task_id\": 2,\n  \"status\": \"fail\",\n"
                                "  \"message\": \"\\n    1\\n\\n\",\n  \"output\": \"log\\n\",\n"
                                "  \"test_code\": null\n}";
    CrashReport c;
    c.labels = {"4", "task \"x\"", "Exercise"};
    c.description = "crashed: Debug.todo";
    c.logs = {"before\n"};
    RunTotals t;
    t.failed = 2;
    t.passed = 1;
    t.results = 3;
    const std::string s = capture(RunConfig::Report::Exercism, dir.path(), [&](Reporter& r, const RunInfo& i) {
        r.begin(i);
        r.result(passing);
        r.result(failing);
        r.crash(c);
        r.end(t);
    });
    ECO_CHECK(fs::exists(dir.path() / "exercism.body"));
    const Json json = readJson(s);
    ECO_CHECK_EQ(json.error, std::string());
    if (json.ok()) {
        const Document& d = json.doc;
        const Node* version = member(d, d.root(), "version");
        ECO_CHECK(version && version->type == Type::Int && version->integer == 3);
        ECO_CHECK(stringMember(d, d.root(), "status") == std::optional<std::string>("fail"));
        const Node* tests = member(d, d.root(), "tests");
        ECO_CHECK(tests && tests->type == Type::Array);
        const std::vector<const Node*> objects = tests ? elements(d, *tests) : std::vector<const Node*>{};
        ECO_CHECK_EQ(objects.size(), std::size_t{3});
        for (const Node* o : objects) {
            for (const char* field : {"name", "task_id", "status", "message", "output", "test_code"}) {
                ECO_CHECK(member(d, *o, field) != nullptr);
            }
        }
        if (objects.size() == 3) {
            ECO_CHECK(stringMember(d, *objects[0], "status") == std::optional<std::string>("pass"));
            ECO_CHECK(stringMember(d, *objects[1], "status") == std::optional<std::string>("fail"));
            const Node& crash = *objects[2];
            // The name leaves out the outermost label. The task id is the innermost label that is an integer.
            ECO_CHECK(stringMember(d, crash, "name") == std::optional<std::string>("task \"x\" > 4"));
            const Node* taskId = member(d, crash, "task_id");
            ECO_CHECK(taskId && taskId->type == Type::Int && taskId->integer == 4);
            ECO_CHECK(stringMember(d, crash, "status") == std::optional<std::string>("fail"));
            const std::optional<std::string> message = stringMember(d, crash, "message");
            ECO_CHECK(message && message->find(c.description) != std::string::npos);
            ECO_CHECK(stringMember(d, crash, "output") == std::optional<std::string>("before\n"));
        }
    }
    const Json empty =
        readJson(capture(RunConfig::Report::Exercism, dir.path(), [](Reporter& r, const RunInfo&) { r.end({}); }));
    ECO_CHECK(empty.ok());
    if (empty.ok()) {
        const Node* tests = member(empty.doc, empty.doc.root(), "tests");
        ECO_CHECK(tests && tests->type == Type::Array && tests->count == 0);
    }
    RunTotals invalid;
    invalid.invalid = std::string("no \"tests\"");
    const Json bad = readJson(
        capture(RunConfig::Report::Exercism, dir.path(), [&](Reporter& r, const RunInfo&) { r.end(invalid); }));
    ECO_CHECK(bad.ok());
    if (bad.ok()) {
        ECO_CHECK(stringMember(bad.doc, bad.doc.root(), "status") == std::optional<std::string>("error"));
        ECO_CHECK(stringMember(bad.doc, bad.doc.root(), "message") == std::optional<std::string>(*invalid.invalid));
    }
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
    ECO_CHECK_EQ(xmlAttributeValue("a<b>&\"c\" 'd'\n\t\x01é"),
                 std::string("a&lt;b&gt;&amp;&quot;c&quot; &apos;d&apos;&#10;&#9;\xEF\xBF\xBDé"));
    const std::string header = consoleFailureLabels({"test", "middle", "outer"}, false);
    ECO_CHECK(header.find("test") != std::string::npos && header.find("middle") != std::string::npos &&
              header.find("outer") != std::string::npos);
}
