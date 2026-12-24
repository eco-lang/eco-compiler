//===- ExternalSort.hpp - The console's `-v` listing, sorted on disk --------===//
//
// With `-v`, the console report includes a list of the tests and whether each passed. This component makes that list,
// and because a run can have more tests than should be held in memory, it does not need to hold them all there at once.
//
// The list is a tree printed as indented lines. A test is known by its *path*: the labels of the groups around it,
// outermost first, and then its own, if it has one. The last label in the path is printed on the test's own line.
// Each label before it gets a line as a group, and under that line, indented further, is everything whose path goes
// on beyond that label. A test with no label of its own is therefore not under its innermost group: it is printed
// with that group's label, at that group's level.
//
// The tests come from the file of test records, which has them in no useful order. If the paths are sorted so that
// everything under one group's line is together, the tree can be printed in one pass that remembers only which groups
// are open. So the component has three parts: `compareListing` is the order, `formatListing` prints tests that are
// already in that order, and `writeListing` sorts the records and prints them. It sorts in memory if they fit in a
// given amount, and otherwise with temporary files.
//
// The layout is that of the list elm-test-rs prints, apart from the order of the tests in a group, as `Report.hpp`
// says.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_EXTERNAL_SORT_H
#define ECO_TEST_EXTERNAL_SORT_H

#include "Report.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/// One test in the listing.
struct ListingEntry {
    /// The labels, outermost first, which is the reverse of their order in a test record. The last is printed as the
    /// test's name and the others as groups. A `Test.todo` has no label of its own, so its last, if there is one, is
    /// that of a group. The path is empty for a test with no labels, such as a `Test.todo` outside every group.
    std::vector<std::string> path;
    bool passed = false;  ///< False for a todo as well as for a failure.
};

/// Compares `a` and `b` in the order of the listing. Returns a negative number, 0 or a positive number when `a` comes
/// before, ties with or comes after `b`.
///
/// At each level the tests come before the groups, and each of the two kinds is in the order that `compareUtf16` gives
/// their labels. `passed` is not compared, so two tests with the same path tie.
///
/// Neither path may be empty if the result is to be used for sorting: an empty path ties with every other.
int compareListing(const ListingEntry& a, const ListingEntry& b);

/// Returns the lines of the listing for `entries`, which must be in the order of `compareListing`.
///
/// A test's line shows the last label of its path, and the labels before it are the groups around it. Each line is
/// indented by two spaces for each group around it. A group's line has `↓` before the label, and a test's has `✓
/// PASSED: ` or `✗ FAILED: `. With `color`, the lines of tests that did not pass are red. An entry with an empty path
/// is left out.
///
/// A listing can be made in several calls, each continuing where the last stopped. `open` holds the labels before the
/// last in the path of the last test printed, outermost first. It must be empty for the first call and is updated by
/// each, so that a group that continues from one call to the next gets no second line.
std::string formatListing(const std::vector<ListingEntry>& entries, std::vector<std::string>& open, bool color);

/// Writes to `out` the listing of the tests in `recordsFile`, a `records.jsonl` file, which must be completely written.
///
/// Each line of the file that is not empty must be a JSON object with an array `labels`, innermost first. The test
/// passed if the object's `status` is "pass". Records with the same labels each get a line, in the order of the file.
/// Only tests with a record are listed, so the file must have records of passing tests too if those are wanted. A file
/// that does not exist, or cannot be opened, gives an empty listing. A record whose `labels` is empty gets no line, and
/// because it ties with every other in `compareListing`, the other lines can come out in the wrong order.
///
/// `memoryCap` is about how many bytes of tests are collected for sorting at one time. The size of a test is estimated,
/// and the test that reaches the cap is still taken in. If the cap is reached, the sort uses files in `tmpDir`, an
/// existing directory, named `listing-run-0` and so on, replacing any that are there. All of them are open at once at
/// the end, with one test of each in memory, so a very small cap can need too many open files.
///
/// Returns false, with a message in `error` that names the file concerned, if a line is not an object with an array
/// `labels`, or if a temporary file cannot be created, written or opened. Nothing has been written to `out` then, and
/// temporary files can be left behind. After success they have been removed, as far as that was possible. An error
/// while reading any of the files is not reported as such, and can leave tests out of the listing. A failure to write
/// to `out` is seen only in `OutputSink::failed`.
bool writeListing(const std::filesystem::path& recordsFile, const std::filesystem::path& tmpDir, bool color,
                  OutputSink& out, std::string& error, std::size_t memoryCap = 64 * 1024 * 1024);

} // namespace Elm::EcoTest

#endif // ECO_TEST_EXTERNAL_SORT_H
