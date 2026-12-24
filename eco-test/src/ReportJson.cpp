//===- ReportJson.cpp - The json report -------------------------------------===//
//
// This report is for tools that read the results of a test run. It is a sequence of JSON objects, one to a line. The
// member `event` says what a line is:
//
//   - `runStart` comes first and gives the seed, the fuzz count, the paths and the globs of the run, and the number
//     of test ids to run. The number of results can differ from that, as `RunInfo` in Report.hpp explains, and the
//     line does not say when a filter can lower the number of results.
//   - `testCompleted` gives one result: a pass, a failure or a todo. These lines are in the order the results arrive.
//   - `runComplete` comes last, unless the run is cut off, and gives how many results passed and failed and the sum of
//     the durations. It does not say how many todos there were. Its member `autoFail` can hold a reason why the run
//     does not count as passed.
//
// The numbers in these lines are written as strings, apart from those inside a distribution report. If the workers
// announce that the tests are invalid or that there are none, `runComplete` is the only line.
//
// The report is written in two languages. The workers render the `testCompleted` lines of the results they report,
// with the Elm module `Eco.Test.Internal.Reporter.Json` of `eco-test/package`. The code here writes the other lines,
// among them the `testCompleted` lines of tests that crashed or ran out of time. The Elm module also defines the form
// of those lines, although the workers do not use it for them. The C++ code repeats that form by hand, so the two
// must be kept in step.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

namespace Elm::EcoTest {

namespace {

/// The reporter for the `json` format.
class JsonReporter final : public Reporter {
public:
    /// Creates a reporter that writes to `out`, which must outlive it.
    explicit JsonReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("runStart");
        w.key("testCount").string(std::to_string(info.testCount));
        w.key("initialSeed").string(std::to_string(info.seed));
        w.key("fuzzRuns").string(std::to_string(info.fuzz));
        w.key("globs").beginArray();
        for (const std::string& g : info.globs) {
            w.string(g);
        }
        w.end();
        w.key("paths").beginArray();
        for (const std::string& p : info.paths) {
            w.string(p);
        }
        w.end();
        w.end();
        out_.write(line + "\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    /// Writes the test as a failed one, with the description both as the message of its only failure and as the data of
    /// the failure's reason. The labels are written outermost first. The logs are left out, because the format has no
    /// place for them.
    void crash(const CrashReport& crash) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("testCompleted");
        w.key("status").string("fail");
        w.key("labels").beginArray();
        for (std::size_t i = crash.labels.size(); i-- > 0;) {
            w.string(crash.labels[i]);
        }
        w.end();
        w.key("failures").beginArray();
        w.beginObject();
        w.key("given").null();
        w.key("message").string(crash.description);
        w.key("reason").beginObject();
        w.key("type").string("Custom");
        w.key("data").string(crash.description);
        w.end();
        w.end();
        w.end();
        // Not an empty list: a worker also writes a `NoDistribution` entry for a failure that has no distribution.
        w.key("distributionReports").beginArray();
        w.beginObject().key("type").string("NoDistribution").key("data").null().end();
        w.end();
        w.key("duration").string(jsNumberToString(crash.durationMs));
        w.end();
        out_.write(line + "\n");
    }

    /// Writes the `runComplete` line. Its `autoFail` is the reason if the run is invalid, otherwise a text that names
    /// `Test.only` or `Test.skip` if the run's kind is one of those, and otherwise null, even if tests failed. This
    /// always returns true, because the report needs no file of its own.
    bool end(const RunTotals& t) override {
        std::string line;
        JsonWriter w(line);
        w.beginObject();
        w.key("event").string("runComplete");
        w.key("passed").string(std::to_string(t.passed));
        w.key("failed").string(std::to_string(t.failed));
        w.key("duration").string(jsNumberToString(t.durationMs));
        w.key("autoFail");
        if (t.invalid) {
            w.string(*t.invalid);
        } else if (t.kind == RunKind::Only) {
            w.string("Test.only was used");
        } else if (t.kind == RunKind::Skipping) {
            w.string("Test.skip was used");
        } else {
            w.null();
        }
        w.end();
        out_.write(line + "\n");
        return true;
    }

private:
    OutputSink& out_;  ///< Where the report goes. Not owned, and must outlive this reporter.
};

} // namespace

std::unique_ptr<Reporter> makeJsonReporter(OutputSink& out) { return std::make_unique<JsonReporter>(out); }

} // namespace Elm::EcoTest
