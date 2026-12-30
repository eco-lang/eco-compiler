#pragma once

// Code generation has a family of operations, `eco.span.*`, that read and write the contents of a heap object directly.
// A span is a run of elements inside a Bytes, a String, an array or a chunk of a list, and a cursor is a position in a
// span together with the span's end. A mistake in how these operations are lowered would give a program wrong data, or
// leave a cursor pointing at memory that the garbage collector has moved. This suite runs the MLIR programs in
// `test/span-codegen/`, its fixtures, which look for such mistakes.
//
// Most fixtures use `eco.span` operations themselves. The others use operations on whole arrays and lists. One is
// `eco.array.map`, which the compiler expands into a loop over spans. Most fixtures run a program and check what it
// prints. Some instead check the text of the generated code, and some check that a wrong program is rejected with a
// given message.
//
// A fixture says in `// RUN:` lines how it is run, and in `// CHECK` lines what the output must contain.
// `CodegenIsolatedTest::runFixture` interprets them, by the same rules as for the fixtures of `test/codegen/`. The file
// comment of `test/codegen/CodegenIsolatedTest.hpp` gives those rules and their limits. This file only finds the
// fixtures and runs each in a spawned process of its own, so that a crash or a hang fails that fixture alone.
//
// Among what is not tested:
//
// - Whether the fixtures were found. If the directory is missing, the suite is empty and nothing fails.
// - The whole of a printed number, in many fixtures. A directive such as `CHECK: 0` is met by any output after the
//   previous match that contains that digit, such as `10`.
// - Anything on Windows or macOS, where `test/main.cpp` leaves the fixtures out.

#include "../codegen/CodegenIsolatedTest.hpp"
#include "../IsolatedTestRunner.hpp"
#include "../TestSuite.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace SpanCodegenTest {

// ============================================================================
// Helper Functions
// ============================================================================

/// Returns the path of the directory `test/span-codegen`, looked for in the current directory, its parent and its
/// grandparent.
///
/// If none of them has it, returns `/work/test/span-codegen`, which may not exist.
inline std::string getSpanCodegenTestDir() {
    std::vector<std::string> candidates = {
        "test/span-codegen",
        "../test/span-codegen",
        "../../test/span-codegen",
    };

    for (const auto& dir : candidates) {
        if (std::filesystem::exists(dir) && std::filesystem::is_directory(dir)) {
            return std::filesystem::absolute(dir).string();
        }
    }

    return "/work/test/span-codegen";
}

/// Runs the fixture at `testPath` in this process, and throws if it fails, as `CodegenIsolatedTest::runFixture` does.
///
/// A child process of the suite calls this. A fixture that crashes can end the calling process.
inline void runSpanCodegenTest(const std::string& testPath) {
    CodegenIsolatedTest::runFixture(testPath);
}

// ============================================================================
// Test Discovery
// ============================================================================

/// Returns the paths of the `.mlir` files directly in `testDir`, sorted. Returns none if it is not a directory.
inline std::vector<std::string> discoverTests(const std::string& testDir) {
    std::vector<std::string> tests;

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        return tests;
    }

    for (const auto& entry : std::filesystem::directory_iterator(testDir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".mlir") {
            tests.push_back(entry.path().string());
        }
    }

    std::sort(tests.begin(), tests.end());
    return tests;
}

// ============================================================================
// Test Entry for Listing
// ============================================================================

/// The name and path of one fixture, as a `Testing::Test`, so that the framework can list and filter fixtures.
///
/// It does not run the fixture: `run` does nothing and `runWithResult` returns true.
/// `SpanCodegenParallelTestSuite` runs it.
class SpanCodegenTestEntry : public Testing::Test {
public:
    /// Creates the entry for the fixture at `path`, listed as `name`.
    SpanCodegenTestEntry(std::string name, std::string path)
        : name_(std::move(name)), path_(std::move(path)) {}

    void run() const override {}

    bool runWithResult() const override { return true; }

    const std::string& getName() const override { return name_; }
    /// Returns the path of the fixture. The reference is valid while the entry exists.
    const std::string& getPath() const { return path_; }
    size_t countTests() const override { return 1; }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        if (pattern.empty() || name_.find(pattern) != std::string::npos) {
            out.push_back(this);
        }
    }

private:
    std::string name_;
    std::string path_;
};

// ============================================================================
// Parallel Test Suite
// ============================================================================

/// The fixtures of one directory as a single test, which runs several of them at once.
///
/// Each fixture is a test of its own in listings, filters and counts, named `codegen-span/<file>`. It runs in a spawned
/// process. `IsolatedTestRunner` sets its time limit, and `eco_test::kMaxParallelChildren` is the largest number that
/// run at once. The result of a fixture is printed when it ends, so the results are not in order. Interrupting the run
/// with SIGINT (Ctrl+C) kills the fixtures that are running, and counts these and the ones not started as failed.
///
/// `run` and `runWithResult` take the filter from `Testing::CurrentFilter`.
class SpanCodegenParallelTestSuite : public Testing::Test {
public:
    /// Creates a suite of the `.mlir` files directly in `testDir`. It is empty if that is not a directory.
    explicit SpanCodegenParallelTestSuite(const std::string& testDir) : name_("Span-Codegen") {
        auto testPaths = discoverTests(testDir);

        for (const auto& path : testPaths) {
            std::string filename = std::filesystem::path(path).filename().string();
            std::string testName = "codegen-span/" + filename;
            testEntries_.push_back(std::make_unique<SpanCodegenTestEntry>(testName, path));
        }
    }

    void run() const override {
        runWithResult();
    }

    bool runWithResult() const override {
        return runFiltered(Testing::CurrentFilter::get());
    }

    const std::string& getName() const override {
        return name_;
    }

    size_t countTests() const override {
        return testEntries_.size();
    }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        for (const auto& entry : testEntries_) {
            entry->collectTests(out, pattern);
        }
    }

    /// Runs the fixtures whose names contain `filter`, or all if it is empty, and returns whether none failed.
    ///
    /// Blocks until they have ended. Returns true also if no name matches. The results that `getLastPassCount` and its
    /// neighbours return are replaced.
    bool runFiltered(const std::string& filter) const {
        std::vector<std::string> pathsToRun;
        std::vector<std::string> namesToRun;

        for (const auto& entry : testEntries_) {
            const std::string& name = entry->getName();
            if (filter.empty() || name.find(filter) != std::string::npos) {
                pathsToRun.push_back(
                    static_cast<const SpanCodegenTestEntry*>(entry.get())->getPath());
                namesToRun.push_back(name);
            }
        }

        if (pathsToRun.empty()) {
            lastPassCount_ = 0;
            lastFailCount_ = 0;
            lastFailedTests_.clear();
            return true;
        }

        auto summary = IsolatedTestRunner::runTestsParallel(
            pathsToRun,
            namesToRun,
            "span-codegen"   // `runIsolatedChild` in test/main.cpp maps this word to `runSpanCodegenTest`
        );

        lastPassCount_ = summary.passCount;
        lastFailCount_ = summary.failCount;
        lastFailedTests_ = summary.failedTests;

        return summary.failCount == 0;
    }

    /// Returns the entries of all fixtures, sorted by path. The reference is valid while the suite exists.
    const std::vector<std::unique_ptr<SpanCodegenTestEntry>>& getEntries() const {
        return testEntries_;
    }

    bool hasDetailedResults() const override { return true; }
    size_t getLastPassCount() const override { return lastPassCount_; }
    size_t getLastFailCount() const override { return lastFailCount_; }
    const std::vector<std::string>& getLastFailedTests() const override { return lastFailedTests_; }

private:
    std::string name_;
    std::vector<std::unique_ptr<SpanCodegenTestEntry>> testEntries_;

    // The results of the last run. They are mutable because the framework's functions that run a test are const.
    mutable size_t lastPassCount_ = 0;
    mutable size_t lastFailCount_ = 0;
    mutable std::vector<std::string> lastFailedTests_;
};

/// Creates the suite of the fixtures in `getSpanCodegenTestDir()`.
///
/// If that directory does not exist, prints a warning on stderr and returns an empty suite, which passes.
inline std::unique_ptr<SpanCodegenParallelTestSuite> buildSpanCodegenTestSuite() {
    std::string testDir = getSpanCodegenTestDir();

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        std::cerr << "Warning: Could not find span-codegen test directory: " << testDir << std::endl;
    }

    return std::make_unique<SpanCodegenParallelTestSuite>(testDir);
}

}  // namespace SpanCodegenTest
