//===- ExternalSort.hpp - The console's `-v` listing, sorted on disk --------===//
//
// With `-v` the console reporter prints a tree of every test before its summary
// (elm-test-runner's `formatTestListing`). elm-test-runner builds the tree in memory from every result; eco-test
// keeps no result in memory, so the listing is made at the end from `records.jsonl` (which then holds every test)
// by an external merge sort (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md §6):
//
//   1. read the records, keeping each one's label path (outermost first) and whether it passed;
//   2. sort chunks of at most `memoryCap` bytes in memory and write each to a run file;
//   3. merge the runs (k-way) and print the tree with a stack of the open groups.
//
// The order reproduces the tree's layout: at each level a test sorts before every group (elm-test-runner prints
// a level's tests, then its groups), and labels compare as Elm's `Dict` compares Strings, by UTF-16 code units.
// elm-test-runner prints a level's tests in arrival order, which is not deterministic either; eco-test sorts them
// by label too (a documented difference).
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

/**
 * One test in the listing.
 */
struct ListingEntry {
    std::vector<std::string> path;  // Its labels, outermost first; the last is the test's own.
    bool passed = false;            // A pass, else a failure or todo.
};

// Orders two entries as the listing prints them: component by component, a test (the last component) before a
// group of the same level, then by UTF-16 order of the labels. Returns <0, 0 or >0.
int compareListing(const ListingEntry& a, const ListingEntry& b);

// Formats the listing lines of `entries`, already in `compareListing` order, as elm-test-runner's
// `formatListingLine` writes them ("  " per level; "↓ group", "✓ PASSED: test", and a red "✗ FAILED: test").
// `open` is the stack of open groups, carried between calls.
std::string formatListing(const std::vector<ListingEntry>& entries, std::vector<std::string>& open, bool color);

// Reads the records of `recordsFile` (records.jsonl), sorts them on disk in `tmpDir` with at most `memoryCap` bytes
// of entries in memory, and writes the listing to `out`. Returns false with `error` set on an IO or parse failure.
bool writeListing(const std::filesystem::path& recordsFile, const std::filesystem::path& tmpDir, bool color,
                  OutputSink& out, std::string& error, std::size_t memoryCap = 64 * 1024 * 1024);

} // namespace Elm::EcoTest

#endif // ECO_TEST_EXTERNAL_SORT_H
