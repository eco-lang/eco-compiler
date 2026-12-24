//===- ReportJunit.cpp - The junit report -----------------------------------===//
//
// This report is for tools, such as CI systems, that read test results as JUnit XML. It is one document:
//
//   <?xml version="1.0"?>
//   <testsuite errors="0" failures="F" hostname="localhost" name="eco-test" skipped="K" tests="N" time="S">
//   <testcase ...>...</testcase>
//   </testsuite>
//
// There is one `testcase` element for each result, in the order the results arrive, with a line feed between two of
// them. The document does not end in a line feed. Without results, `</testsuite>` follows the opening tag on the same
// line.
//
// Some of the attributes of `testsuite` mean less, or something else, than their names suggest:
//
//   - `tests` is the number of results.
//   - `failures` is the number of failed results, among them the tests that crashed or ran out of time. A result that
//     has only a todo is not counted, although its `testcase` holds a `failure` element too.
//   - `errors` is always 0.
//   - `skipped` is not a number of tests. It is 1 if `RunTotals::kind` says that the run was narrowed down, with
//     `Test.only` or `Test.skip`, and otherwise 0. It is also 0 if the tests were invalid, and nothing in the document
//     tells of that.
//   - `time` is the sum of the durations of the tests, in seconds.
//
// These totals are known only when the run ends, but they come before the test cases. So the test cases wait in a
// `Spool`, the file `junit.body` in the results directory, and the whole document is written at the end.
//
// The report is written in two languages. The workers render the `testcase` elements of the results they report, with
// the Elm module `Eco.Test.Internal.Reporter.Junit` of `eco-test/package`. The code here writes the rest, among it
// the `testcase` elements of tests that crashed or ran out of time. The Elm module also has code for the `testsuite`
// element, which the workers do not use. The C++ code repeats the module's form by hand, with the attributes of an
// element in the order of their names, so the two must be kept in step. The name of the suite is different on
// purpose. Both languages escape the attribute values, as `xmlAttributeValue` in Report.hpp describes.
//
//===----------------------------------------------------------------------===//

#include "Report.hpp"
#include "ReportFactories.hpp"

#include <iostream>

namespace Elm::EcoTest {

namespace {

/// The reporter for the `junit` format.
class JunitReporter final : public Reporter {
public:
    /// Creates a reporter that writes to `out`, which must outlive it.
    explicit JunitReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override { spool_.setPath(info.resultsDir / "junit.body"); }

    void result(std::string_view text) override {
        if (!spool_.empty()) {
            spool_.append("\n");
        }
        spool_.append(text);
    }

    /// The test's own label becomes the `name`, and the labels of the groups around it, outermost first and joined by
    /// ` > `, become the `classname`. Without labels both are empty. The `Debug.log` output goes into the attribute
    /// `system-out`, with a line feed added between two of its lines although each line keeps its own. The workers
    /// build these attributes in the same way.
    void crash(const CrashReport& crash) override {
        std::string classname;
        std::string name;
        if (!crash.labels.empty()) {
            name = crash.labels[0];
            for (std::size_t i = crash.labels.size(); i-- > 1;) {
                // The index is tested because an empty outermost label is also followed by a separator.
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

    /// Writes the whole document. If `Spool::copyTo` reports an error, the document is cut short, `</testsuite>` is
    /// not written, and the result is false. Other errors go unnoticed, and the result can then be true although test
    /// cases are missing. For example, if `junit.body` could not be opened for writing, the spool counts as empty.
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
    OutputSink& out_;  ///< Must outlive the reporter.
    Spool spool_;      ///< The test cases, with a line feed between two of them.
};

} // namespace

std::unique_ptr<Reporter> makeJunitReporter(OutputSink& out) { return std::make_unique<JunitReporter>(out); }

} // namespace Elm::EcoTest
