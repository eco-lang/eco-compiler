//===- ReportConsole.cpp - The console report, with or without colour --------===//
//
// This is the report for people to read. Normally it is a banner that says how to repeat the run, then the tests that
// have something to show, such as a failure, in the order they arrive, and at the end a summary. With `-v`, a list of
// the tests, which ExternalSort.hpp describes, comes before the summary.
//
// The report is written in two languages. The workers render the text of the results they report, with the Elm module
// `Eco.Test.Internal.Reporter.ConsoleColor` of `eco-test/package`. The code here writes the rest: the banner, the
// tests that crashed or ran out of time, and the end. That module also defines the layout of those parts, down to the
// order of the escape sequences, although the workers do not use it for them. The C++ code repeats that layout by
// hand, apart from deliberate differences such as those Report.hpp lists. Part of it is in `formatListing`
// (ExternalSort.cpp) and `consoleFailureLabels` (Report.cpp).
//
//===----------------------------------------------------------------------===//

#include "ExternalSort.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

#include <cmath>
#include <iostream>

namespace Elm::EcoTest {

namespace {

/// The reporter for the `console` format, with or without colour.
class ConsoleReporter final : public Reporter {
public:
    /// Creates a reporter that writes to `out`, which must outlive it. With `color`, it styles parts of its own
    /// text, such as the headline of the summary, with ANSI escape sequences.
    ConsoleReporter(OutputSink& out, bool color) : out_(out), color_(color) {}

    void begin(const RunInfo& info) override {
        info_ = info;
        out_.write(std::string("\nRunning ") + (info.countIsUpperBound ? "up to " : "") +
                   std::to_string(info.testCount) + " tests. To reproduce these results later,\nrun eco test with --seed " +
                   std::to_string(info.seed) + " and --fuzz " + std::to_string(info.fuzz) + "\n\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    /// Lays the test out as the workers lay out a failed one: the labels, the description, then any logs.
    void crash(const CrashReport& crash) override {
        std::string text = consoleFailureLabels(crash.labels, color_);
        text += "\n" + indentLines(crash.description) + "\n\n";
        if (!crash.logs.empty()) {
            // The argument ends in a line feed, so a line of four spaces follows the heading, as in the workers' text.
            text += indentLines("with debug logs:\n") + "\n";
            for (const std::string& l : crash.logs) {
                text += l;
            }
            text += "\n";
        }
        out_.write(text);
    }

    /// Writes the `-v` list, if it was asked for, and the summary. For an invalid run it writes the reason instead, and
    /// for a run without results nothing. It returns false if `writeListing` fails, and then there is no summary.
    bool end(const RunTotals& totals) override {
        if (totals.invalid) {
            out_.write("Your tests are invalid: " + *totals.invalid + "\n");
            return true;
        }
        if (totals.results == 0) {
            return true;
        }
        if (info_.verbosity > 0) {
            out_.write("Tests listing:\n\n");
            std::string error;
            if (!writeListing(totals.recordsFile, info_.resultsDir, color_, out_, error)) {
                out_.flush();
                std::cerr << "eco-test: cannot write the tests listing: " << error << "\n";
                return false;
            }
        }
        writeSummary(totals);
        return true;
    }

private:
    /// Returns `text` between the escape sequences `on` and `off`, or `text` alone if the report has no colour.
    std::string paint(std::string_view on, std::string_view text, std::string_view off) const {
        if (!color_) {
            return std::string(text);
        }
        return std::string(on) + std::string(text) + std::string(off);
    }

    /// Returns a line of the summary's statistics: `label`, which is faint in a report with colour, then `value`.
    std::string stat(std::string_view label, const std::string& value) const {
        return paint(Ansi::kDarkOn, label, Ansi::kDarkOff) + value + "\n";
    }

    /// Writes the headline, which gives the verdict on the run, and the statistics.
    ///
    /// A run with a failure has failed. One without is incomplete, and the headline says why, if `Test.only` or
    /// `Test.skip` was used or a todo remains. Any other run has passed.
    void writeSummary(const RunTotals& t) {
        std::string text;
        const bool plain = t.kind == RunKind::Plain;
        if (plain && t.failed == 0 && t.todo == 0) {
            // Here the underline covers the line feeds after the headline too, while below it ends before the
            // reason, if there is one, and the line feeds. The Elm module does the same.
            text += color_ ? std::string(Ansi::kUnderlineOn) + std::string(Ansi::kGreen) + "\nTEST RUN PASSED\n\n" +
                                 std::string(Ansi::kColorOff) + std::string(Ansi::kUnderlineOff)
                           : std::string("\nTEST RUN PASSED\n\n");
        } else {
            std::string_view colour = Ansi::kRed;
            std::string headline = "TEST RUN FAILED";
            std::string suffix;
            if (t.failed == 0) {
                colour = Ansi::kYellow;
                headline = "TEST RUN INCOMPLETE";
                if (plain) {
                    suffix = t.todo == 1 ? " because there is 1 TODO remaining"
                                         : " because there are " + std::to_string(t.todo) + " TODOs remaining";
                } else if (t.kind == RunKind::Only) {
                    suffix = " because Test.only was used";
                } else {
                    suffix = " because Test.skip was used";
                }
            }
            if (color_) {
                text += std::string(Ansi::kUnderlineOn) + std::string(colour) + "\n" + headline +
                        std::string(Ansi::kColorOff) + std::string(Ansi::kUnderlineOff);
                text += std::string(colour) + suffix + "\n\n" + std::string(Ansi::kColorOff);
            } else {
                text += "\n" + headline + suffix + "\n\n";
            }
        }
        text += stat("Duration: ", std::to_string(static_cast<long long>(std::round(t.durationMs))) + " ms");
        text += stat("Passed:   ", std::to_string(t.passed));
        text += stat("Failed:   ", std::to_string(t.failed));
        if (t.todo != 0) {
            text += stat("Todo:     ", std::to_string(t.todo));
        }
        out_.write(text);
    }

    OutputSink& out_;  ///< Where the report goes. Not owned, and must outlive this object.
    bool color_;
    RunInfo info_;  ///< A copy of what `begin` was given, or the defaults if it was not called.
};

} // namespace

std::unique_ptr<Reporter> makeConsoleReporter(OutputSink& out, bool color) {
    return std::make_unique<ConsoleReporter>(out, color);
}

} // namespace Elm::EcoTest
