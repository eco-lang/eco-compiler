//===- ReportExercism.cpp - The reporter for Exercism's format ---------------===//
//
// Exercism, a site of programming exercises, defines a JSON format for the results of a test runner. This file writes
// a run's report in that format.
//
// The report is one JSON object, indented by two spaces per level, with no line feed at its end:
//
//   {
//     "version": 3,
//     "status": "pass",
//     "tests": [
//       {...},
//       {...}
//     ]
//   }
//
// `status` is `pass` or `fail`. With no tests to list, `tests` is `[]`. If the tests were invalid and could not be run,
// `status` is `error`, and a `message` with the reason takes the place of `tests`.
//
// The status comes before the tests but is known only when the run ends. So the objects of the tests wait in a `Spool`,
// the file `exercism.body` in the results directory, and nothing is written to the output before `end`.
//
// A test's object is made in one of two places. If the worker could report the test, it renders the object, with the
// Elm module `Eco.Test.Internal.Reporter.Exercism` of `eco-test/package`. If the test crashed its worker or ran out of
// time, `crash` renders it here. The members and their layout must be the same in both, and are kept so by hand. Each
// object is rendered as if it stood alone, and is indented by four more spaces on its way into the spool.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

#include <iostream>

namespace Elm::EcoTest {

namespace {

/// The reporter for the `exercism` format.
class ExercismReporter final : public Reporter {
public:
    /// Creates a reporter that writes to `out`. It keeps a reference to `out`, which must outlive it.
    explicit ExercismReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override { spool_.setPath(info.resultsDir / "exercism.body"); }

    /// `text` must be one JSON object, laid out with two spaces per level and starting at the left margin.
    void result(std::string_view text) override {
        if (!spool_.empty()) {
            spool_.append(",\n");
        }
        spool_.append(indentLines(text));
    }

    /// Adds an object with the status `fail`.
    ///
    /// Its `name` is made of the labels without the outermost one, joined by ` > ` from the outside in, so a test
    /// with at most one label has an empty name. Its `task_id` is the innermost label that `elmStringToInt` accepts, or
    /// null. `extractTestName` and `extractTaskId` in the Elm module must follow the same rules.
    void crash(const CrashReport& crash) override {
        std::string name;
        for (std::size_t i = crash.labels.size(); i-- > 0;) {
            if (i + 1 == crash.labels.size()) {
                continue;
            }
            // The second condition matters when the labels so far were empty: they are still followed by a separator.
            if (!name.empty() || i + 2 != crash.labels.size()) {
                name += " > ";
            }
            name += crash.labels[i];
        }
        std::optional<long long> taskId;
        for (const std::string& l : crash.labels) {
            taskId = elmStringToInt(l);
            if (taskId) {
                break;
            }
        }
        std::string logs;
        for (std::size_t i = 0; i < crash.logs.size(); ++i) {
            if (i > 0) {
                // A log line keeps its own line feed, so this puts an empty line between two, as the workers do.
                logs += "\n";
            }
            logs += crash.logs[i];
        }
        std::string text;
        JsonWriter w(text, 2);
        w.beginObject();
        w.key("name").string(name);
        w.key("task_id");
        if (taskId) {
            w.integer(*taskId);
        } else {
            w.null();
        }
        w.key("status").string("fail");
        // The workers lay out a failure's message in this way when it has no fuzz input to show.
        w.key("message").string("\n" + indentLines(crash.description) + "\n\n");
        w.key("output");
        if (crash.logs.empty()) {
            w.null();
        } else {
            w.string(logs);
        }
        w.key("test_code").null();
        w.end();
        result(text);
    }

    /// Writes the whole report. For a valid run the status is `pass` if the run is `Plain` and had no failure and no
    /// todo, even if it had no results.
    ///
    /// If the spool file could not be opened for writing, the report has an empty `tests`, and this returns true all
    /// the same.
    bool end(const RunTotals& t) override {
        std::string head;
        if (t.invalid) {
            JsonWriter w(head, 2);
            w.beginObject();
            w.key("version").integer(3);
            w.key("status").string("error");
            w.key("message").string(*t.invalid);
            w.end();
            out_.write(head);
            return true;
        }
        const bool pass = t.kind == RunKind::Plain && t.failed == 0 && t.todo == 0;
        out_.write(std::string("{\n  \"version\": 3,\n  \"status\": \"") + (pass ? "pass" : "fail") + "\",\n  \"tests\": ");
        if (spool_.empty()) {
            out_.write("[]\n}");
            return true;
        }
        out_.write("[\n");
        std::string error;
        if (!spool_.copyTo(out_, error)) {
            out_.flush();
            std::cerr << "eco-test: " << error << "\n";
            return false;
        }
        out_.write("\n  ]\n}");
        return true;
    }

private:
    OutputSink& out_;  ///< Where the report goes. Not owned, and must outlive this reporter.
    Spool spool_;      ///< The objects of the tests, indented for their place in the report, with commas between them.
};

} // namespace

std::unique_ptr<Reporter> makeExercismReporter(OutputSink& out) { return std::make_unique<ExercismReporter>(out); }

} // namespace Elm::EcoTest
