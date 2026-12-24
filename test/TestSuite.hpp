// One test program holds many tests, and a test that fails must not keep the tests after it from running or go
// missing from the final count. This header is the framework that sees to that: named tests, suites that hold tests
// and other suites, a filter on test names, limits on running time, and a tally of the results.
//
// The tests defined here wrap a function, and one fails only by letting an exception escape. A check that returns false
// and is ignored checks nothing, and `rc::check`, RapidCheck's way of running a property, reports a failure in exactly
// that way. A test must therefore run its properties through `rcCheck`, which throws instead. These tests run in the
// calling process, so one that crashes ends the whole run.
//
// Three kinds of object derive from `Test`:
//
// - A leaf is one test: a `TestCase`, a `UnitTest`, or an entry that a container lists for one of its tests.
// - A `TestSuite` is a named group. Its `run(filter)` is the entry point that filters, obeys `Deadline` and counts.
// - A container is a `Test` defined elsewhere that stands for many tests and runs them itself, for example in child
//   processes. A `TestSuite` recognises one by its `collectTests`, which yields tests other than the container. It
//   runs the container once, with the filter in `CurrentFilter`, and then asks it for its counts.
//
// A filter is a plain substring of a leaf's name, and the empty filter matches every leaf. The names of suites and
// containers are not matched.
#pragma once

#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include <io.h>      // _isatty
#include <stdio.h>   // _fileno
/// The POSIX name for the Windows function that tells whether a file descriptor is a terminal. Like the macro below, it
/// is visible to every file that includes this one.
#define isatty       _isatty
/// The file descriptor of standard output, looked up at each use.
#define STDOUT_FILENO _fileno(stdout)
#endif
#include <cstdlib>
#include <stdexcept>
#include <utility>
#include <vector>
#include <rapidcheck.h>

/// Returns the compiler option that asks for MLIR as text, `" --text-mlir"`, if the environment variable
/// `ECO_TEXT_MLIR` is set to anything but `0`, and an empty string otherwise, which leaves the compiler to write
/// bytecode. The leading space lets the result be appended to a command line.
inline std::string getTextMlirFlag() {
    const char* env = std::getenv("ECO_TEXT_MLIR");
    return (env && std::string(env) != "0") ? " --text-mlir" : "";
}

namespace Testing {

/// Runs a RapidCheck property, and throws `std::runtime_error` unless it succeeds.
///
/// The arguments are those of `rc::check`: an optional description, then the property. RapidCheck prints the details,
/// such as the counterexample, to stderr. A property that RapidCheck gives up on, because too many cases were
/// discarded, throws as well, with the same message as a falsified one.
template <class... Args>
void rcCheck(Args&&... args) {
    if (!rc::check(std::forward<Args>(args)...))
        throw std::runtime_error("RapidCheck property falsified (counterexample above)");
}

// ============================================================================
// ANSI Color Support
// ============================================================================

/// ANSI escape codes for coloured and styled terminal text.
///
/// Each function that returns a code returns an empty string instead when `supportsColor` is false, so its result can
/// always be printed. The strings are literals: they are never null, and stay valid for the life of the program.
namespace Color {
    /// Returns whether standard output is a terminal. The first call decides, and later calls repeat its answer. Text
    /// written to stderr follows the same answer, whatever stderr is connected to.
    inline bool supportsColor() {
        static int cached = -1;
        if (cached == -1) {
            cached = isatty(STDOUT_FILENO) ? 1 : 0;
        }
        return cached == 1;
    }

    /// Returns the code that ends all colours and styles.
    inline const char* reset() { return supportsColor() ? "\033[0m" : ""; }

    /// Returns the code that starts bold text.
    inline const char* bold() { return supportsColor() ? "\033[1m" : ""; }
    /// Returns the code that starts dim text.
    inline const char* dim() { return supportsColor() ? "\033[2m" : ""; }
    /// Returns the code that starts italic text.
    inline const char* italic() { return supportsColor() ? "\033[3m" : ""; }

    /// Returns the code that starts red text.
    inline const char* red() { return supportsColor() ? "\033[31m" : ""; }
    /// Returns the code that starts green text.
    inline const char* green() { return supportsColor() ? "\033[32m" : ""; }
    /// Returns the code that starts yellow text.
    inline const char* yellow() { return supportsColor() ? "\033[33m" : ""; }
    /// Returns the code that starts blue text.
    inline const char* blue() { return supportsColor() ? "\033[34m" : ""; }
    /// Returns the code that starts magenta text.
    inline const char* magenta() { return supportsColor() ? "\033[35m" : ""; }
    /// Returns the code that starts cyan text.
    inline const char* cyan() { return supportsColor() ? "\033[36m" : ""; }
    /// Returns the code that starts white text.
    inline const char* white() { return supportsColor() ? "\033[37m" : ""; }
    /// Returns the code that starts gray text.
    inline const char* gray() { return supportsColor() ? "\033[90m" : ""; }

    /// Returns the code that starts bright red text.
    inline const char* brightRed() { return supportsColor() ? "\033[91m" : ""; }
    /// Returns the code that starts bright green text.
    inline const char* brightGreen() { return supportsColor() ? "\033[92m" : ""; }
    /// Returns the code that starts bright yellow text.
    inline const char* brightYellow() { return supportsColor() ? "\033[93m" : ""; }
    /// Returns the code that starts bright blue text.
    inline const char* brightBlue() { return supportsColor() ? "\033[94m" : ""; }
    /// Returns the code that starts bright magenta text.
    inline const char* brightMagenta() { return supportsColor() ? "\033[95m" : ""; }
    /// Returns the code that starts bright cyan text.
    inline const char* brightCyan() { return supportsColor() ? "\033[96m" : ""; }
}

// ============================================================================
// CurrentFilter
// ============================================================================

/// The filter that a container must apply while a `TestSuite` runs it.
///
/// `Test::runWithResult` takes no arguments, so `TestSuite::run(filter)` leaves the filter here for the length of the
/// call to the container. Each thread has a filter of its own, empty at first, so a container that starts threads
/// must read it on the thread it was called on.
class CurrentFilter {
public:
    /// Makes `filter` the calling thread's filter.
    static void set(const std::string& filter) {
        filter_ = filter;
    }

    /// Returns the calling thread's filter, which is empty if none is set. The reference is valid until the thread
    /// ends, and what it refers to changes at the thread's next `set` or `clear`.
    static const std::string& get() {
        return filter_;
    }

    /// Makes the calling thread's filter empty, which matches every test.
    static void clear() {
        filter_.clear();
    }

private:
    static inline thread_local std::string filter_;
};

// ============================================================================
// Deadline
// ============================================================================

/// The two time limits of a test run, shared by the whole process.
///
/// Both work alike and differ in what expiry is meant to say: the duration limit is a planned stop, and the timeout a
/// failure. This class only answers whether a limit has passed. `TestSuite::run(filter)` asks before each child and
/// records the answer in its result, and its caller decides what follows. A test already running is not cut short.
///
/// The limits are independent, and neither is set at first. They are plain variables with no lock, so they must not be
/// set or cleared while another thread uses them.
class Deadline {
public:
    /// Sets the duration limit to `duration` from now, replacing any earlier one.
    static void setDuration(std::chrono::seconds duration) {
        duration_ = std::chrono::steady_clock::now() + duration;
    }

    /// Sets the timeout to `timeout` from now, replacing any earlier one.
    static void setTimeout(std::chrono::seconds timeout) {
        timeout_ = std::chrono::steady_clock::now() + timeout;
    }

    /// Removes both limits.
    static void clear() {
        duration_ = std::nullopt;
        timeout_ = std::nullopt;
    }

    /// Returns whether the duration limit has passed. Without one, returns false.
    static bool durationExpired() {
        if (!duration_.has_value()) {
            return false;
        }
        return std::chrono::steady_clock::now() >= duration_.value();
    }

    /// Returns whether the timeout has passed. Without one, returns false.
    static bool timeoutExpired() {
        if (!timeout_.has_value()) {
            return false;
        }
        return std::chrono::steady_clock::now() >= timeout_.value();
    }

    /// Returns whether either limit has passed.
    static bool expired() {
        return durationExpired() || timeoutExpired();
    }

    /// Returns whether neither limit has passed.
    static bool ok() {
        return !expired();
    }

private:
    // When each limit passes. Empty when that limit is not set.
    static inline std::optional<std::chrono::steady_clock::time_point> duration_;
    static inline std::optional<std::chrono::steady_clock::time_point> timeout_;
};

// ============================================================================
// Test Results
// ============================================================================

/// A test that failed, as listed in a `TestSuiteResult`.
struct FailedTest {
    std::string name;
};

/// The tally of one `TestSuite::run(filter)`. Every count is of leaves, so a container adds one for each of its tests.
///
/// `tests_run` can be less than `tests_total`: tests not reached before a limit passed, and tests a container skipped,
/// are counted neither as passed nor as failed.
struct TestSuiteResult {
    size_t tests_run = 0;
    size_t tests_passed = 0;
    size_t tests_failed = 0;
    size_t tests_total = 0;         ///< Tests whose names match the filter, whether or not they ran.
    /// Whether the run stopped early because the duration limit had passed. A limit that passes during the last child
    /// of the run is not noticed.
    bool duration_expired = false;
    /// The same for the timeout.
    bool timeout_expired = false;
    std::chrono::milliseconds elapsed{0};
    std::vector<FailedTest> failed_tests;
};

// ============================================================================
// Test (Abstract Base), TestCase, and TestSuite
// ============================================================================

/// Something that can be listed, filtered and run as a test: a leaf, a `TestSuite`, or a container (see the top of this
/// file).
///
/// An implementation that is a container must yield tests other than itself from `collectTests`, and its
/// `runWithResult` must run only the tests that match `CurrentFilter::get()`.
class Test {
public:
    virtual ~Test() = default;

    /// Runs the test without returning a verdict. `TestCase` and `UnitTest` let an exception from the test function
    /// escape to the caller.
    virtual void run() const = 0;

    /// Runs the test and returns whether it passed. An implementation must report a failure by returning false, not by
    /// throwing: `TestSuite` does not catch what escapes from here.
    virtual bool runWithResult() const = 0;

    /// Returns the name of the test or suite. An implementation must keep the reference valid for as long as the test
    /// exists.
    virtual const std::string& getName() const = 0;

    /// Returns the number of leaves: 1 for a single test, and the sum over the children for a suite.
    virtual size_t countTests() const = 0;

    /// Appends to `out` the leaves whose names contain `pattern`, or every leaf if `pattern` is empty. What `out`
    /// already holds is kept. The pointers are not null, and refer to objects this test owns or to the test itself, so
    /// they must not be used after it is destroyed. A leaf listed by a container may exist only to be listed: its
    /// `runWithResult` may return true without running the test.
    virtual void collectTests(std::vector<const Test*>& out,
                              const std::string& pattern = "") const = 0;

    /// Returns whether the `getLast` functions below describe the latest run. Only containers need them. For a
    /// container that returns false, `TestSuite::run(filter)` counts every matching test as passed, whatever
    /// `runWithResult` returned.
    virtual bool hasDetailedResults() const { return false; }

    /// Returns how many tests passed in the latest `runWithResult`. Meaningful only if `hasDetailedResults` returns
    /// true.
    virtual size_t getLastPassCount() const { return 0; }
    /// Returns how many tests failed in the latest `runWithResult`. Meaningful only if `hasDetailedResults` returns
    /// true.
    virtual size_t getLastFailCount() const { return 0; }

    /// Returns the names of the tests that failed in the latest `runWithResult`. Meaningful only if
    /// `hasDetailedResults` returns true. An override must keep the reference valid until the next run or until the
    /// test is destroyed.
    virtual const std::vector<std::string>& getLastFailedTests() const {
        static const std::vector<std::string> empty;
        return empty;
    }
};

/// A single named test that prints no verdict when it passes, meant for a function that runs a property with `rcCheck`.
///
/// The function is called once per run. How many cases a property tries is RapidCheck's setting, not this class's.
class TestCase : public Test {
public:
    /// Creates a test called `name` that runs `func`. `func` fails the test by throwing.
    TestCase(std::string name, std::function<void()> func)
        : name_(std::move(name)), testFunc_(std::move(func)) {}

    /// Prints the name, then calls the test function.
    void run() const override {
        std::cout << "- " << Color::bold() << name_ << Color::reset() << std::endl;
        testFunc_();
    }

    /// Prints the name, then calls the test function. Any exception, whether or not it is a `std::exception`, fails the
    /// test and is reported on stderr.
    bool runWithResult() const override {
        std::cout << "- " << Color::bold() << name_ << Color::reset() << std::endl;
        try {
            testFunc_();
            return true;
        } catch (const std::exception& e) {
            // RapidCheck prints its own counterexample, but the message of any other exception appears only here.
            std::cerr << Color::red() << "  FAIL: " << name_ << ": " << e.what()
                      << Color::reset() << std::endl;
            return false;
        } catch (...) {
            std::cerr << Color::bold() << Color::red() << "Unknown exception in test: "
                      << Color::reset() << name_ << std::endl;
            return false;
        }
    }

    const std::string& getName() const override {
        return name_;
    }

    /// Returns the test function, so that another runner can call it without the name being printed. The reference is
    /// valid for as long as this test exists.
    const std::function<void()>& getFunc() const {
        return testFunc_;
    }

    size_t countTests() const override {
        return 1;
    }

    void collectTests(std::vector<const Test*>& out,
                      const std::string& pattern = "") const override {
        if (pattern.empty() || name_.find(pattern) != std::string::npos) {
            out.push_back(this);
        }
    }

private:
    std::string name_;
    std::function<void()> testFunc_;
};

/// A single named test that prints `OK` or `FAILED`, meant for a function that checks fixed inputs or one code path.
///
/// Failure is decided as in `TestCase`, but there is no access to the function for another runner. The function is
/// called once per run, and a property inside it still tries as many cases as RapidCheck is set to.
class UnitTest : public Test {
public:
    /// Creates a test called `name` that runs `func`. `func` fails the test by throwing.
    UnitTest(std::string name, std::function<void()> func)
        : name_(std::move(name)), testFunc_(std::move(func)) {}

    /// Prints the name, calls the test function, and prints `OK` if it returns.
    void run() const override {
        std::cout << "- " << Color::bold() << name_ << Color::reset() << std::endl;
        testFunc_();
        std::cout << Color::bold() << Color::green() << "OK" << Color::reset() << std::endl;
    }

    /// Prints the name, calls the test function, and prints the outcome: `OK` to stdout, or `FAILED` with the reason to
    /// stderr. Any exception, whether or not it is a `std::exception`, fails the test.
    bool runWithResult() const override {
        std::cout << "- " << Color::bold() << name_ << Color::reset() << std::endl;
        try {
            testFunc_();
            std::cout << Color::bold() << Color::green() << "OK" << Color::reset() << std::endl;
            return true;
        } catch (const std::exception& e) {
            std::cerr << Color::bold() << Color::red() << "FAILED" << Color::reset()
                      << ": " << Color::red() << e.what() << Color::reset() << std::endl;
            return false;
        } catch (...) {
            std::cerr << Color::bold() << Color::red() << "FAILED" << Color::reset()
                      << ": " << Color::red() << "Unknown exception" << Color::reset() << std::endl;
            return false;
        }
    }

    const std::string& getName() const override {
        return name_;
    }

    size_t countTests() const override {
        return 1;
    }

    void collectTests(std::vector<const Test*>& out,
                      const std::string& pattern = "") const override {
        if (pattern.empty() || name_.find(pattern) != std::string::npos) {
            out.push_back(this);
        }
    }

private:
    std::string name_;
    std::function<void()> testFunc_;
};

/// A named group of tests, which may include other suites, that runs them in the order they were added.
///
/// A suite owns its children. It can be moved but not copied, and moving it takes the children along.
class TestSuite : public Test {
public:
    /// Creates an empty suite. `run(filter)` prints no heading for a suite whose name is empty.
    explicit TestSuite(std::string name) : name_(std::move(name)) {}

    /// Adds a test that prints no verdict when it passes.
    void add(TestCase test) {
        children_.push_back(std::make_unique<TestCase>(std::move(test)));
    }

    /// Adds a test that prints its outcome.
    void add(UnitTest test) {
        children_.push_back(std::make_unique<UnitTest>(std::move(test)));
    }

    /// Adds a suite as one child, with all its tests.
    void add(TestSuite suite) {
        children_.push_back(std::make_unique<TestSuite>(std::move(suite)));
    }

    /// Adds a test of any kind, which is how a container is added. `test` must not be null.
    void add(std::unique_ptr<Test> test) {
        children_.push_back(std::move(test));
    }

    const std::string& getName() const override {
        return name_;
    }

    size_t countTests() const override {
        size_t count = 0;
        for (const auto& child : children_) {
            count += child->countTests();
        }
        return count;
    }

    void collectTests(std::vector<const Test*>& out,
                      const std::string& pattern = "") const override {
        for (const auto& child : children_) {
            child->collectTests(out, pattern);
        }
    }

    /// Returns whether any leaf below this suite has a name that contains `pattern`. With an empty `pattern`, returns
    /// whether there are any leaves.
    bool hasMatchingTests(const std::string& pattern) const {
        std::vector<const Test*> matches;
        collectTests(matches, pattern);
        return !matches.empty();
    }

    /// Returns the names of all the leaves below this suite, in the order `collectTests` lists them.
    std::vector<std::string> listTests() const {
        std::vector<const Test*> tests;
        collectTests(tests);
        std::vector<std::string> names;
        names.reserve(tests.size());
        for (const auto* test : tests) {
            names.push_back(test->getName());
        }
        return names;
    }

    /// Calls `run` on each child, with no headings, filter or time limits. An exception from a child escapes, and the
    /// children after it do not run.
    void run() const override {
        for (const auto& child : children_) {
            child->run();
        }
    }

    /// Calls `runWithResult` on every child, even after one fails, and returns whether all passed. It prints no
    /// headings of its own and checks no time limits.
    bool runWithResult() const override {
        bool all_passed = true;
        for (const auto& child : children_) {
            if (!child->runWithResult()) {
                all_passed = false;
            }
        }
        return all_passed;
    }

    /// Runs the leaves whose names contain `filter`, or all of them if it is empty, and returns the tally.
    ///
    /// A suite with no matching leaf is passed over. Any other, when it is reached, prints its name as a heading,
    /// indented by its depth below this suite, unless the name is empty. If a `Deadline` limit has passed when a child
    /// is reached, whether or not that child matches, the run stops there and the result says which limit it was. A
    /// container is one child, so no limit is checked here while it runs.
    TestSuiteResult run(const std::string& filter) const {
        TestSuiteResult result;
        auto start_time = std::chrono::steady_clock::now();

        std::vector<const Test*> allMatching;
        collectTests(allMatching, filter);
        result.tests_total = allMatching.size();

        runHierarchical(filter, result, 0);

        auto end_time = std::chrono::steady_clock::now();
        result.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            end_time - start_time);

        return result;
    }

    /// Returns the number of direct children.
    size_t size() const {
        return children_.size();
    }

    /// Returns the direct children, none of them null, in the order they were added. The reference is valid for as long
    /// as this suite exists. Adding a child invalidates iterators into the vector, but not pointers to the children.
    const std::vector<std::unique_ptr<Test>>& getChildren() const {
        return children_;
    }

private:
    std::string name_;
    std::vector<std::unique_ptr<Test>> children_;

    /// Runs the matching leaves below this suite as `run(filter)` describes, and adds their outcomes to `result`. It
    /// does not set `tests_total` or `elapsed`. `depth` is the number of suites above this one in the run, and sets
    /// the heading's indent.
    void runHierarchical(const std::string& filter, TestSuiteResult& result,
                         int depth) const {
        if (!hasMatchingTests(filter)) {
            return;
        }

        if (!name_.empty()) {
            std::string indent(depth * 2, ' ');
            std::cout << indent << Color::bold() << Color::cyan()
                      << "=== " << name_ << " ===" << Color::reset() << std::endl;
        }

        for (const auto& child : children_) {
            if (Deadline::timeoutExpired()) {
                result.timeout_expired = true;
                return;
            }
            if (Deadline::durationExpired()) {
                result.duration_expired = true;
                return;
            }

            if (auto* suite = dynamic_cast<const TestSuite*>(child.get())) {
                suite->runHierarchical(filter, result, depth + 1);
            } else {
                std::vector<const Test*> matchingTests;
                child->collectTests(matchingTests, filter);

                if (!matchingTests.empty()) {
                    // A leaf collects itself, and a container collects other objects, even when only one matches.
                    bool isSimpleTest = (matchingTests.size() == 1 &&
                                         matchingTests[0] == child.get());

                    if (isSimpleTest) {
                        bool passed = child->runWithResult();
                        result.tests_run++;
                        if (passed) {
                            result.tests_passed++;
                        } else {
                            result.tests_failed++;
                            result.failed_tests.push_back({child->getName()});
                        }
                    } else {
                        // The returned verdict is ignored: the outcome is taken from the counts below.
                        CurrentFilter::set(filter);
                        child->runWithResult();
                        CurrentFilter::clear();

                        if (child->hasDetailedResults()) {
                            result.tests_run += child->getLastPassCount() + child->getLastFailCount();
                            result.tests_passed += child->getLastPassCount();
                            result.tests_failed += child->getLastFailCount();

                            for (const auto& name : child->getLastFailedTests()) {
                                result.failed_tests.push_back({name});
                            }
                        } else {
                            // Nothing says which of its tests failed, so all are counted as passed.
                            size_t numTests = matchingTests.size();
                            result.tests_run += numTests;
                            result.tests_passed += numTests;
                        }
                    }
                }
            }
        }
    }
};

}  // namespace Testing
