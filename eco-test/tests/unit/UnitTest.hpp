//===- UnitTest.hpp - The eco-test-unit harness -----------------------------===//
//
// eco-test's own C++ code needs unit tests, and this harness lets them be written with no test library to depend on.
//
// A test case is a named function body, written with `ECO_UNIT_TEST`. Defining one also registers it, during static
// initialization, so a source file's cases are part of the program once the file is linked in. The cases of one file
// are registered in the order they are written. The order between files is not fixed here.
//
// Inside a case, `ECO_CHECK` and `ECO_CHECK_EQ` test a condition. A check that fails prints a message to stderr, adds
// one to a counter, and lets the case go on, so one run can show several failures. Later code in the case must
// therefore be safe to run after a failed check. The harness has no way to mark a case as skipped: one that returns
// early without a failed check looks the same as one that passed.
//
// Running the cases is the job of the program's `main`, which walks `registry` and must set `failures` to 0 before
// each case. The counter has no lock and is not atomic, so two threads must not make checks at the same time.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_TEST_H
#define ECO_TEST_UNIT_TEST_H

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace Elm::EcoTest::Unit {

/// A registered test case. Names are not checked for duplicates.
struct Case {
    std::string name;
    std::function<void()> fn;
};

/// Returns the program's list of registered cases, in registration order.
///
/// The list lasts until static objects are destroyed at exit. Registering another case may invalidate references to
/// its elements.
inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

/// Returns the counter of failed checks, for reading or resetting. The reference is valid for the rest of the program.
///
/// Nothing here resets it between cases, so it counts the current case alone only if the code running the cases sets
/// it to 0 before each one.
inline int& failures() {
    static int count = 0;
    return count;
}

/// An object whose construction registers a case. It holds nothing, and destroying it does not remove the case.
///
/// `ECO_UNIT_TEST` defines one with static storage for each case, which is what registers the case before `main`.
struct Registrar {
    /// Adds a case called `name` with body `fn` to the end of `registry`. `name` must not be null, and is copied.
    Registrar(const char* name, std::function<void()> fn) { registry().push_back(Case{name, std::move(fn)}); }
};

/// Adds one to `failures` and prints `what` to stderr, with `file` and `line` as the place of the failure.
///
/// It returns normally, so the case goes on. `file` must not be null.
inline void reportFailure(const char* file, int line, const std::string& what) {
    ++failures();
    std::cerr << "    FAILED " << file << ":" << line << ": " << what << "\n";
}

} // namespace Elm::EcoTest::Unit

/// Joins two tokens into one, without expanding macros in them first. Use `ECO_UNIT_CONCAT` instead.
#define ECO_UNIT_CONCAT2(a, b) a##b
/// Joins two tokens into one after expanding macros in them, so that `__LINE__` gives the line number.
#define ECO_UNIT_CONCAT(a, b) ECO_UNIT_CONCAT2(a, b)

/// Defines and registers a test case called `name`, a C string. The braces that follow the macro are the case's body.
///
/// Use it at namespace scope. It declares a static function and a static `Registrar` whose names contain the line
/// number, so one line can hold only one case.
#define ECO_UNIT_TEST(name)                                                                                          \
    static void ECO_UNIT_CONCAT(ecoUnit_, __LINE__)();                                                               \
    static ::Elm::EcoTest::Unit::Registrar ECO_UNIT_CONCAT(ecoUnitReg_, __LINE__)(name,                              \
                                                                                  ECO_UNIT_CONCAT(ecoUnit_, __LINE__)); \
    static void ECO_UNIT_CONCAT(ecoUnit_, __LINE__)()

/// Reports a failure, with the source text of `cond` and the place of the check, if `cond` is false.
///
/// `cond` is evaluated once. The case goes on either way.
#define ECO_CHECK(cond)                                                                                              \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            ::Elm::EcoTest::Unit::reportFailure(__FILE__, __LINE__, #cond);                                          \
        }                                                                                                            \
    } while (0)

/// Reports a failure, with the source text and the value of both operands, unless `a == b`.
///
/// Each operand is evaluated once, and the case goes on either way. Both must be printable with `<<` to a
/// `std::ostream`, even if the check never fails. An operand must not be a call that returns a reference into a
/// temporary made in the same expression, because the temporary is gone before the comparison.
#define ECO_CHECK_EQ(a, b)                                                                                           \
    do {                                                                                                             \
        const auto& ecoA_ = (a);                                                                                     \
        const auto& ecoB_ = (b);                                                                                     \
        if (!(ecoA_ == ecoB_)) {                                                                                     \
            std::ostringstream ecoMsg_;                                                                              \
            ecoMsg_ << #a << " == " << #b << "\n      left:  " << ecoA_ << "\n      right: " << ecoB_;              \
            ::Elm::EcoTest::Unit::reportFailure(__FILE__, __LINE__, ecoMsg_.str());                                  \
        }                                                                                                            \
    } while (0)

#endif // ECO_TEST_UNIT_TEST_H
