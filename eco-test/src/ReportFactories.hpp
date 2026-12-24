//===- ReportFactories.hpp - The constructors of the five reporters ----------===//
//
// The class of each reporter is private to its own source file, so something has to let `makeReporter` create one
// without seeing the class. That is what the functions here are for: each creates one kind of reporter and is defined
// in that reporter's file. Other code calls `makeReporter`, declared in Report.hpp, which chooses among them.
//
// The header also declares `Spool`, defined in Report.cpp, which the JUnit and Exercism reporters share. Both formats
// put something before the tests that is known only when the run ends: the number of failures, or whether the run
// passed. So the tests wait in a file until then.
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

/// A file that collects the body of a report until the part before it can be written.
///
/// A spool is used in three steps: `setPath` names the file, `append` adds text to it, and `copyTo` closes it and
/// copies the text to the output, a block at a time, so that a long body is not held in memory as a whole. The file is
/// created by the first `append` of text that is not empty, and replaces a file already at that path. It is left on
/// disk.
///
/// The destructor closes the file if it is still open, and ignores an error in doing so. A spool must not be copied,
/// although the compiler allows it, nor moved, which would copy it: if the file is open, both objects would close it.
class Spool {
public:
    ~Spool();

    /// Sets the path of the file, without creating it. This must be called before the first `append`.
    void setPath(const std::filesystem::path& path) { path_ = path; }

    /// Adds `text` at the end. After a failure to open or write the file, further text is ignored, and `copyTo` reports
    /// the failure. This must not be called after `copyTo`, because it would start the file afresh.
    void append(std::string_view text);

    /// Returns whether the spool has taken no text. This is also true when text was appended but the file could not be
    /// opened, a failure that only `copyTo` reports.
    bool empty() const { return bytes_ == 0; }

    /// Closes the file and copies its text to `out`. If no text was appended, this succeeds and writes nothing.
    ///
    /// Returns false, with a message in `error`, if the file could not be written or cannot be opened for reading.
    /// Nothing has then been written to `out`. If it returns true, `error` is unchanged. Two failures are not reported
    /// here: an error while reading, which cuts the text short, and a failure of `out`, which only `OutputSink::failed`
    /// tells.
    bool copyTo(OutputSink& out, std::string& error);

private:
    std::filesystem::path path_;
    std::FILE* file_ = nullptr;     ///< Owned. Null before the file is opened and after `copyTo` has closed it.
    unsigned long long bytes_ = 0;  ///< The bytes given to the file, those of a failed write included.
    bool failed_ = false;           ///< Opening, writing or closing the file has failed, but not reading it back.
};

/// Creates the reporter for the `console` format, which styles parts of its own text, such as the summary, with ANSI
/// escape sequences if `color` is true. The text of a result is passed on as it is. The reporter keeps a reference to
/// `out`, which must outlive it.
std::unique_ptr<Reporter> makeConsoleReporter(OutputSink& out, bool color);

/// Creates the reporter for the `consoleDebug` format. The reporter keeps a reference to `out`, which must outlive it.
std::unique_ptr<Reporter> makeConsoleDebugReporter(OutputSink& out);

/// Creates the reporter for the `json` format, which is one JSON object on each line. The reporter keeps a reference to
/// `out`, which must outlive it.
std::unique_ptr<Reporter> makeJsonReporter(OutputSink& out);

/// Creates the reporter for the `junit` format, which is XML. It spools the test cases to `junit.body` in the results
/// directory. The reporter keeps a reference to `out`, which must outlive it.
std::unique_ptr<Reporter> makeJunitReporter(OutputSink& out);

/// Creates the reporter for the `exercism` format, which is one JSON object. It spools the objects of the tests to
/// `exercism.body` in the results directory. The reporter keeps a reference to `out`, which must outlive it.
std::unique_ptr<Reporter> makeExercismReporter(OutputSink& out);

} // namespace Elm::EcoTest

#endif // ECO_TEST_REPORT_FACTORIES_H
