//===- UnitMain.cpp - Runs the eco-test-unit cases ---------------------------===//

#include "UnitTest.hpp"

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
