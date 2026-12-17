//===- Report.hpp - eco-test's reporters, written by streaming ---------------===//
//
// eco-test prints elm-test-rs's reports (elm-test-runner 6.0.0's `ConsoleColor`, `ConsoleDebug`, `Json`, `Junit`
// and `Exercism` reporters) without holding the results: plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-
// and-reporters.md §6.
//
// The worker renders each result's text with the vendored Elm reporters (plan 10 §6.1) and the supervisor hands it
// to the reporter as it arrives (`result`). C++ renders only what the worker cannot: the run's beginning and end,
// and the records of tests that crashed or timed out their worker (`crash`). What cannot stream is spooled to a
// file of the results directory: JUnit's test cases (the `<testsuite>` attributes come first and are known only
// at the end) and Exercism's test objects (likewise `"status"`); the console listing of `-v` is sorted on disk
// (ExternalSort.hpp).
//
// Text that differs from elm-test-rs on purpose: the console and consoleDebug banners say `run eco test with
// --seed S and --fuzz F`; JUnit's suite name is `eco-test`; crash and timeout records exist only here; with a
// `--filter` over indexed suites the console banner says `Running up to N tests.`; the `-v` listing sorts the
// tests of a level by label (elm-test-rs lists them in arrival order, which is not deterministic either).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_REPORT_H
#define ECO_TEST_REPORT_H

#include "Cli.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Elm::EcoTest {

/**
 * A buffered writer to a file descriptor (stdout, stderr, or a file in tests).
 *
 * Holds at most one 1 MiB buffer, written out when full and by `flush`.
 */
class OutputSink {
public:
    // Writes to `fd`, which the sink does not close.
    explicit OutputSink(int fd) : fd_(fd) {}
    ~OutputSink() { flush(); }
    OutputSink(const OutputSink&) = delete;
    OutputSink& operator=(const OutputSink&) = delete;

    // Appends `text`.
    void write(std::string_view text);

    // Writes out what is buffered.
    void flush();

    // Tells whether a write to the descriptor has failed (a closed pipe); later writes are dropped.
    bool failed() const { return failed_; }

private:
    int fd_;                 // The descriptor written to.
    std::string buffer_;     // Bytes not yet written.
    bool failed_ = false;    // A write failed.
};

/**
 * The run's kind, as elm-test-runner's `SeededRunners.Kind` (Invalid is carried separately).
 */
enum class RunKind { Plain, Only, Skipping };

/**
 * What the reporters need to know when the run begins.
 */
struct RunInfo {
    RunConfig::Report report = RunConfig::Report::ConsoleNoColor;
    uint32_t seed = 0;
    uint32_t fuzz = 100;
    int verbosity = 0;
    uint64_t testCount = 0;          // The ids queued, as the banner and `runStart` show them.
    bool countIsUpperBound = false;  // A filter over indexed suites: the banner says "up to".
    std::vector<std::string> globs;  // For `runStart`.
    std::vector<std::string> paths;  // For `runStart`.
    std::filesystem::path resultsDir;  // Where spool files go.
};

/**
 * A test that crashed or timed out its worker, as the supervisor reports it.
 */
struct CrashReport {
    std::vector<std::string> labels;  // Innermost first, as elm-test-runner holds them.
    std::string description;          // The classification and the stderr tail.
    std::vector<std::string> logs;    // The test's captured Debug.log lines, each ending in "\n".
    double durationMs = 0;            // As the supervisor's clock saw it.
};

/**
 * The run's totals at the end.
 */
struct RunTotals {
    uint64_t passed = 0;
    uint64_t failed = 0;               // Failing results, crashes and timeouts included.
    uint64_t todo = 0;
    uint64_t results = 0;              // Every result once (a failed todo counts once here).
    double durationMs = 0;             // The sum of the per-test durations.
    RunKind kind = RunKind::Plain;
    std::optional<std::string> invalid;  // Set for an invalid run: the reason.
    std::filesystem::path recordsFile;   // records.jsonl, for the -v listing.
};

/**
 * One of the five reporters: begin, then results in arrival order, then end. Output goes to the sink given at
 * construction.
 */
class Reporter {
public:
    virtual ~Reporter() = default;

    // Prints the beginning of the run (not called for an invalid run or a run with no test).
    virtual void begin(const RunInfo& info) = 0;

    // Handles the worker-rendered text of one result.
    virtual void result(std::string_view text) = 0;

    // Handles a crashed or timed-out test.
    virtual void crash(const CrashReport& crash) = 0;

    // Prints the end of the run. Returns false (after a message on stderr) when a spool file could not be read.
    virtual bool end(const RunTotals& totals) = 0;
};

// Makes the reporter for `info.report`, writing to `out`. `info` is the same as later given to `begin`.
std::unique_ptr<Reporter> makeReporter(const RunInfo& info, OutputSink& out);

// ========== Text helpers shared by the reporters (and their unit tests) ==========

// Formats `value` as JavaScript's `String(value)` (and Elm's `String.fromFloat`) does: the shortest digits that
// read back, no ".0" on integral values, exponent form below 1e-6 and from 1e21 ("1e-7", "1e+21"), "NaN",
// "Infinity", "-Infinity", and "0" for -0.
std::string jsNumberToString(double value);

// Adds four spaces before every line of `text` (elm-test-runner's `indent`).
std::string indentLines(std::string_view text);

// Returns `text` quoted as Elm's `Debug.toString` shows a String.
std::string debugToStringString(std::string_view text);

// Escapes `text` for a double-quoted XML attribute value: the five reserved characters as entities, tab, line feed
// and carriage return as character references (so a parser keeps them), other control characters, which XML 1.0
// cannot hold, as U+FFFD. The worker's `XmlEncode` escapes its attribute values the same way.
std::string xmlAttributeValue(std::string_view text);

// ANSI sequences of elm-test-runner's `Vendor/NodeConsole.elm`.
namespace Ansi {
inline constexpr std::string_view kDarkOn = "\x1b[2m";
inline constexpr std::string_view kDarkOff = "\x1b[22m";
inline constexpr std::string_view kUnderlineOn = "\x1b[4m";
inline constexpr std::string_view kUnderlineOff = "\x1b[24m";
inline constexpr std::string_view kRed = "\x1b[31m";
inline constexpr std::string_view kGreen = "\x1b[32m";
inline constexpr std::string_view kYellow = "\x1b[33m";
inline constexpr std::string_view kColorOff = "\x1b[39m";
} // namespace Ansi

// The console reporter's failure header for `labels` (innermost first): `Test.Runner.formatLabels` with a dark
// "↓ " line per enclosing description and a red "✗ " line for the test, empty labels left out.
std::string consoleFailureLabels(const std::vector<std::string>& labels, bool color);

// Splits captured log text into one entry per line, each ending in "\n" (the last may not), as the worker does.
std::vector<std::string> splitLogLines(std::string_view captured);

// Parses a decimal integer as Elm's `String.toInt` does (an optional sign, then digits only).
std::optional<long long> elmStringToInt(std::string_view text);

// Compares two labels as Elm's `Dict` compares String keys: by UTF-16 code units (JavaScript `<`), which differs
// from UTF-8 byte order for characters above U+FFFF against U+E000-U+FFFF. Returns <0, 0 or >0.
int compareUtf16(std::string_view a, std::string_view b);

} // namespace Elm::EcoTest

#endif // ECO_TEST_REPORT_H
