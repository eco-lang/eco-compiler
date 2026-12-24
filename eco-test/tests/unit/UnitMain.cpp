//===- UnitMain.cpp - Runs the eco-test-unit cases ---------------------------===//
//
// The unit tests of eco-test's own C++ code are written as cases that register themselves, as `UnitTest.hpp`
// describes. This file is the program that runs them. It holds no cases of its own.
//
// The cases run one after another in this process, with no isolation and no time limit. A case that crashes or hangs
// therefore stops the run, and the cases after it do not run. A case's name is printed only when the case has finished,
// so the output does not name the one that stopped the run.
//
//===----------------------------------------------------------------------===//

#include "UnitTest.hpp"

/// Runs the registered cases, prints PASS or FAIL for each and then the totals, and returns 0 if none failed, else 1.
///
/// The first argument, if it is given and not empty, selects the cases whose name contains it. The match is
/// case-sensitive, and further arguments are ignored. If no case matches, nothing runs and the result is 0.
///
/// A case fails if it reports a failed check or lets a `std::exception` escape. Any other exception is not caught, and
/// ends the program.
int main(int argc, char** argv) {
    using namespace Elm::EcoTest::Unit;
    const std::string filter = argc > 1 ? argv[1] : "";
    int passed = 0;
    int failed = 0;
    for (const Case& c : registry()) {
        if (!filter.empty() && c.name.find(filter) == std::string::npos) {
            continue;
        }
        failures() = 0;
        try {
            c.fn();
        } catch (const std::exception& e) {
            // The place printed is in this handler. Where the exception was thrown is not known here.
            reportFailure(__FILE__, __LINE__, std::string("exception: ") + e.what());
        }
        if (failures() == 0) {
            ++passed;
            std::cout << "PASS " << c.name << "\n";
        } else {
            ++failed;
            std::cout << "FAIL " << c.name << "\n";
        }
    }
    std::cout << "\neco-test-unit: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
