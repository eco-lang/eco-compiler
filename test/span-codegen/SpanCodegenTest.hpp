#pragma once

// Driver for the span-codegen .mlir suite (test/span-codegen/*.mlir: eco.span
// op fixtures). Each fixture runs through the codegen suite's fixture
// runner (CodegenIsolatedTest::runFixture), so the RUN-line, exit-status,
// FileCheck-prefix and CHECK-order rules, the region-nursery guard and the
// subprocess routing of crashing fixtures are the same in both suites; see
// the header comment of codegen/CodegenIsolatedTest.hpp.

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

/**
 * Get the span-codegen test directory path.
 */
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

/**
 * Run a single span-codegen test (every RUN line).
 * Throws std::runtime_error on failure.
 */
inline void runSpanCodegenTest(const std::string& testPath) {
    CodegenIsolatedTest::runFixture(testPath);
}

// ============================================================================
// Test Discovery
// ============================================================================

/**
 * Discover all .mlir test files in the span-codegen test directory.
 */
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

/**
 * A simple Test wrapper for listing purposes.
 */
class SpanCodegenTestEntry : public Testing::Test {
public:
    SpanCodegenTestEntry(std::string name, std::string path)
        : name_(std::move(name)), path_(std::move(path)) {}

    void run() const override {}

    bool runWithResult() const override { return true; }

    const std::string& getName() const override { return name_; }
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

/**
 * Parallel test suite for span-codegen tests.
 *
 * This suite runs all .mlir eco.span tests in parallel and prints
 * results immediately as each test completes.
 *
 * Key features:
 * - Parallel execution with configurable worker count
 * - 60 second timeout per test
 * - Clean shutdown on SIGINT (Ctrl+C)
 * - Immediate output as tests complete
 * - Supports filtering via --filter
 * - Process isolation protects against crashes
 */
class SpanCodegenParallelTestSuite : public Testing::Test {
public:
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

    /**
     * Run tests matching the filter pattern.
     */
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
            "span-codegen"   // the child runs runSpanCodegenTest(path) (main's runIsolatedChild)
        );

        lastPassCount_ = summary.passCount;
        lastFailCount_ = summary.failCount;
        lastFailedTests_ = summary.failedTests;

        return summary.failCount == 0;
    }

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

    mutable size_t lastPassCount_ = 0;
    mutable size_t lastFailCount_ = 0;
    mutable std::vector<std::string> lastFailedTests_;
};

/**
 * Build the complete span-codegen test suite with parallel execution.
 * Call this from main.cpp to integrate with the test framework.
 */
inline std::unique_ptr<SpanCodegenParallelTestSuite> buildSpanCodegenTestSuite() {
    std::string testDir = getSpanCodegenTestDir();

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        std::cerr << "Warning: Could not find span-codegen test directory: " << testDir << std::endl;
    }

    return std::make_unique<SpanCodegenParallelTestSuite>(testDir);
}

}  // namespace SpanCodegenTest
