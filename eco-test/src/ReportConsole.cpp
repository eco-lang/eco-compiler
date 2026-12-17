//===- ReportConsole.cpp - elm-test-runner's ConsoleColor reporter ------------===//
//
// elm-test-runner 6.0.0 `Reporter/ConsoleColor.elm`, with colour (`consoleColor`) or without (`consoleNoColor`):
// the banner, the worker's per-result text as it arrives, crash records in the failure layout, and the summary;
// with `-v`, the "Tests listing" first, sorted on disk (ExternalSort.hpp).
//
//===----------------------------------------------------------------------===//

#include "ExternalSort.hpp"
#include "Report.hpp"
#include "ReportFactories.hpp"

#include <cmath>
#include <iostream>

namespace Elm::EcoTest {

namespace {

/**
 * The console reporter.
 */
class ConsoleReporter final : public Reporter {
public:
    ConsoleReporter(OutputSink& out, bool color) : out_(out), color_(color) {}

    void begin(const RunInfo& info) override {
        info_ = info;
        out_.write(std::string("\nRunning ") + (info.countIsUpperBound ? "up to " : "") +
                   std::to_string(info.testCount) + " tests. To reproduce these results later,\nrun eco test with --seed " +
                   std::to_string(info.seed) + " and --fuzz " + std::to_string(info.fuzz) + "\n\n");
    }

    void result(std::string_view text) override { out_.write(text); }

    void crash(const CrashReport& crash) override {
        std::string text = consoleFailureLabels(crash.labels, color_);
        text += "\n" + indentLines(crash.description) + "\n\n";
        if (!crash.logs.empty()) {
            // logsToText: String.join "\n" [ indent "with debug logs:\n", String.concat logs, "" ].
            text += indentLines("with debug logs:\n") + "\n";
            for (const std::string& l : crash.logs) {
                text += l;
            }
            text += "\n";
        }
        out_.write(text);
    }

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
    // Wraps `text` in `on` ... `off` when in colour.
    std::string paint(std::string_view on, std::string_view text, std::string_view off) const {
        if (!color_) {
            return std::string(text);
        }
        return std::string(on) + std::string(text) + std::string(off);
    }

    // One statistic line: a dark label, then the value.
    std::string stat(std::string_view label, const std::string& value) const {
        return paint(Ansi::kDarkOn, label, Ansi::kDarkOff) + value + "\n";
    }

    // formatSummary of ConsoleColor.elm.
    void writeSummary(const RunTotals& t) {
        std::string text;
        const bool plain = t.kind == RunKind::Plain;
        if (plain && t.failed == 0 && t.todo == 0) {
            // underline (green ("\n" ++ str ++ "\n\n")): the colour inside, the style outside.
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

    OutputSink& out_;  // Where the report goes.
    bool color_;       // ANSI colours on.
    RunInfo info_;     // From `begin`.
};

} // namespace

std::unique_ptr<Reporter> makeConsoleReporter(OutputSink& out, bool color) {
    return std::make_unique<ConsoleReporter>(out, color);
}

} // namespace Elm::EcoTest
