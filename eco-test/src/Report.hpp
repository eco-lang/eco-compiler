//===- Report.hpp - eco-test's reporters, written by streaming ---------------===//
//
// eco-test offers its results in several formats, those of elm-test-rs, another test runner for Elm, so that people and
// tools that read one can read the other. This component is what the formats have in common: the interface that the
// code for each one implements, the output it writes to, and helpers for the text.
//
// A run can have more results than should be held in memory, and the design follows from that. The tests run in
// worker processes, and a worker also renders the text of those of its results that have one in the report, with an
// adapted copy of the Elm reporters that elm-test-rs uses. The supervisor, which starts the workers and collects
// their results, hands each text to a `Reporter` as it arrives. The C++ side adds what no worker can write: the
// beginning and the end of the report, and the result of a test that crashed its worker or ran out of time.
//
// Some of a report cannot be written in the order in which it arrives. JUnit and Exercism put totals or a status before
// the tests, so their reporters collect the tests in a spool, a file in the results directory, and copy it out at the
// end. The list of all tests that `-v` adds to the console report is sorted, with files in that directory if it is
// large.
//
// Among the deliberate differences from elm-test-rs's text are these:
//
//   - The banners of the console formats say `run eco test with --seed S and --fuzz F`.
//   - The banner says `Running up to N tests.` when a filter is applied to indexed suites, which are suites of numbered
//     tests that a worker builds one at a time. How many of those the filter removes is known only once they are built.
//   - JUnit's suite is named `eco-test`, and its attribute values are escaped.
//   - The result of a test that crashed or ran out of time has a description that eco-test composes.
//   - The `-v` list has the tests of one level in the order of their labels, not in the order they finished.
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

/// A buffered writer to a file descriptor.
///
/// Text is held back until about 1 MiB has collected, until `flush` is called, or until the sink is destroyed. The sink
/// does not own the descriptor: it never closes it, and the descriptor must stay open until the sink is destroyed.
///
/// Once a write to the descriptor has failed, later calls write nothing, and the text given to them is lost. `failed`
/// tells whether that has happened. A failure in the destructor goes unreported, so a caller that needs to know calls
/// `flush` first.
class OutputSink {
public:
    /// Creates a sink that writes to `fd`.
    explicit OutputSink(int fd) : fd_(fd) {}
    ~OutputSink() { flush(); }
    OutputSink(const OutputSink&) = delete;
    OutputSink& operator=(const OutputSink&) = delete;

    /// Adds `text` to the output. This can write to the descriptor, and so block, when the buffer has no room for it.
    void write(std::string_view text);

    /// Writes out the text held back so far.
    void flush();

    /// Returns whether a write to the descriptor has failed. Text still held back has not been tried yet.
    bool failed() const { return failed_; }

private:
    int fd_;
    std::string buffer_;
    bool failed_ = false;
};

/// How the tests of a run were narrowed down in their source, with `Test.only` or `Test.skip`, if they were.
///
/// A run that is not `Plain` does not count as passed, even if every test that ran has passed. An invalid run
/// has no kind of its own: `RunTotals::invalid` marks it.
enum class RunKind { Plain, Only, Skipping };

/// What a reporter is told about a run when it begins.
///
/// `report`, `seed`, `fuzz`, `verbosity`, `globs` and `paths` are the members of `RunConfig` with those names.
struct RunInfo {
    RunConfig::Report report = RunConfig::Report::ConsoleNoColor;
    uint32_t seed = 0;
    uint32_t fuzz = 100;
    int verbosity = 0;
    /// The number of test ids to run, which the console banners and the JSON `runStart` line give as the number of
    /// tests. An id of an indexed suite can stand for several tests, each with a result of its own.
    uint64_t testCount = 0;
    bool countIsUpperBound = false;  ///< A filter may still remove some of the `testCount` ids during the run.
    std::vector<std::string> globs;
    std::vector<std::string> paths;
    std::filesystem::path resultsDir;  ///< An existing directory, where a reporter may create files.
};

/// The result of a test that its worker could not report, because it crashed the worker or ran out of time.
struct CrashReport {
    /// The test's own label, then those of the groups around it, innermost first. If the labels could not be learnt, a
    /// single label with the test's number stands in for them.
    std::vector<std::string> labels;
    /// What happened, then the last lines, if any, of what the worker wrote to stderr or, outside the protocol, to
    /// stdout, without the statistics that some runtimes print at exit.
    std::string description;
    /// What could be read back of the test's captured `Debug.log` output, as `splitLogLines` divides it. A very long
    /// output is cut.
    std::vector<std::string> logs;
    /// The supervisor's estimate, which can be more or less than the time the test ran. It is 0 if the supervisor had
    /// not yet seen the worker start on the test's id.
    double durationMs = 0;
};

/// What a reporter is told about a run when it ends.
///
/// The counts are of results. A result that has both a failure and a todo counts in `failed` and in `todo`, but once in
/// `results`, so `results` can be less than the sum of the other three.
struct RunTotals {
    uint64_t passed = 0;
    uint64_t failed = 0;               ///< Includes the tests that crashed or ran out of time.
    uint64_t todo = 0;
    uint64_t results = 0;
    double durationMs = 0;             ///< The sum of the durations of the tests, not the time that the run took.
    RunKind kind = RunKind::Plain;
    std::optional<std::string> invalid;  ///< Why the tests could not be run at all. No value for a valid run.
    /// The file of test records, from which the console reporter makes the `-v` list. It can lack passing tests when
    /// that list is not to be made. The path is empty if `Reporter::begin` was not called. Otherwise the file must be
    /// completely written before `Reporter::end` is called.
    std::filesystem::path recordsFile;
};

/// The writer of one run's report in one format.
///
/// A caller announces the run with `begin`, hands over the results in any order with `result` and `crash`, and closes
/// the report with `end`. The calls must come one at a time. Some runs are shorter. If the workers announce that the
/// tests are invalid or that there are none, only `end` is called. Otherwise there can still be no results between
/// `begin` and `end`. A run that is interrupted, or that eco-test itself has to abandon, gets no `end`, and its report
/// stays unfinished.
///
/// An implementation must accept `end` without `begin`. It must not hold the results in memory, because their number
/// has no limit. It must write the report to the `OutputSink` it was made with, which must outlive it, and leave the
/// last flush to the caller. A failure to write there is seen only in `OutputSink::failed`.
class Reporter {
public:
    virtual ~Reporter() = default;

    /// Starts the report. An implementation that needs `info` later must copy it.
    virtual void begin(const RunInfo& info) = 0;

    /// Adds one result, given as the text a worker rendered for it in this report's format. In the console formats most
    /// passing tests have no text, and there is no call for them, so the calls do not count the results.
    virtual void result(std::string_view text) = 0;

    /// Adds the result of a test that crashed its worker or ran out of time, which the implementation renders itself.
    virtual void crash(const CrashReport& crash) = 0;

    /// Completes the report. Returns false, after a message on stderr, when it finds that a file it needs to
    /// put the report together could not be used. The report is then cut short.
    virtual bool end(const RunTotals& totals) = 0;
};

/// Creates the reporter for the format `info.report`, the only member of `info` that is read. The reporter keeps a
/// reference to `out`, which must outlive it.
std::unique_ptr<Reporter> makeReporter(const RunInfo& info, OutputSink& out);

// ========== Text helpers ==========

/// Formats `value` as JavaScript's `String(value)` does, and so Elm's `String.fromFloat`.
///
/// The significant digits are the fewest that read back as the same number, and a whole number has no `.0`. Nonzero
/// magnitudes below 1e-6, and finite ones from 1e21 on, have an exponent, as in `1e-7` and `1e+21`. The other results
/// are `NaN`, `Infinity` and `-Infinity`, which are not valid JSON. -0 gives `0`.
std::string jsNumberToString(double value);

/// Returns `text` with four spaces before each line. What follows a line feed counts as a line even if it is empty, so
/// text that is empty or ends in a line feed gets four spaces at its end.
std::string indentLines(std::string_view text);

/// Returns `text` in double quotes, with the escapes that Elm's `Debug.toString` uses for a String.
std::string debugToStringString(std::string_view text);

/// Escapes `text`, which must be UTF-8, for use as an XML attribute value. The quotes around the value are not added.
///
/// The five reserved characters become entities. Tab, line feed and carriage return become character references,
/// because a parser would turn them into spaces otherwise. The other characters below U+0020, which XML 1.0 does not
/// allow, become U+FFFD. The workers escape the attribute values they render in the same way, in the Elm module
/// `XmlEncode` of `eco-test/package`, which must be kept in step with this function by hand.
std::string xmlAttributeValue(std::string_view text);

/// The ANSI escape sequences that style console text. They have the same values as in the Elm module `NodeConsole` of
/// `eco-test/package`, which styles the text that the workers render. The two must be kept in step by hand.
namespace Ansi {
inline constexpr std::string_view kDarkOn = "\x1b[2m";         ///< The start of faint text.
inline constexpr std::string_view kDarkOff = "\x1b[22m";       ///< The end of faint text.
inline constexpr std::string_view kUnderlineOn = "\x1b[4m";    ///< The start of underlined text.
inline constexpr std::string_view kUnderlineOff = "\x1b[24m";  ///< The end of underlined text.
inline constexpr std::string_view kRed = "\x1b[31m";           ///< The start of red text, for failures.
inline constexpr std::string_view kGreen = "\x1b[32m";         ///< The start of green text, for a run that passed.
inline constexpr std::string_view kYellow = "\x1b[33m";        ///< The start of yellow text, for an incomplete run.
inline constexpr std::string_view kColorOff = "\x1b[39m";      ///< The return from a colour to the default one.
} // namespace Ansi

/// Builds the lines that name a failed test in the console format, from its `labels`, innermost first.
///
/// Each group around the test gets a line with `↓` before its label, the outermost first, and then the test's own label
/// has `✗` before it. With `color`, the former are faint and the latter red. Empty labels are left out, so if the
/// test's own is empty the innermost group takes its place, and if all are empty the result is too.
std::string consoleFailureLabels(const std::vector<std::string>& labels, bool color);

/// Splits `captured`, the `Debug.log` output of a test, into its lines. Each keeps its line feed, and the last has none
/// if `captured` does not end in one. The workers split the output of the tests they report in the same way.
std::vector<std::string> splitLogLines(std::string_view captured);

/// Parses `text` in the form that Elm's `String.toInt` accepts: an optional sign, then at least one decimal digit and
/// nothing else. Returns no value for any other text, nor for a magnitude from about 9e16 on.
std::optional<long long> elmStringToInt(std::string_view text);

/// Compares `a` and `b`, both UTF-8, in the order Elm gives Strings, which is that of their UTF-16 code units. Returns
/// a negative number, 0 or a positive number when `a` comes before, is equal to or comes after `b`.
///
/// This differs from the order of the bytes for a character above U+FFFF, which comes before those from U+E000 to
/// U+FFFF. A surrogate encoded on its own, in three bytes, is compared as that code unit. Other malformed input is not
/// detected, and its place in the order has no meaning.
int compareUtf16(std::string_view a, std::string_view b);

} // namespace Elm::EcoTest

#endif // ECO_TEST_REPORT_H
