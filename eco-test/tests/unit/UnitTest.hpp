//===- UnitTest.hpp - The eco-test-unit harness -----------------------------===//
//
// A minimal test harness for eco-test's pure C++ (no dependency): `ECO_UNIT_TEST(name)` defines and registers a
// test case, `ECO_CHECK(cond)` and `ECO_CHECK_EQ(a, b)` record a failure and carry on. `eco-test-unit [filter]`
// runs every case whose name contains the filter and exits 1 when any check failed.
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

/**
 * One registered test case.
 */
struct Case {
    std::string name;          // The case's name.
    std::function<void()> fn;  // Its body.
};

// Returns every registered case, in registration order.
inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

// Returns the number of failed checks so far in the current case.
inline int& failures() {
    static int count = 0;
    return count;
}

/**
 * Registers a case at static-initialization time.
 */
struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back(Case{name, std::move(fn)}); }
};

// Records a failed check at `file:line`.
inline void reportFailure(const char* file, int line, const std::string& what) {
    ++failures();
    std::cerr << "    FAILED " << file << ":" << line << ": " << what << "\n";
}

} // namespace Elm::EcoTest::Unit

#define ECO_UNIT_CONCAT2(a, b) a##b
#define ECO_UNIT_CONCAT(a, b) ECO_UNIT_CONCAT2(a, b)
#define ECO_UNIT_TEST(name)                                                                                          \
    static void ECO_UNIT_CONCAT(ecoUnit_, __LINE__)();                                                               \
    static ::Elm::EcoTest::Unit::Registrar ECO_UNIT_CONCAT(ecoUnitReg_, __LINE__)(name,                              \
                                                                                  ECO_UNIT_CONCAT(ecoUnit_, __LINE__)); \
    static void ECO_UNIT_CONCAT(ecoUnit_, __LINE__)()

#define ECO_CHECK(cond)                                                                                              \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            ::Elm::EcoTest::Unit::reportFailure(__FILE__, __LINE__, #cond);                                          \
        }                                                                                                            \
    } while (0)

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
