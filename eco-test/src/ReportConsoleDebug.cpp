//===- ReportConsoleDebug.cpp - The consoleDebug report ---------------------===//
//
// This report shows the failures, todos and distribution reports of the tests that did not pass as `Debug.toString`
// prints them, where the `console` report lays them out for people to read. Normally it is a banner that says how to
// repeat the run, then the tests that have a failure or a todo, in the order they arrive, and at the end a summary.
// No part of it is styled with colour, and `-v` adds nothing to it.
//
// The report is written in two languages. The workers, the processes that run the tests, render the text of the
// results they report, with the Elm module `Eco.Test.Internal.Reporter.ConsoleDebug` of `eco-test/package`. The code
// here writes the rest: the banner, the tests that crashed or ran out of time, and the end. The Elm module also
// defines the layout of those parts, although the workers do not use it for them. The C++ code repeats that layout by
// hand, apart from the differences in the banner that Report.hpp lists.
//
//===----------------------------------------------------------------------===//

#include "Report.hpp"
#include "ReportFactories.hpp"

#include <cmath>

namespace Elm::EcoTest {

namespace {

/// The reporter for the `consoleDebug` format.
class ConsoleDebugReporter final : public Reporter {
public:
    /// Creates a reporter that writes to `out`, which must outlive it.
    explicit ConsoleDebugReporter(OutputSink& out) : out_(out) {}

    void begin(const RunInfo& info) override {
        out_.write(std::string("\nRunning ") + (info.countIsUpperBound ? "up to " : "") +
                   std::to_string(info.testCount) + " tests. To reproduce these results later,\nrun eco test with --seed " +
                   std::to_string(info.seed) + " and --fuzz " + std::to_string(info.fuzz) + ".\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    /// Lays the test out as the workers lay out a failed one, with the description as its only failure. The labels come
    /// first, the outermost at the top: `| ` precedes that of a group and `X ` the test's own. Empty labels are kept.
    /// The test's `Debug.log` output comes last, not in `Debug.toString` form. It is indented like the failure above
    /// it, but the labels are not indented.
    void crash(const CrashReport& crash) override {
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
        // The text imitates `Debug.toString` of a list with one failure record, whose fields are in name order.
        const std::string content = "with todos: []\nwith failures: [{ description = " +
                                    debugToStringString(crash.description) +
                                    ", given = Nothing, reason = Custom }]\nwith distribution reports: []\n"
                                    "with debug logs:\n\n" +
                                    logs + "\n";
        out_.write("\n" + labels + "\n\n" + indentLines(content));
    }

    /// Writes the summary, even for a run without results. For an invalid run it writes the reason instead.
    ///
    /// The headline says that a run with a failure has failed. One without is incomplete, and the headline says why,
    /// if `Test.only` or `Test.skip` was used or a todo remains. Any other run gets the headline `PASSED`, even one
    /// without results, which eco-test does not count as passed. The number of todos is not given.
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
    OutputSink& out_;  ///< Where the report goes. Not owned, and must outlive this object.
};

} // namespace

std::unique_ptr<Reporter> makeConsoleDebugReporter(OutputSink& out) {
    return std::make_unique<ConsoleDebugReporter>(out);
}

} // namespace Elm::EcoTest
