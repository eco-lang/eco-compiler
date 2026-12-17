//===- ReportFactories.hpp - The constructors of the five reporters ----------===//
//
// One function per reporter file (ReportConsole.cpp, ReportConsoleDebug.cpp, ReportJson.cpp, ReportJunit.cpp,
// ReportExercism.cpp); `makeReporter` (Report.cpp) picks one.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_REPORT_FACTORIES_H
#define ECO_TEST_REPORT_FACTORIES_H

#include "Report.hpp"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace Elm::EcoTest {

/**
 * A spool file: text appended during the run, copied to the output at the end in 1 MiB blocks (JUnit's test cases,
 * Exercism's test objects). Opened lazily on the first append.
 */
class Spool {
public:
    ~Spool();

    // Sets the file; nothing is created until the first `append`.
    void setPath(const std::filesystem::path& path) { path_ = path; }

    // Appends `text`. A failure to write is remembered and reported by `copyTo`.
    void append(std::string_view text);

    // Tells whether anything has been appended.
    bool empty() const { return bytes_ == 0; }

    // Closes the file and copies it to `out`. Returns false with `error` set when it cannot be written or read.
    bool copyTo(OutputSink& out, std::string& error);

private:
    std::filesystem::path path_;  // The spool file.
    std::FILE* file_ = nullptr;   // Open while appending.
    unsigned long long bytes_ = 0;  // Bytes appended.
    bool failed_ = false;         // Opening or writing failed.
};

// elm-test-runner's ConsoleColor reporter, with colour or monochrome.
std::unique_ptr<Reporter> makeConsoleReporter(OutputSink& out, bool color);

// elm-test-runner's ConsoleDebug reporter.
std::unique_ptr<Reporter> makeConsoleDebugReporter(OutputSink& out);

// elm-test-runner's Json reporter (NDJSON).
std::unique_ptr<Reporter> makeJsonReporter(OutputSink& out);

// elm-test-runner's Junit reporter, test cases spooled to `junit.body`.
std::unique_ptr<Reporter> makeJunitReporter(OutputSink& out);

// elm-test-runner's Exercism reporter, test objects spooled to `exercism.body`.
std::unique_ptr<Reporter> makeExercismReporter(OutputSink& out);

} // namespace Elm::EcoTest

#endif // ECO_TEST_REPORT_FACTORIES_H
