//===- ReportConsoleDebug.cpp - elm-test-runner's ConsoleDebug reporter -------===//
//
// elm-test-runner 6.0.0 `Reporter/ConsoleDebug.elm`: the banner, the worker's per-result text, crash records in its
// `X name` / `| outer` layout with a `Debug.toString` dump, and the summary (printed even for zero tests).
//
//===----------------------------------------------------------------------===//

#include "Report.hpp"
#include "ReportFactories.hpp"

#include <cmath>

namespace Elm::EcoTest {

namespace {

/**
 * The consoleDebug reporter.
 */
class ConsoleDebugReporter final : public Reporter {
public:
    explicit ConsoleDebugReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override {
        out_.write(std::string("\nRunning ") + (info.countIsUpperBound ? "up to " : "") +
                   std::to_string(info.testCount) + " tests. To reproduce these results later,\nrun eco test with --seed " +
                   std::to_string(info.seed) + " and --fuzz " + std::to_string(info.fuzz) + ".\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    void crash(const CrashReport& crash) override {
        // onResult: String.join "\n" [ "", formatLabels labels, "", indent (displayFailureContent ...) ].
        std::string labels;
        if (!crash.labels.empty()) {
            for (std::size_t i = crash.labels.size(); i-- > 1;) {
                labels += "| " + crash.labels[i] + "\n";
            }
            labels += "X " + crash.labels[0];
        }
        std::string logs;
        for (const std::string& l : crash.logs) {
            logs += l;
        }
        // A crash record is one Custom failure; Debug.toString shows a record's fields in name order.
        const std::string content = "with todos: []\nwith failures: [{ description = " +
                                    debugToStringString(crash.description) +
                                    ", given = Nothing, reason = Custom }]\nwith distribution reports: []\n"
                                    "with debug logs:\n\n" +
                                    logs + "\n";
        out_.write("\n" + labels + "\n\n" + indentLines(content));
    }

    bool end(const RunTotals& t) override {
        if (t.invalid) {
            out_.write("Your tests are invalid: " + *t.invalid + "\n");
            return true;
        }
        std::string title;
        const bool plain = t.kind == RunKind::Plain;
        if (t.failed != 0) {
            title = "FAILED";
        } else if (plain && t.todo == 0) {
            title = "PASSED";
        } else if (plain && t.todo == 1) {
            title = "INCOMPLETE (because there is a Test.todo left)";
        } else if (plain) {
            title = "INCOMPLETE (because there are some Test.todo left)";
        } else if (t.kind == RunKind::Only) {
            title = "INCOMPLETE (because Test.only was used)";
        } else {
            title = "INCOMPLETE (because at least one test is skipped)";
        }
        out_.write("\nTEST RUN " + title + "\n\nPassed:   " + std::to_string(t.passed) + "\nFailed:   " +
                   std::to_string(t.failed) + "\nRunning duration (workers): " +
                   std::to_string(static_cast<long long>(std::round(t.durationMs))) + " ms\n");
        return true;
    }

private:
    OutputSink& out_;  // Where the report goes.
};

} // namespace

std::unique_ptr<Reporter> makeConsoleDebugReporter(OutputSink& out) {
    return std::make_unique<ConsoleDebugReporter>(out);
}

} // namespace Elm::EcoTest
