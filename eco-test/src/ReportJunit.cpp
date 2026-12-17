//===- ReportJunit.cpp - elm-test-runner's Junit reporter --------------------===//
//
// elm-test-runner 6.0.0 `Reporter/Junit.elm`, written only at the end:
//
//   <?xml version="1.0"?>
//   <testsuite errors="0" failures="F" hostname="localhost" name="eco-test" skipped="0|1" tests="N" time="S">
//   <testcase ...>...</testcase>          (one per result, "\n"-separated)
//   </testsuite>                          (no trailing newline)
//
// and `<testsuite ...></testsuite>` on one line for zero tests. Attributes are in name order (a `Dict`). Their values
// are escaped (`xmlAttributeValue`), here and in the worker's `XmlEncode`: elm-test-runner does not escape them, so a
// label or message with `<`, `&` or `"` gives invalid XML under elm-test-rs; eco-test's report is always
// well-formed (a deliberate difference, 2026-12-17). The test cases are the worker's text (a crash record's is
// written here), spooled to `junit.body` because the `<testsuite>` attributes are known only at the end.
//
//===----------------------------------------------------------------------===//

#include "Report.hpp"
#include "ReportFactories.hpp"

#include <iostream>

namespace Elm::EcoTest {

namespace {

/**
 * The junit reporter.
 */
class JunitReporter final : public Reporter {
public:
    explicit JunitReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override { spool_.setPath(info.resultsDir / "junit.body"); }

    void result(std::string_view text) override {
        if (!spool_.empty()) {
            spool_.append("\n");
        }
        spool_.append(text);
    }

    void crash(const CrashReport& crash) override {
        // classAndName: the innermost label is the name, the others (outermost first) joined by " > ".
        std::string classname;
        std::string name;
        if (!crash.labels.empty()) {
            name = crash.labels[0];
            for (std::size_t i = crash.labels.size(); i-- > 1;) {
                if (!classname.empty() || i + 1 != crash.labels.size()) {
                    classname += " > ";
                }
                classname += crash.labels[i];
            }
        }
        std::string systemOut;
        for (std::size_t i = 0; i < crash.logs.size(); ++i) {
            if (i > 0) {
                systemOut += "\n";
            }
            systemOut += crash.logs[i];
        }
        result("<testcase classname=\"" + xmlAttributeValue(classname) + "\" name=\"" + xmlAttributeValue(name) +
               "\" system-out=\"" + xmlAttributeValue(systemOut) + "\" time=\"" +
               jsNumberToString(crash.durationMs / 1000) + "\">\n<failure message=\"" +
               xmlAttributeValue(crash.description) + "\"></failure>\n</testcase>");
    }

    bool end(const RunTotals& t) override {
        const bool skipped = !t.invalid && t.kind != RunKind::Plain;
        out_.write("<?xml version=\"1.0\"?>\n<testsuite errors=\"0\" failures=\"" + std::to_string(t.failed) +
                   "\" hostname=\"localhost\" name=\"eco-test\" skipped=\"" + (skipped ? "1" : "0") + "\" tests=\"" +
                   std::to_string(t.results) + "\" time=\"" + jsNumberToString(t.durationMs / 1000) + "\">");
        if (!spool_.empty()) {
            out_.write("\n");
            std::string error;
            if (!spool_.copyTo(out_, error)) {
                out_.flush();
                std::cerr << "eco-test: " << error << "\n";
                return false;
            }
            out_.write("\n");
        }
        out_.write("</testsuite>");
        return true;
    }

private:
    OutputSink& out_;  // Where the report goes.
    Spool spool_;      // The test cases.
};

} // namespace

std::unique_ptr<Reporter> makeJunitReporter(OutputSink& out) { return std::make_unique<JunitReporter>(out); }

} // namespace Elm::EcoTest
