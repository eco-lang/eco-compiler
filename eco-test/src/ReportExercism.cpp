//===- ReportExercism.cpp - elm-test-runner's Exercism reporter --------------===//
//
// elm-test-runner 6.0.0 `Reporter/Exercism.elm`, written only at the end as `Encode.encode 2` writes it:
//
//   {
//     "version": 3,
//     "status": "pass"|"fail",
//     "tests": [
//       {...},                 (each test's object, re-indented by 4 spaces)
//       {...}
//     ]
//   }                          (no trailing newline)
//
// with `"tests": []` for no test, and `{ "version": 3, "status": "error", "message": ... }` for an invalid run. The
// worker renders each object at depth 0; they are spooled to `exercism.body` because `"status"` comes first.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

#include <iostream>

namespace Elm::EcoTest {

namespace {

/**
 * The exercism reporter.
 */
class ExercismReporter final : public Reporter {
public:
    explicit ExercismReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override { spool_.setPath(info.resultsDir / "exercism.body"); }

    void result(std::string_view text) override {
        if (!spool_.empty()) {
            spool_.append(",\n");
        }
        spool_.append(indentLines(text));
    }

    void crash(const CrashReport& crash) override {
        // extractTestName: every label but the outermost, outermost first, joined by " > ".
        std::string name;
        for (std::size_t i = crash.labels.size(); i-- > 0;) {
            if (i + 1 == crash.labels.size()) {
                continue;
            }
            if (!name.empty() || i + 2 != crash.labels.size()) {
                name += " > ";
            }
            name += crash.labels[i];
        }
        // extractTaskId: the first label (innermost first) that is an Int.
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
        // failureMessage: a Custom failure without `given`, rendered monochrome.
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
    OutputSink& out_;  // Where the report goes.
    Spool spool_;      // The test objects, re-indented.
};

} // namespace

std::unique_ptr<Reporter> makeExercismReporter(OutputSink& out) { return std::make_unique<ExercismReporter>(out); }

} // namespace Elm::EcoTest
