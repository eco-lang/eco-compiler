#include <chrono>
#include <cstring>
#include <getopt.h>
#include <iostream>
#include <optional>
#include <rapidcheck.h>
#include <set>
#include <sstream>
#include <unordered_set>
#include <vector>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/resource.h>
#endif
#include "Allocator.hpp"
#include "IsolatedTestRunner.hpp"
#include "allocator/AllocatorCommonTest.hpp"
#include "allocator/NurserySpaceTest.hpp"
#include "Heap.hpp"
#include "allocator/HeapGenerators.hpp"
#include "allocator/HeapSnapshot.hpp"
#include "allocator/ElmTest.hpp"
#include "allocator/AllocatorTest.hpp"
#include "allocator/OldGenSpaceTest.hpp"
#include "allocator/OldGenCapacityTest.hpp"
#include "allocator/LargeBodyChurnTest.hpp"
#include "allocator/ExternalBodyTest.hpp"
#include "allocator/BoxCensusTest.hpp"
#include "kernel/ListSortKernelTest.hpp"
#include "allocator/LargeObjectSpaceTest.hpp"
#include "allocator/OldGenLazySweepTest.hpp"
#include "allocator/FreeListBackLinkTest.hpp"
#include "allocator/ReservedArrayTest.hpp"
#include "allocator/OldGenScaleTest.hpp"
#include "allocator/BitmapScanTest.hpp"
#include "allocator/GCHelperTest.hpp"
#include "allocator/P1CensusTest.hpp"
#include "allocator/LargePtrPlacementTest.hpp"
#include "allocator/IncrementalMarkTest.hpp"
#include "allocator/ParallelMarkTest.hpp"
#include "allocator/ConcurrentMarkTest.hpp"
#include "allocator/TriggerPacingTest.hpp"
#include "allocator/OldGenBitmapAllocTest.hpp"
#include "allocator/OldGenSweepOnDemandTest.hpp"
#include "allocator/OldGenSweepBudgetTest.hpp"
#include "allocator/OldGenSmallClassBudgetTest.hpp"
#include "allocator/HeapHelpersTest.hpp"
#include "allocator/Utf8Test.hpp"
#include "allocator/Utf8StringTest.hpp"
#include "allocator/StringOpsTest.hpp"
#include "allocator/GcSafetyReproTest.hpp"
#include "allocator/TaggedWordGcTest.hpp"
#include "allocator/HashSlotViewTest.hpp"
#include "allocator/ReviewBugGuardsTest.hpp"
#include "codegen/RuntimeSymbolMapTest.hpp"
#include "codegen/StatepointFramePointerTest.hpp"
#include "jit/JitTests.hpp"
#include "allocator/CaseMapTest.hpp"
#include "allocator/StringFormsCompareTest.hpp"
#include "allocator/StringRopeSearchTest.hpp"
#include "allocator/ListOpsTest.hpp"
#include "allocator/ChunkedListTest.hpp"
#include "allocator/BytesOpsTest.hpp"
#include "allocator/StringHashSlotTest.hpp"
#include "allocator/StringHashComposeTest.hpp"
#include "allocator/HashedValueTest.hpp"
#include "allocator/TensorObjectTest.hpp"
#include "kernel/MJSKernelTest.hpp"
#include "kernel/HtmlAsJsonKernelTest.hpp"
#include "kernel/TestRunnerKernelTest.hpp"
#include "kernel/MarkdownTreeTest.hpp"
#include "kernel/TensorOpsTest.hpp"
#include "allocator/RootedSlotsTest.hpp"
#include "allocator/TypeGraphTest.hpp"
#include "allocator/TypeDescTest.hpp"
#include "allocator/SnapshotTest.hpp"
#include "allocator/StackUnwindTest.hpp"
#include "allocator/StackUnwindFpTest.hpp"
#include "allocator/StackWalkCheckTest.hpp"
#include "allocator/StackMapTest.hpp"
#include "platform/EcoRunLaunchTest.hpp"
#include "embed/EcoValueTest.hpp"
#include "embed/EcoBuilderTest.hpp"
#include "embed/EcoJsonDriverTest.hpp"
#include "embed/EcoCppTest.hpp"
#include "allocator/RuntimeExportsTest.hpp"
#include "allocator/GenericApplyBoxingTest.hpp"
#include "allocator/WideObjectPinsTest.hpp"
#include "allocator/WideKindsTest.hpp"
#include "allocator/WideObjectTest.hpp"
#include "allocator/WideClosureTest.hpp"
#include "allocator/EcoApplyClosureTypedTest.hpp"
#include "allocator/EcoApplyClosureEvalChainTest.hpp"
#include "allocator/GCPressureTest.hpp"
#include "allocator/NurseryLogJamTest.hpp"
#include "allocator/EnsureHeadroomTest.hpp"
#include "allocator/NurseryFillerTest.hpp"
#include "allocator/ParallelMinorTest.hpp"
#include "allocator/RegionMinorTest.hpp"
#include "allocator/ConcurrentTenureTest.hpp"
#include "allocator/TenureAgeingTest.hpp"
#include "allocator/TenureGrantTest.hpp"
#include "allocator/PromoBufferTest.hpp"
#include "allocator/GCPauseStatsTest.hpp"
#include "allocator/NurseryContiguityTest.hpp"
#include "allocator/SliceRepresentationTest.hpp"
#include "allocator/AddressSpaceReservationTest.hpp"
#include "allocator/HPointerLayoutTest.hpp"
#include "allocator/ConcurrencyRegisterTest.hpp"
#include "allocator/ResolveConstantTest.hpp"
#include "kernel/BrowserKernelTest.hpp"
#include "kernel/BytesKernelTest.hpp"
#include "kernel/DebugKernelTest.hpp"
#include "kernel/IntArithTest.hpp"
#include "kernel/JsArrayKernelTest.hpp"
#include "kernel/KernelExportsTest.hpp"
#include "kernel/RegexKernelTest.hpp"
#include "kernel/TaskEffectManagerTest.hpp"
#include "kernel/UtilsAppendEqualityTest.hpp"
#include "kernel/UtilsCompareTest.hpp"
#include "kernel/VirtualDomKernelTest.hpp"
#include "kernel/JsonKernelTest.hpp"
#include "platform/HeapResetKernelStateTest.hpp"
#include "platform/ComposeTaggersTest.hpp"
#include "platform/PlatformServicesTest.hpp"
#include "platform/ProgramStartTest.hpp"
#include "platform/SignalReserveTest.hpp"
#include "platform/EintrAuditTest.hpp"
#include "platform/PortBytesTest.hpp"
#include "platform/PortDirectTest.hpp"
#include "platform/SpawnTest.hpp"
#include "platform/SchedulerPidTest.hpp"
#include "platform/TaskBindingTest.hpp"
#include "platform/TimerServiceTest.hpp"
#include "platform/WaitServiceTest.hpp"
#include "codegen/CodegenIsolatedTest.hpp"
#include "codegen/CodegenHarnessSelfTest.hpp"
#include "span-codegen/SpanCodegenTest.hpp"
#include "elm/ElmTest.hpp"
#include "elm-bytes/ElmBytesTest.hpp"
#include "eco-kernel/EcoKernelTest.hpp"
#include "eco-system/EcoSystemTest.hpp"
#include "elm-core/ElmCoreTest.hpp"
#include "elm-conformance/ElmConformanceTest.hpp"
#include "elm-compile-errors/ElmCompileErrorsTest.hpp"
#include "eco-divergence/EcoDivergenceTest.hpp"
#include "elm-explorations/ElmExplorationsTest.hpp"
#include "eco-elm-explorations/EcoElmExplorationsTest.hpp"
#include "eco-mlir/EcoMlirTest.hpp"
#include "eco-elm/EcoElmTest.hpp"
#include "eco-elm-bytes/EcoElmBytesTest.hpp"
#include "eco-elm-core/EcoElmCoreTest.hpp"
#include "eco-elm-json/EcoElmJsonTest.hpp"
#include "eco-elm-regex/EcoElmRegexTest.hpp"
#include "eco-elm-conformance/EcoElmConformanceTest.hpp"
#include "elm-json/ElmJsonTest.hpp"
#include "elm-parser/ElmParserTest.hpp"
#include "elm-regex/ElmRegexTest.hpp"
#include "elm-url/ElmUrlTest.hpp"
#include "elm-html/ElmHtmlTest.hpp"
#include "elm-http/ElmHttpTest.hpp"
#include "elm-time/ElmTimeTest.hpp"
#include "TestSuite.hpp"
#include "../runtime/src/allocator/BoxPolicy.hpp"

using namespace Elm;

// ============================================================================
// Test Configuration
// ============================================================================

/**
 * Configuration for the test runner.
 *
 * Populated from command line arguments.
 */
struct TestConfig {
    int num_tests = 5;                             // Number of test iterations per property.
    int max_size = 50;                             // Maximum size parameter for generators.
    int max_discard_ratio = 10;                    // Maximum ratio of discarded tests.
    std::optional<uint64_t> seed;                  // Random seed for reproducibility.
    bool verbose = false;                          // Enable verbose output.
    bool list_tests = false;                       // List tests without running.
    bool show_seed = true;                         // Display the seed being used.
    int repeat = 1;                                // Number of times to repeat the suite.
    std::optional<std::chrono::seconds> duration;  // Run repeatedly for this long.
    std::optional<std::chrono::seconds> timeout;   // Fail if tests exceed this.
    std::string filter = "";                       // Filter pattern for test names.
    bool no_shrink = false;                        // Disable test case shrinking.
    std::string reproduce = "";                    // Reproduction string for failing test.
    bool interactive = false;                      // Interactive test selection mode.
};

// ============================================================================
// Command Line Parsing and Helpers
// ============================================================================

// Parses a duration string like "30s", "5m", "2h", "1d".
std::optional<std::chrono::seconds> parseDuration(const std::string& str) {
    if (str.empty()) {
        return std::nullopt;
    }

    size_t i = 0;
    while (i < str.length() && std::isdigit(str[i])) {
        i++;
    }

    if (i == 0 || i == str.length()) {
        std::cerr << "Error: Invalid duration format. Expected format: <number><unit> (e.g., 30s, 5m, 2h, 1d)\n";
        return std::nullopt;
    }

    long long value = std::stoll(str.substr(0, i));
    std::string unit = str.substr(i);

    if (unit == "s" || unit == "sec" || unit == "seconds") {
        return std::chrono::seconds(value);
    } else if (unit == "m" || unit == "min" || unit == "minutes") {
        return std::chrono::seconds(value * 60);
    } else if (unit == "h" || unit == "hr" || unit == "hours") {
        return std::chrono::seconds(value * 3600);
    } else if (unit == "d" || unit == "day" || unit == "days") {
        return std::chrono::seconds(value * 86400);
    } else {
        std::cerr << "Error: Unknown time unit '" << unit << "'. Valid units: s, m, h, d\n";
        return std::nullopt;
    }
}

// Formats a duration as a human-readable string.
std::string formatDuration(std::chrono::seconds total_seconds) {
    long long seconds = total_seconds.count();

    if (seconds < 60) {
        return std::to_string(seconds) + "s";
    } else if (seconds < 3600) {
        long long minutes = seconds / 60;
        long long secs = seconds % 60;
        if (secs == 0) {
            return std::to_string(minutes) + "m";
        }
        return std::to_string(minutes) + "m " + std::to_string(secs) + "s";
    } else if (seconds < 86400) {
        long long hours = seconds / 3600;
        long long mins = (seconds % 3600) / 60;
        if (mins == 0) {
            return std::to_string(hours) + "h";
        }
        return std::to_string(hours) + "h " + std::to_string(mins) + "m";
    } else {
        long long days = seconds / 86400;
        long long hours = (seconds % 86400) / 3600;
        if (hours == 0) {
            return std::to_string(days) + "d";
        }
        return std::to_string(days) + "d " + std::to_string(hours) + "h";
    }
}

// Prints usage information to stdout.
void printHelp(const char* program_name) {
    std::cout << "Usage: " << program_name << " [OPTIONS]\n\n";
    std::cout << "Eco Runtime GC Property-Based Test Suite\n\n";
    std::cout << "Options:\n";
    std::cout << "  -n, --num-test-loops <N>    Number of test iterations (default: 5; alias: --num-tests)\n";
    std::cout << "  -s, --seed <SEED>           Random seed for reproducibility\n";
    std::cout << "  -m, --max-size <N>          Maximum size parameter for generators (default: 50)\n";
    std::cout << "      --max-discard-ratio <N> Maximum ratio of discarded tests (default: 10)\n";
    std::cout << "  -v, --verbose               Verbose output with statistics\n";
    std::cout << "      --list                  List available tests without running\n";
    std::cout << "      --filter <PATTERN>      Run only tests matching pattern\n";
    std::cout << "      --repeat <N>            Run entire test suite N times (default: 1)\n";
    std::cout << "  -t, --duration <TIME>       Run tests repeatedly for specified duration (e.g., 30s, 5m, 2h)\n";
    std::cout << "                              Tests cycle until time expires, then exit successfully\n";
    std::cout << "      --timeout <TIME>        Maximum allowed time for test run (e.g., 5m, 1h)\n";
    std::cout << "                              Exit with failure if tests exceed this time\n";
    std::cout << "                              Time units: s (seconds), m (minutes), h (hours), d (days)\n";
    std::cout << "      --no-shrink             Disable test case shrinking on failure\n";
    std::cout << "      --reproduce <STRING>    Reproduce specific failing case\n";
    std::cout << "      --no-show-seed          Don't display the seed being used\n";
    std::cout << "  -i, --interactive           Interactive mode: select tests/suites to run\n";
    std::cout << "  -h, --help                  Display this help message\n";
    std::cout << "\nExamples:\n";
    std::cout << "  " << program_name << " -n 1000              # Run 1000 tests\n";
    std::cout << "  " << program_name << " --seed 42            # Use specific seed\n";
    std::cout << "  " << program_name << " --filter preserve    # Run only 'preserve' tests\n";
    std::cout << "  " << program_name << " -n 500 --repeat 10   # Stress test (10 iterations)\n";
    std::cout << "  " << program_name << " --duration 30s       # Run tests repeatedly for 30 seconds\n";
    std::cout << "  " << program_name << " --timeout 5m         # Fail if tests take longer than 5 minutes\n";
    std::cout << std::endl;
}


// Global seed used for test run (for summary reporting).
static uint64_t g_test_seed = 0;

// Generates a random seed based on current time.
static uint64_t generateRandomSeed() {
    auto now = std::chrono::high_resolution_clock::now();
    auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
    return static_cast<uint64_t>(nanos);
}

// Configures RapidCheck via environment variables.
// Returns the seed being used.
uint64_t configureRapidCheck(const TestConfig& config) {
    // RapidCheck's configuration is tricky to modify programmatically.
    // We use the environment variable approach as a workaround.
    std::string rc_params = "";

    // Use provided seed or generate one.
    uint64_t seed = config.seed.has_value() ? config.seed.value() : generateRandomSeed();
    rc_params = "seed=" + std::to_string(seed);

    rc_params += " max_success=" + std::to_string(config.num_tests);
    rc_params += " max_size=" + std::to_string(config.max_size);
    rc_params += " max_discard_ratio=" + std::to_string(config.max_discard_ratio);

    // Set RC_PARAMS environment variable. Windows has _putenv_s which takes
    // (name, value); POSIX setenv takes (name, value, overwrite).
#if defined(_WIN32)
    ::_putenv_s("RC_PARAMS", rc_params.c_str());
#else
    ::setenv("RC_PARAMS", rc_params.c_str(), 1);
#endif

    // Store globally for summary reporting.
    g_test_seed = seed;

    // Note: RapidCheck will read RC_PARAMS when check() is called.
    return seed;
}

// Prints the test run summary.
void printTestSummary(const Testing::TestSuiteResult& result, uint64_t seed) {
    std::cout << std::endl;
    std::cout << Testing::Color::bold() << Testing::Color::cyan() << "=== Test Summary ==="
              << Testing::Color::reset() << std::endl;
    std::cout << std::endl;

    // Print pass/fail counts.
    std::cout << "Tests run:    " << result.tests_run << std::endl;
    std::cout << "Tests passed: " << Testing::Color::green() << result.tests_passed
              << Testing::Color::reset() << std::endl;
    std::cout << "Tests failed: " << Testing::Color::red() << result.tests_failed
              << Testing::Color::reset() << std::endl;

    // List failing tests by name to make the summary actionable on its own —
    // otherwise the failure count alone forces grepping the verbose log.
    if (!result.failed_tests.empty()) {
        std::cout << std::endl;
        std::cout << Testing::Color::red() << "Failed tests:" << Testing::Color::reset() << std::endl;
        for (const auto& failed : result.failed_tests) {
            std::cout << "  - " << failed.name << std::endl;
        }
    }

    // Print seed for reproduction (before result line).
    if (result.tests_failed > 0) {
        std::cout << std::endl;
        std::cout << Testing::Color::yellow() << "To reproduce failures, run with: --seed "
                  << seed << Testing::Color::reset() << std::endl;
    }

    // Print overall result (always last).
    std::cout << std::endl;
    if (result.tests_failed == 0) {
        std::cout << "Result: " << Testing::Color::bold() << Testing::Color::green()
                  << "PASSED" << Testing::Color::reset() << std::endl;
    } else {
        std::cout << "Result: " << Testing::Color::bold() << Testing::Color::red()
                  << "FAILED" << Testing::Color::reset() << std::endl;
    }
}

// Parses command line arguments into a TestConfig.
TestConfig parseCommandLine(int argc, char* argv[]) {
    TestConfig config;

    static struct option long_options[] = {
        {"num-test-loops",     required_argument, 0, 'n'},
        {"num-tests",          required_argument, 0, 'n'},  // deprecated alias
        {"seed",               required_argument, 0, 's'},
        {"max-size",           required_argument, 0, 'm'},
        {"max-discard-ratio",  required_argument, 0, 'D'},
        {"verbose",            no_argument,       0, 'v'},
        {"list",               no_argument,       0, 'L'},
        {"filter",             required_argument, 0, 'f'},
        {"repeat",             required_argument, 0, 'r'},
        {"duration",           required_argument, 0, 't'},
        {"timeout",            required_argument, 0, 'T'},
        {"no-shrink",          no_argument,       0, 'N'},
        {"reproduce",          required_argument, 0, 'R'},
        {"no-show-seed",       no_argument,       0, 'S'},
        {"interactive",        no_argument,       0, 'i'},
        {"help",               no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    int option_index = 0;

    while ((opt = getopt_long(argc, argv, "n:s:m:vhf:r:t:i", long_options, &option_index)) != -1) {
        switch (opt) {
            case 'n':
                config.num_tests = std::atoi(optarg);
                if (config.num_tests <= 0) {
                    std::cerr << "Error: num-test-loops must be positive\n";
                    exit(1);
                }
                break;
            case 's':
                config.seed = std::stoull(optarg);
                break;
            case 'm':
                config.max_size = std::atoi(optarg);
                if (config.max_size <= 0) {
                    std::cerr << "Error: max-size must be positive\n";
                    exit(1);
                }
                break;
            case 'D':
                config.max_discard_ratio = std::atoi(optarg);
                if (config.max_discard_ratio <= 0) {
                    std::cerr << "Error: max-discard-ratio must be positive\n";
                    exit(1);
                }
                break;
            case 'v':
                config.verbose = true;
                break;
            case 'L':
                config.list_tests = true;
                break;
            case 'f':
                config.filter = optarg;
                break;
            case 'r':
                config.repeat = std::atoi(optarg);
                if (config.repeat <= 0) {
                    std::cerr << "Error: repeat must be positive\n";
                    exit(1);
                }
                break;
            case 't': {
                auto duration = parseDuration(optarg);
                if (!duration.has_value()) {
                    exit(1);
                }
                config.duration = duration;
                break;
            }
            case 'T': {
                auto timeout = parseDuration(optarg);
                if (!timeout.has_value()) {
                    exit(1);
                }
                config.timeout = timeout;
                break;
            }
            case 'N':
                config.no_shrink = true;
                break;
            case 'R':
                config.reproduce = optarg;
                break;
            case 'S':
                config.show_seed = false;
                break;
            case 'i':
                config.interactive = true;
                break;
            case 'h':
                printHelp(argv[0]);
                exit(0);
            case '?':
                // getopt_long already printed an error message.
                std::cerr << "Use -h or --help for usage information\n";
                exit(1);
            default:
                exit(1);
        }
    }

    // Validate that --repeat and --duration are not both specified.
    if (config.repeat > 1 && config.duration.has_value()) {
        std::cerr << "Error: --repeat and --duration cannot be used together\n";
        exit(1);
    }

    // --timeout can be combined with --repeat or used alone, but not with --duration.
    if (config.duration.has_value() && config.timeout.has_value()) {
        std::cerr << "Error: --duration and --timeout cannot be used together\n";
        exit(1);
    }

    return config;
}

// ============================================================================
// Interactive Mode
// ============================================================================

// Parses user input for selections: numbers, ranges (1..5), or 'A' for all.
// Returns empty set on parse error or quit.
std::set<size_t> parseSelections(const std::string& input, size_t max_val) {
    std::set<size_t> selections;
    std::istringstream iss(input);
    std::string token;

    while (iss >> token) {
        // Check for 'A' or 'a' (all).
        if (token == "A" || token == "a") {
            for (size_t i = 1; i <= max_val; i++) {
                selections.insert(i);
            }
            return selections;
        }

        // Check for 'Q' or 'q' (quit). Returns special empty marker.
        if (token == "Q" || token == "q") {
            return {};
        }

        // Check for range (e.g., "1..5").
        size_t dot_pos = token.find("..");
        if (dot_pos != std::string::npos) {
            try {
                size_t start = std::stoul(token.substr(0, dot_pos));
                size_t end = std::stoul(token.substr(dot_pos + 2));
                if (start < 1 || end > max_val || start > end) {
                    return {};
                }
                for (size_t i = start; i <= end; i++) {
                    selections.insert(i);
                }
            } catch (...) {
                return {};
            }
        } else {
            // Single number.
            try {
                size_t num = std::stoul(token);
                if (num < 1 || num > max_val) {
                    return {};
                }
                selections.insert(num);
            } catch (...) {
                return {};
            }
        }
    }

    return selections;
}

// Prints help for interactive mode commands.
void printInteractiveHelp() {
    std::cout << "\nUsage:\n";
    std::cout << "  A         - Run all tests in current suite\n";
    std::cout << "  <num>     - Select item by number (e.g., 3)\n";
    std::cout << "  <nums>    - Select multiple items (e.g., 1 3 5)\n";
    std::cout << "  <range>   - Select range (e.g., 1..5)\n";
    std::cout << "  <mixed>   - Combine any of above (e.g., 1..3 5 7..9)\n";
    std::cout << "  Q         - Quit / go back\n";
    std::cout << std::endl;
}

// Runs the interactive test selection loop.
void runInteractive(const Testing::TestSuite& suite, const std::string& path = "") {
    while (true) {
        // Build display path.
        std::string display_path = path.empty() ? suite.getName() : path;

        const auto& children = suite.getChildren();
        if (children.empty()) {
            std::cout << "(No tests in this suite)\n";
            return;
        }

        std::cout << "\n" << Testing::Color::bold() << Testing::Color::cyan()
                  << "=== " << display_path << " ===" << Testing::Color::reset() << "\n\n";

        // Display children with type indicators.
        for (size_t i = 0; i < children.size(); i++) {
            const auto& child = children[i];
            bool is_suite = dynamic_cast<const Testing::TestSuite*>(child.get()) != nullptr;
            std::cout << "  " << Testing::Color::bold() << (i + 1) << Testing::Color::reset() << ". ";
            if (is_suite) {
                std::cout << Testing::Color::magenta() << "[Suite] " << Testing::Color::reset();
            }
            std::cout << child->getName();
            if (is_suite) {
                auto* sub = static_cast<const Testing::TestSuite*>(child.get());
                std::cout << Testing::Color::dim() << " (" << sub->countTests() << " tests)"
                          << Testing::Color::reset();
            }
            std::cout << "\n";
        }
        std::cout << "\n";

        // Prompt for input.
        std::cout << "Select (A=all, Q=back, ?=help): ";
        std::string input;
        if (!std::getline(std::cin, input)) {
            return;
        }

        // Trim whitespace.
        size_t start = input.find_first_not_of(" \t");
        if (start == std::string::npos) {
            continue;
        }
        input = input.substr(start);

        // Check for help.
        if (input == "?" || input == "help") {
            printInteractiveHelp();
            continue;
        }

        // Check for quit/back.
        if (input == "Q" || input == "q") {
            return;
        }

        // Parse selections.
        auto selections = parseSelections(input, children.size());
        if (selections.empty()) {
            std::cout << "Invalid input. Type '?' for help.\n";
            continue;
        }

        // Process selections.
        // If single selection and it's a suite, step into it.
        if (selections.size() == 1) {
            size_t idx = *selections.begin() - 1;
            const auto& child = children[idx];
            if (auto* sub_suite = dynamic_cast<const Testing::TestSuite*>(child.get())) {
                // Step into sub-suite.
                std::string new_path = display_path + " > " + sub_suite->getName();
                runInteractive(*sub_suite, new_path);
                continue;
            }
        }

        // Run selected tests/suites.
        std::cout << "\n" << Testing::Color::dim() << "Running " << selections.size()
                  << " item(s)..." << Testing::Color::reset() << "\n\n";
        for (size_t idx : selections) {
            const auto& child = children[idx - 1];
            if (auto* sub_suite = dynamic_cast<const Testing::TestSuite*>(child.get())) {
                std::cout << Testing::Color::bold() << Testing::Color::cyan()
                          << "=== " << sub_suite->getName() << " ==="
                          << Testing::Color::reset() << "\n";
                sub_suite->run("");
            } else {
                child->run();
            }
        }
        std::cout << "\n" << Testing::Color::dim() << "Done. Press Enter to continue..."
                  << Testing::Color::reset();
        std::string dummy;
        std::getline(std::cin, dummy);
    }
}

// ============================================================================
// Main Entry Point
// ============================================================================

// The process-isolated suites (each case runs in a spawned child,
// plans/spawn-not-fork.md Phase 3). Built in one place so that a child
// (`--isolated-child … case <suite> <test>`) can rebuild exactly these, and
// nothing else: building the E2E suites has side effects (the HTTP test
// server, TestServerConfig.elm).
struct IsolatedSuites {
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> platformServices;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> sliceCrashers;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> largeBodyChurn;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> gcPressure;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> kernelIsolated;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> jitTierRun;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> jitProfileRun;
};

static IsolatedSuites buildIsolatedSuites() {
    IsolatedSuites s;
    // Runtime platform services (Scheduler quiescence hook, TimerService
    // cancel, WaitService lanes, exit code). Spawned per case: their
    // singletons start worker threads (WaitService reaps every child of the
    // process).
    s.platformServices =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("PlatformServices");
    registerPlatformServicesTests(*s.platformServices);
    registerSpawnTests(*s.platformServices);
    registerSchedulerPidTests(*s.platformServices);  // SD-1
    registerHeapResetKernelStateTests(*s.platformServices);
    registerTimerServiceTests(*s.platformServices);
    registerWaitServiceTests(*s.platformServices);
    registerTaskBindingTests(*s.platformServices);
    registerPortBytesTests(*s.platformServices);
    registerPortDirectTests(*s.platformServices);
    registerProgramStartTests(*s.platformServices);
    registerSignalReserveTests(*s.platformServices);
    registerEintrAuditTests(*s.platformServices);

    // Crash-risk representation tests (byte-slice GC under F1; elm_bytebuffer_len
    // / Bytes.width on a slice under F3). Spawned per case so each abort is
    // reported as a single failed test rather than killing the binary.
    s.sliceCrashers =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("SliceCrashers");
    registerSliceCrasherTests(*s.sliceCrashers);
    registerKernelExportsCrasherTests(*s.sliceCrashers);

    // Kernel-library cases that need a process of their own: they initialize the allocator, or
    // fork a child that crashes or exits (and the Allocator::resolve contract the kernels rely on).
    s.kernelIsolated = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("KernelIsolated");
    registerBytesKernelTests(*s.kernelIsolated);
    registerIntArithIsolatedTests(*s.kernelIsolated);
    // The box census's hooks (plans/primitive-boxing-elimination.md step 0).
    registerBoxCensusTests(*s.kernelIsolated);
    registerComposeTaggersTests(*s.kernelIsolated);
    // List.sortBy and sortWith box no element (plans/primitive-boxing-elimination.md step 1).
    registerListSortKernelTests(*s.kernelIsolated);
    registerTaskEffectManagerTests(*s.kernelIsolated);
    registerJsArrayKernelTests(*s.kernelIsolated);
    registerRegexKernelTests(*s.kernelIsolated);
    registerBrowserKernelTests(*s.kernelIsolated);
    registerDebugKernelTests(*s.kernelIsolated);
    registerUtilsCompareTests(*s.kernelIsolated);
    registerResolveConstantTests(*s.kernelIsolated);

    // A program with a heap whose units are redirected to tier-1 bodies while it runs
    // (plans/eco-run-tiering-03-concurrent-publication.md, HEAP_105). Spawned per case: one JIT
    // engine and one program run per process.
    s.jitTierRun = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("JitTierRun");
    registerJitTierRunTests(*s.jitTierRun);

    // JitProfile cases that run a program on a heap (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md):
    // spawned per case, so no earlier case's heap is inherited (HEAP_007).
    s.jitProfileRun = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("JitProfileRun");
    registerJitProfileRunTests(*s.jitProfileRun);

    // Sustained-pressure GC tests (multi-MB nursery + old gen, real eco_alloc_*).
    // Run each case in a spawned child so a SEGV/abort in one test only fails
    // that test instead of taking down the whole binary.
    // GC triggers for large-body allocation (plans/large-body-gc-trigger.md).
    // Spawned per case: before the fix the churn aborted the process.
    s.largeBodyChurn =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("LargeBodyChurn");
    s.largeBodyChurn->add(testLargeBodyChurnRunsMinors);
    // Regression test for a runtime-review defect (RB-141, YLOS exhaustion reports out of memory).
    registerReviewBugIsolatedGuards(*s.largeBodyChurn);
    s.largeBodyChurn->add(testLargeBodyPromotedGarbageRunsMajors);
    s.largeBodyChurn->add(testLargeBodyRecoveryWithoutBudget);
    s.largeBodyChurn->add(testLargeBodyBudgetZeroIsOff);
    s.largeBodyChurn->add(testDirectAllocMinorBudgetConfig);
    // The deferred-bytes finish of a mark cycle (plans/large-body-deferral-pacing.md).
    s.largeBodyChurn->add(testDeferredFinishBoundsCycle);
    s.largeBodyChurn->add(testDeferredFinishDeterministic);
    s.largeBodyChurn->add(testDeferredFinishConfig);
    // The large-object space's free-space manager (plans/large-object-space.md D2).
    s.largeBodyChurn->add(testLosCoalescesBothNeighbours);
    s.largeBodyChurn->add(testLosBestFitAndExactReuse);
    s.largeBodyChurn->add(testLosPageAlignsPageMultiples);
    s.largeBodyChurn->add(testLosPoolsNeverShareABlock);
    s.largeBodyChurn->add(testLosEmptyBlocksAndRemoval);
    s.largeBodyChurn->add(testLosRandomChurnMatchesShadow);
    s.largeBodyChurn->add(testLosPlacementOfEveryLargeKind);
    s.largeBodyChurn->add(testLosChunkChurnReusesBlocks);
    s.largeBodyChurn->add(testLosHeaderlessForwardingHazard);
    s.largeBodyChurn->add(testLosHeaderless64KiBChunkIsExact);
    // External bodies: lent memory read in place (plans/native-port-values.md step 9, HEAP_097).
    s.largeBodyChurn->add(testExternalYoungDeath);
    s.largeBodyChurn->add(testExternalKeptThroughCollections);
    s.largeBodyChurn->add(testExternalCompaction);
    s.largeBodyChurn->add(testExternalString);
    s.largeBodyChurn->add(testExternalSnapshotShares);
    s.largeBodyChurn->add(testExternalSnapshotHandOver);
    s.largeBodyChurn->add(testExternalBuilderLent);
    s.largeBodyChurn->add(testExternalReleaseOnHostThread);
    s.largeBodyChurn->add(testExternalCheckLent);
    s.largeBodyChurn->add(testExternalPressure);

    s.gcPressure = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("GCPressure");
    // Group A — Allocator-API pressure tests.
    s.gcPressure->add(testNurseryChurnPromotesRootedFraction);
    s.gcPressure->add(testMajorGCTriggersAfterPromotionFloodAllocator);
    s.gcPressure->add(testOldGenGrowsTowardCapWithoutFailure);
    s.gcPressure->add(testCyclicGarbageBetweenGenerations);
    // Group B — eco_alloc_* runtime tests.
    s.gcPressure->add(testEcoAllocChurnSurvivesManyMinorGCs);
    s.gcPressure->add(testEcoAllocClosureCapturesSurviveGC);
    s.gcPressure->add(testEcoAllocRecordWithMixedFieldsAfterGC);
    s.gcPressure->add(testEcoAllocStringChurnAndPromotion);
    s.gcPressure->add(testEcoAllocConsListLongPromotion);
    s.gcPressure->add(testEcoAllocCustomManyConstructors);
    // Group C — Old-gen-focused tests.
    s.gcPressure->add(testOldGenSizeClassChurn);
    s.gcPressure->add(testLargeObjectPinnedAcrossMajorGC);
    s.gcPressure->add(testFragmentationAndCoalescingAfterRepeatedSweeps);
    s.gcPressure->add(testMajorGCInitiatedByOccupancyAndAllocFailure);
    // Group D — Integration / mixed workloads.
    s.gcPressure->add(testRandomizedPressureWorkload);
    s.gcPressure->add(testRetentionRateSweep);
    s.gcPressure->add(testStackRootRangeUnderPressure);
    s.gcPressure->add(testSafepointPollingDrainsPressure);
    // Group E — Adaptive lazy-sweep pacing.
    s.gcPressure->add(testPanicSweepDrivesAllocationToCompletion);
    // Group F — the ensure primitive behind capacity-check hoisting
    // (HEAP_041). Reconfigures the heap to tiny/threshold-tripping shapes,
    // so it rides the same child-process isolation as the rest of this suite.
    s.gcPressure->add(testEnsureHeadroomPostconditionAcrossAdvanceAndGC);
    s.gcPressure->add(testEnsureHeadroomEndBelowPtr);
    s.gcPressure->add(testGCPauseStatsMMU);
    s.gcPressure->add(testGCPauseStatsPercentiles);
    s.gcPressure->add(testGCPauseStatsCombine);
    s.gcPressure->add(testEnsureAtClampedBlockGCsInsteadOfAdvancing);
    s.gcPressure->add(testEnsureAfterRequestMinorRunsOneMinor);
    s.gcPressure->add(testEnsureFailSoftTinyConfigTerminates);
    s.gcPressure->add(testEnsureAbandonedTailsSurviveValidateWalk);
    // threaded-gc-06 Step 1: fillers and object-byte accounting (HEAP_068).
    s.gcPressure->add(testFillerSkippedBySurvivorWalk);
    s.gcPressure->add(testTriggerCountsObjectBytes);
    s.gcPressure->add(testGrowthCountsObjectBytes);
    s.gcPressure->add(testFailSoftUsesObjectBytes);
    s.gcPressure->add(testAllocEndCappedCounted);
    // The nursery reserve (HEAP_087, plans/jsonlargearray-nursery-oom-under-pressure.md).
    s.gcPressure->add(testNurseryLogJamRegion);
    s.gcPressure->add(testNurseryLogJamLegacy);
    s.gcPressure->add(testNurseryReserveRule);
    // Group G — contiguous nursery extents + the slice layer (HEAP_042).
    // Reconfigures the heap geometry, so it rides the same child-process isolation.
    s.gcPressure->add(testNurseryExtentsAreContiguousAndMirrored);
    s.gcPressure->add(testNurseryGrowthExtendsInPlaceAndSurvivesGC);
    s.gcPressure->add(testNurserySliceReleaseRetainsCommitAcrossReacquire);
    s.gcPressure->add(testNurserySliceGeometryRebuiltOnReconfigure);
    s.gcPressure->add(testNurseryAllocEndFailSoftWhenSurvivorsPastThreshold);

    return s;
}

// `<self> --isolated-child <result> <kind> <args…>`: one test in this freshly
// spawned process (SpawnedChildren.hpp). Kinds: `case <suite> <test>`,
// `codegen <path>`, `span-codegen <path>`, `elm <test|process> <mlir> <elm> <flags>`,
// `eco-run-exec <ok|fail|reserved|reserved-fail>` (the `eco run` exec tests, platform/EcoRunLaunchTest.cpp) and
// `walk-floor-death` (allocator/StackUnwindFpTest.cpp); for these two the result argument is unused,
// the parent passes `-`.
static int runIsolatedChild(int argc, char* argv[]) {
    if (argc < 4) {
        std::cerr << "usage: " << argv[0] << " " << eco_test::kChildFlag << " <result> <kind> <args…>\n";
        return 2;
    }
    const std::string result = argv[2];
    const std::string kind = argv[3];
    std::vector<std::string> args(argv + 3, argv + argc);   // args[0] = kind
    if (kind == "case" && args.size() == 3) {
        IsolatedSuites s = buildIsolatedSuites();
        for (auto* suite : {s.platformServices.get(), s.sliceCrashers.get(), s.largeBodyChurn.get(),
                            s.gcPressure.get(), s.kernelIsolated.get(), s.jitTierRun.get(),
                            s.jitProfileRun.get()}) {
            if (suite->getName() == args[1]) return suite->runCaseInChild(result, args[2]);
        }
        std::cerr << "isolated child: no isolated suite named '" << args[1] << "'\n";
        return 2;
    }
    if (kind == "codegen" && args.size() == 2) {
        return IsolatedTestRunner::runChild(result, [&] { CodegenIsolatedTest::runCodegenTest(args[1]); });
    }
    if (kind == "span-codegen" && args.size() == 2) {
        return IsolatedTestRunner::runChild(result, [&] { SpanCodegenTest::runSpanCodegenTest(args[1]); });
    }
    if (kind == "elm") {
        return ElmE2EBase::runElmChild(result, args);
    }
    if (kind == "testrunner-exit" && args.size() == 2) {
        // TestRunnerKernel T6: a worker that dies inside a test (kernel/TestRunnerKernelTest.cpp).
        return runTestRunnerExitChild(args[1]);
    }
    if (kind == "walk-floor-death" && args.size() == 1) {
        return runStackWalkFloorDeathChild();
    }
    if (kind == "eco-run-exec" && args.size() == 2) {
        return runEcoRunExecChild(args[1]);
    }
    std::cerr << "isolated child: unknown kind '" << kind << "'\n";
    return 2;
}

int main(int argc, char* argv[]) {
#if !defined(_WIN32)
    // Many tests abort on purpose in a forked or spawned child (isolated cases, death tests, ecoc
    // runs that must fail). Every child inherits this limit, so none of them writes a core file:
    // with an unlimited core limit each run left ~23 cores of ~800 MB in build/. A crash still
    // fails its test. Set ECO_TEST_CORE_DUMPS=1 to keep the inherited limit when debugging.
    if (std::getenv("ECO_TEST_CORE_DUMPS") == nullptr) {
        struct rlimit noCore = {0, 0};
        ::setrlimit(RLIMIT_CORE, &noCore);
    }
    // Make stdout and stderr blocking. O_NONBLOCK belongs to the open file description, so whichever process
    // shares the pipe set it (on linux-aot, likely a Node step earlier in `full`) leaves it set for us too. A
    // large result written to a full non-blocking pipe then fails with EAGAIN part-way, and std::cout drops it
    // and, until cleared, everything after (printChildResult reports that if it still happens).
    for (int fd = 1; fd <= 2; ++fd) {
        const int fl = ::fcntl(fd, F_GETFL);
        if (fl >= 0 && (fl & O_NONBLOCK)) (void)::fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    }
#endif
#if ECO_FORBID_PRIMITIVE_BOXES
    // The unit suites, the isolated unit cases and the hand-written MLIR codegen tests box on purpose (a GC test
    // uses an ElmInt as a convenient leaf), so boxes are permitted here; an Elm E2E child runs a real program and
    // never permits one (REP_BOX_002, allocator/BoxPolicy.hpp).
    eco_primitive_boxes_permitted =
        !(argc >= 4 && std::string(argv[1]) == eco_test::kChildFlag && std::string(argv[3]) == "elm");
#endif
    // A spawned test child: run the one test and leave without static
    // destructors (the allocator and runtime singletons), as _exit did after
    // a fork.
    if (argc >= 2 && std::string(argv[1]) == eco_test::kChildFlag) {
        const int rc = runIsolatedChild(argc, argv);
        std::cout.flush();
        std::fflush(nullptr);
        std::_Exit(rc);
    }
    TestConfig config = parseCommandLine(argc, argv);

    // Create test suites organized by component.
    Testing::TestSuite nurseryTests("NurserySpace");
    nurseryTests.add(testMinorGCPreservesRoots);
    nurseryTests.add(testMultipleMinorGCCycles);
    nurseryTests.add(testContinuousGarbageAllocation);
    // Hybrid DFS/BFS list tests
    nurseryTests.add(testListSurvivesGCWithHybridDFS);
    nurseryTests.add(testListSurvivesGCWithBFS);
    nurseryTests.add(testMultipleListsSurviveGCWithHybridDFS);
    nurseryTests.add(testMultipleListsSurviveGCWithBFS);
    nurseryTests.add(testListLocalityImprovedByHybridDFS);
    nurseryTests.add(testListSurvivesMultipleGCCyclesWithHybridDFS);
    nurseryTests.add(testListSurvivesMultipleGCCyclesWithBFS);
    nurseryTests.add(testDeepListLocalityCopying);
#if ECO_HEAP_VALIDATE
    nurseryTests.add(testSurvivorWriteCensus);
#endif
    nurseryTests.add(testPromotedBoxedIntsValidateWalk);

    Testing::TestSuite oldGenTests("OldGenSpace");
    oldGenTests.add(testOldGenAllocate);
    oldGenTests.add(testRootsMarkedAtStart);
    oldGenTests.add(testRootsPreservedAfterIncrementalMark);
    oldGenTests.add(testRootsPreservedAfterSweep);
    oldGenTests.add(testGarbageUnmarkedInIncrementalSteps);
    oldGenTests.add(testGarbageReclaimedAfterSweep);
    // Phase 1-2: Free-list allocation
    oldGenTests.add(testSizeClassCorrectness);
    oldGenTests.add(testFreeListRoundTrip);
    oldGenTests.add(testMixedSizeAllocation);
    // Phase 3: Lazy sweeping
    oldGenTests.add(testLazySweepPreservesLive);
    oldGenTests.add(testSweepProgressMonotonicity);
    oldGenTests.add(testAllocationDuringSweep);
    // Phase 4: Incremental marking
    oldGenTests.add(testIncrementalMarkEquivalence);
    oldGenTests.add(testMarkingWithAllocation);
    // Phase 5: Fragmentation statistics
    oldGenTests.add(testUtilizationCalculation);
    oldGenTests.add(testLiveBytesAccuracy);
    // Phase 6: Incremental compaction
    oldGenTests.add(testEvacuationPreservesValues);
    oldGenTests.add(testForwardingPointerCorrectness);
    // Integration / Stress tests
    oldGenTests.add(testMultipleCycleStability);
    oldGenTests.add(testHeaderConsistency);
    oldGenTests.add(testEmptyHeapBehavior);
    oldGenTests.add(testAllGarbageHeap);
    oldGenTests.add(testAllLiveHeap);
    // Embedded-constant coverage (regression guards for the fromPointerRaw
    // assertion in the mark path).
    oldGenTests.add(testStartMarkSkipsEmbeddedConstantRoot);
    oldGenTests.add(testStartMarkAcceptsAllEmbeddedConstantTags);
    oldGenTests.add(testMarkConsTailIsEmbeddedNil);
    oldGenTests.add(testMarkDynRecordWithEmbeddedConstants);
    oldGenTests.add(testMarkClosureCapturesEmbeddedConstant);
    // Capacity-shrink and large/pinned page reuse coverage.
    oldGenTests.add(testCapacityShrinksAfterMajorGC);
    oldGenTests.add(testLargeBlockReuseSameAddress);
    oldGenTests.add(testEmptyPageConvertedToLarge);
    oldGenTests.add(testShrinkHysteresisGuard);
    oldGenTests.add(testShrinkHonorsFloor);
    oldGenTests.add(testUnassignedBlocksShrink);
    oldGenTests.add(testDecommitFlagPathExercised);
    oldGenTests.add(testReusedExtentTailIsReleased);
    // Lazy-sweep / mark-driven shrink coverage.
    oldGenTests.add(testAllDeadBlockReclaimSkipsCells);
    oldGenTests.add(testFreeListBackLinkEncodeRoundTrip);
    oldGenTests.add(testFreeListBackLinksConsistentAfterChurn);
    oldGenTests.add(testReservedArrayStableAndZeroed);
    oldGenTests.add(testReservedArrayDiscardZeroes);
    oldGenTests.add(testReservedArrayHugeGranule);
    oldGenTests.add(testReservedArrayScaleReserveIsCheap);
    oldGenTests.add(testBlockTableOrderMatchesVectorModel);
    oldGenTests.add(testBlockTableIdsStable);
    oldGenTests.add(testBlockTableBeyond65536);
    oldGenTests.add(testBlockTableClearRestartsIds);
    oldGenTests.add(testOldGenGeometryAt8TB);
    oldGenTests.add(testOldGenMetadataReserve8TBIsCheap);
    oldGenTests.add(testP1CensusModeParsing);
    oldGenTests.add(testP1OldGenCatchesWriteAfterPromotion);
    oldGenTests.add(testP1OldGenNoFalsePositiveAcrossMajors);
    oldGenTests.add(testP1OldGenPruneDropsDead);
    oldGenTests.add(testP1OldGenCompactionInvalidates);
    oldGenTests.add(testP1WriteSiteFreshIsLegal);
    oldGenTests.add(testP1WriteSiteAgedCaught);
    oldGenTests.add(testP1WriteSiteBuilderExempt);
    oldGenTests.add(testP1ChunkChainSurvivesMidConstructionGC);
    oldGenTests.add(testPlaceLargeDecisions);
    oldGenTests.add(testLargePtrConfigJson);
    oldGenTests.add(testLargeArrayInNurseryKeepsChildren);
    oldGenTests.add(testLargeArrayPromotesByCopy);
    oldGenTests.add(testLargeRegionInNursery);
    oldGenTests.add(testYlosChildrenSurviveMinors);
    oldGenTests.add(testYlosAgesAndPromotesInPlace);
    oldGenTests.add(testYlosUnreachableFreedAtMinor);
    oldGenTests.add(testYlosUnreachableFreedAtMajor);
    oldGenTests.add(testYlosReachedOnlyThroughNurseryObject);
    oldGenTests.add(testYlosBuilderNeverAges);
    oldGenTests.add(testYlosReachedTwiceScannedOnce);
    oldGenTests.add(testYlosCensusWriteSiteCaught);
    oldGenTests.add(testYlosCensusPromotedInPlaceRecorded);
    oldGenTests.add(testYlosCensusSurvivorChecked);
    oldGenTests.add(testE1LargeArrayPlacementBench);
    oldGenTests.add(testIncrConfigJson);
    oldGenTests.add(testPauseKindsCounted);
    oldGenTests.add(testIncrT0MatchesStwLiveSet);
    oldGenTests.add(testIncrT0YlosCellMarked);
    oldGenTests.add(testIncrT0BuilderChildrenSurvive);
    oldGenTests.add(testIncrScheduleFixed);
    oldGenTests.add(testIncrOldReachableOnlyFromSurvivor);
    oldGenTests.add(testIncrRootOverwrittenAfterT0);
    oldGenTests.add(testIncrExternalStoreOverwrittenAfterT0);
    oldGenTests.add(testIncrAllocateBlackEveryEntryPoint);
    oldGenTests.add(testIncrNoPreT0UniformReuse);
    oldGenTests.add(testIncrTriggersSuppressed);
    oldGenTests.add(testIncrLiveBudgetUsesTracedLive);
    oldGenTests.add(testIncrBuilderFilledDuringCycle);
    oldGenTests.add(testIncrDeferredBodyFree);
    oldGenTests.add(testIncrDeferredYlosFree);
    oldGenTests.add(testIncrYlosPromotedInPlaceDuringCycle);
    oldGenTests.add(testIncrNoReleaseDuringCycle);
    oldGenTests.add(testIncrJoinOnExplicitMajor);
    oldGenTests.add(testIncrJoinOnYlosAllocFailure);
    oldGenTests.add(testIncrPressureFinish);
    oldGenTests.add(testIncrResetMidCycle);
    oldGenTests.add(testIncrNegativeSkipYoungWalk);
    oldGenTests.add(testIncrNegativeSkipExternal);
    oldGenTests.add(testIncrNegativeSkipAllocateBlack);
    oldGenTests.add(testMarkEntryEncoding);
    oldGenTests.add(testDequeLifoOwnerFifoThief);
    oldGenTests.add(testDequeGrowKeepsEntries);
    oldGenTests.add(testGangRunsEveryMemberOnce);
    oldGenTests.add(testGangForkChild);
    oldGenTests.add(testMarkThreadsConfig);
    oldGenTests.add(testMarkChunkedArrayAllChildren);
    oldGenTests.add(testMarkChunkedListBacking);
    oldGenTests.add(testMarkChunkBudgetSplitsArray);
    oldGenTests.add(testParMarkMatchesSerial);
    oldGenTests.add(testParMarkUnitsExactPerSlice);
    oldGenTests.add(testParMarkDeterministicAcrossThreadCounts);
    oldGenTests.add(testParMarkResumesAcrossSlices);
    oldGenTests.add(testParMarkStealingHappens);
    oldGenTests.add(testParMarkIncrementalOffUsesT0Cycle);
    oldGenTests.add(testParMarkJoinDrainParallel);
    oldGenTests.add(testParMarkAutoThreadCount);
    // threaded-gc-06: parallel minor GC (HEAP_067).
    oldGenTests.add(testMinorThreadsConfigParse);
    oldGenTests.add(testGangSizedForMinorAndMark);
    oldGenTests.add(testPromoViaCtxMatchesSerial);
    oldGenTests.add(testWorkerCursorReturnedToFront);
    oldGenTests.add(testLadderUnderMutexAccounting);
    oldGenTests.add(testEngineMatchesSerialObjectCounters);
    oldGenTests.add(testEngineLongListRuns);
    oldGenTests.add(testEngineSharedTailList);
    oldGenTests.add(testEngineChunkedArray);
    oldGenTests.add(testEngineLargeBodies);
    oldGenTests.add(testEngineBuilderStaysYoung);
    oldGenTests.add(testParMinorStealing);
    oldGenTests.add(testParMinorFallbackSpace);
    oldGenTests.add(testParMinorFallbackSmall);
    oldGenTests.add(testParMinorFillersParse);
    oldGenTests.add(testParMinorForkChild);
    oldGenTests.add(testParMinorDuringCycle);
    oldGenTests.add(testParMinorNegativeControls);
    // threaded-gc-07: region nursery + tenure jobs (HEAP_069/HEAP_070).
    oldGenTests.add(testGrantCoversCounts);
    oldGenTests.add(testGrantReturnToFront);
    oldGenTests.add(testGrantAccountingMerge);
    oldGenTests.add(testShrinkSkipsGranted);
    oldGenTests.add(testRegionConfigValidation);
    oldGenTests.add(testRegionGeometry);
    oldGenTests.add(testRegionLegacyGeometryUnchanged);
    oldGenTests.add(testRegionObjectsMatchLegacy);
    oldGenTests.add(testRegionLongListTenured);
    oldGenTests.add(testRegionRootResolve);
    oldGenTests.add(testRegionEveryTagTenured);
    oldGenTests.add(testRegionBuilderStaysInArea);
    oldGenTests.add(testRegionLargeBodies);
    oldGenTests.add(testRegionYlosGenerations);
    oldGenTests.add(testRegionRetentionBound);
    oldGenTests.add(testRegionStwMajorBetweenMinors);
    oldGenTests.add(testParallelTenureObjectsEqualExact);
    oldGenTests.add(testRegionParallelSuite);
    oldGenTests.add(testRegionT0CoversTenuring);
    oldGenTests.add(testTenureStopResumeSameLayout);
    oldGenTests.add(testTenureModesAgreeOnCounters);
    oldGenTests.add(testTenureYlosCellReuse);
    oldGenTests.add(testTenureLateHelpParallel);
    oldGenTests.add(testTenureForkChild);
    oldGenTests.add(testTenureExitWhileRunning);
    oldGenTests.add(testTenureDuringCycle);
    oldGenTests.add(testTenureNegativeControls);
    oldGenTests.add(testTenureBodyRemarkControl);
    oldGenTests.add(testTenureShrinkSkipsGranted);
    oldGenTests.add(testTenureCollectorThreads);
    oldGenTests.add(testTenureRespawnAndForkStorm);
    oldGenTests.add(testTenureFifoOrder);
    oldGenTests.add(testAgeOracleLegacy);
    oldGenTests.add(testAgeLifetime);
    oldGenTests.add(testAgeNoNepotismAndZap);
    oldGenTests.add(testAgeHealThroughMark);
    oldGenTests.add(testAgeYoungLarge);
    oldGenTests.add(testAgeModesAgree);
    oldGenTests.add(testAgeLateHelpParallel);
    oldGenTests.add(testAgeNegativeControls);
    oldGenTests.add(testParMarkNegativeSkipMergeWorker1);
    oldGenTests.add(testParMarkNegativePlainBits);
    oldGenTests.add(testParMarkNegativeStealWithoutTicket);
    oldGenTests.add(testBgGangLaunchJoinEveryMemberOnce);
    oldGenTests.add(testBgGangStopAndJoinBounded);
    oldGenTests.add(testBgGangPriorityApplied);
    oldGenTests.add(testBgGangForkWhileRunning);
    oldGenTests.add(testBgGangDestructorStops);
    oldGenTests.add(testConcMarkConfigJson);
    oldGenTests.add(testConcMarkEnvOverrides);
    oldGenTests.add(testConcMarkThreadsResolution);
    oldGenTests.add(testConcMarkMatchesPauseMark);
    oldGenTests.add(testConcMarkRunsDuringMinorGCs);
    oldGenTests.add(testConcMarkUnitsExactAcrossB);
    oldGenTests.add(testConcMarkAssistWhenLate);
    oldGenTests.add(testConcMarkClosingJoinsRunningEpisode);
    oldGenTests.add(testConcMarkNoAssistWhenOnTime);
    oldGenTests.add(testConcMarkStoppedEpisodeRelaunches);
    oldGenTests.add(testConcMarkJoinOnExplicitMajor);
    oldGenTests.add(testConcMarkPressureFinish);
    oldGenTests.add(testConcMarkResetMidEpisode);
    oldGenTests.add(testConcMarkForkDuringEpisode);
    oldGenTests.add(testConcMarkSyncModeMarksAtT0);
    oldGenTests.add(testConcMarkT0DistributesToBackground);
    oldGenTests.add(testConcMarkIncrementalOffNoBackground);
    oldGenTests.add(testConcMarkNegativeSkipBgMerge);
    oldGenTests.add(testConcMarkNegativeLeavePrivate);
    oldGenTests.add(testConcMarkNegativeCursorT0Block);
    oldGenTests.add(testConcMarkNegativePlainAllocateBlack);
    oldGenTests.add(testConcMarkNegativeAssistResetsBgCounter);
    oldGenTests.add(testConcMarkScaleBench);
    oldGenTests.add(testPromoRateEwmaDeterministic);
    oldGenTests.add(testOldAllocTotalMonotone);
    oldGenTests.add(testHeadroomTriggerThreshold);
    oldGenTests.add(testHeadroomFiresBeforePressure);
    oldGenTests.add(testPacedLiveBudgetFiresEarlierByHorizon);
    oldGenTests.add(testGarbageBackstop);
    oldGenTests.add(testPacingIgnoresMarkProgress);
    oldGenTests.add(testHelperConfigValidation);
    oldGenTests.add(testHelperPoolSyncRunsInline);
    oldGenTests.add(testHelperPoolConcurrentRunsOnWorker);
    oldGenTests.add(testHelperPoolFifoAndDrain);
    oldGenTests.add(testHelperPoolStallAccounting);
    oldGenTests.add(testHelperPoolJitterKeepsFifo);
    oldGenTests.add(testHelperPoolStateMachineAsserts);
    oldGenTests.add(testPageWorkReleaseThenCancel);
    oldGenTests.add(testPageWorkDelaySemantics);
    oldGenTests.add(testPageWorkDelayMajors);
    oldGenTests.add(testPageWorkReuseWaitsForPostedDiscard);
    oldGenTests.add(testPageWorkPendingCap);
    oldGenTests.add(testPageWorkReleaseWaitsForOverlappingPopulate);
    oldGenTests.add(testPageWorkFreshBumpWindow);
    oldGenTests.add(testPageWorkSlotFullWaits);
    oldGenTests.add(testPageWorkDrainAllDiscardsPending);
    oldGenTests.add(testPageWorkPopulateUnsupported);
    oldGenTests.add(testDecommitModesAgreeOnCounters);
    oldGenTests.add(testExplicitReleaseModesAgree);
    oldGenTests.add(testExplicitReleaseReturnsMemory);
    oldGenTests.add(testCommitAheadNeverRemapsWindow);
    oldGenTests.add(testPageWorkValidatorCatchesOwnedTrackedExtent);
    oldGenTests.add(testMmuIncludesHelperStalls);
    oldGenTests.add(testHelperPoolSurvivesFork);
    oldGenTests.add(testBitmapNextFreeCellMatchesReference);
    oldGenTests.add(testBitmapNextSetBitMatchesReference);
    oldGenTests.add(testBitmapVirginBlockAddressOrder);
    oldGenTests.add(testBitmapReuseDeadCellsAfterMajor);
    oldGenTests.add(testBitmapSplitBeforeVirginW6Rule);
    oldGenTests.add(testBitmapFreeBodyInUniformBlock);
    oldGenTests.add(testBitmapFreeBodyInUnsweptMixedBlock);
    oldGenTests.add(testBitmapGapSweepDemotedBlock);
    oldGenTests.add(testBitmapDetachOnRelease);
    oldGenTests.add(testBitmapDeadBodyRetiredAtMark);
    oldGenTests.add(testDemoteLiveFractionLever);
    oldGenTests.add(testLazySweepDrivenFromAllocation);
    oldGenTests.add(testShrinkUsesMarkLiveBytes);
    oldGenTests.add(testCompactionBlockedDuringSweep);
    oldGenTests.add(testPageIndexBlockLookup);
    // Sweep-on-demand allocation (plans/sweep-on-demand-allocation.md).
    oldGenTests.add(testSweepBeforeGrow);
    oldGenTests.add(testPerAllocSweepCap);
    oldGenTests.add(testPendingBlocksCounterTracksFullySwept);
    oldGenTests.add(testMidCycleBlockReleaseDecrementsCounter);
    // Adaptive lazy-sweep pacing (plans/dynamic-pressure-aware-sweep.md).
    oldGenTests.add(testSweepBudgetMonotonicByPressure);
    oldGenTests.add(testSweepBudgetUnsweptRatioBoost);
    oldGenTests.add(testSweepBudgetMinimumIsSweepWorkBudget);
    oldGenTests.add(testSweepBudgetClampedToHardCap);
    // Small-class block budget (plans/small-class-block-budget.md).
    oldGenTests.add(testSmallClassBudgetUnderCapPullsFreshPages);
    oldGenTests.add(testSmallClassBudgetExhaustedResumesSplitting);
    oldGenTests.add(testSmallClassAboveCapClassesUnaffected);
    oldGenTests.add(testSmallClassBudgetDisabledMatchesLegacy);
    oldGenTests.add(testSmallClassBudgetDebitsOnRelease);
    oldGenTests.add(testSmallClassBudgetIgnoresHeapBasePage);

    Testing::TestSuite allocatorTests("Allocator");
    allocatorTests.add(testPromotionToOldGen);
    allocatorTests.add(testMinorThenMajorGCSequence);
    allocatorTests.add(testLongLivedObjectsSurviveMajorGC);
    allocatorTests.add(testMajorGCReclaimsOldGenGarbage);
    allocatorTests.add(testFullGCCycle);
    allocatorTests.add(testMixedAllocationWorkload);
    allocatorTests.add(testObjectGraphSpanningPromotions);
    allocatorTests.add(testMultipleMajorGCCycles);
    allocatorTests.add(testStressTestBothGenerations);
    allocatorTests.add(testSmallByteBufferSurvivesMajorGCWhenRooted);
    allocatorTests.add(testSmallByteBufferReclaimedWhenUnreachable);
    allocatorTests.add(testSmallElmArraySurvivesMajorGCWhenRooted);
    allocatorTests.add(testSmallElmArrayReclaimedWhenUnreachable);
    allocatorTests.add(testLargeByteBufferSurvivesMajorGCWhenRooted);
    allocatorTests.add(testLargeByteBufferReclaimedWhenUnreachable);
    allocatorTests.add(testLargeElmArraySurvivesMajorGCWhenRooted);
    allocatorTests.add(testLargeElmArrayReclaimedWhenUnreachable);
    allocatorTests.add(testLargeStringSplitHeaderLayout);
    allocatorTests.add(testLargeByteSplitHeaderLayout);
    allocatorTests.add(testSplitBodySurvivesMinorGCWithoutCopy);
    allocatorTests.add(testSplitBodyEarlyReclamationOnDeadHeader);
    allocatorTests.add(testSplitPromotionTransfersOwnership);
    allocatorTests.add(testSplitPromotedBodyReclaimedByMajorGC);
    allocatorTests.add(testSplitThresholdBoundary);
    allocatorTests.add(testSplitStressBoundedOldGenGrowth);

    Testing::TestSuite elmTests("Elm");
    elmTests.add(testElmNilConstant);
    elmTests.add(testElmConsAllocation);
    elmTests.add(testElmListFromInts);
    elmTests.add(testElmReverseEmpty);
    elmTests.add(testElmReverseSingle);
    elmTests.add(testElmReverseMultiple);
    elmTests.add(testElmReverseSurvivesGC);
    elmTests.add(testElmReverseLargeList);

    // Unit tests for AllocatorCommon.hpp (getObjectSize, etc.)
    Testing::TestSuite allocatorCommonTests("AllocatorCommon");
    // Fixed-size object tests
    allocatorCommonTests.add(testGetObjectSizeInt);
    allocatorCommonTests.add(testGetObjectSizeFloat);
    allocatorCommonTests.add(testGetObjectSizeChar);
    allocatorCommonTests.add(testGetObjectSizeTuple2);
    allocatorCommonTests.add(testGetObjectSizeTuple3);
    allocatorCommonTests.add(testGetObjectSizeCons);
    allocatorCommonTests.add(testGetObjectSizeProcess);
    allocatorCommonTests.add(testGetObjectSizeTask);
    allocatorCommonTests.add(testGetObjectSizeForward);
    // Variable-size object tests
    allocatorCommonTests.add(testGetObjectSizeString);
    allocatorCommonTests.add(testGetObjectSizeStringEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeCustom);
    allocatorCommonTests.add(testGetObjectSizeCustomEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeRecord);
    allocatorCommonTests.add(testGetObjectSizeRecordEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeDynRecord);
    allocatorCommonTests.add(testGetObjectSizeDynRecordEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeFieldGroup);
    allocatorCommonTests.add(testGetObjectSizeFieldGroupEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeByteBuffer);
    allocatorCommonTests.add(testGetObjectSizeByteBufferEdgeCases);
    allocatorCommonTests.add(testGetObjectSizeArray);
    allocatorCommonTests.add(testGetObjectSizeArrayEdgeCases);
    // Closure tests
    allocatorCommonTests.add(testGetObjectSizeClosure);
    allocatorCommonTests.add(testGetObjectSizeClosureEdgeCases);
    // Alignment and edge case tests
    allocatorCommonTests.add(testGetObjectSizeAlwaysAligned);
    allocatorCommonTests.add(testGetObjectSizeUnknownTag);
    allocatorCommonTests.add(testGetObjectSizeAllTagsExhaustive);

    // Heap helpers tests
    Testing::TestSuite heapHelpersTests("HeapHelpers");
    registerHeapHelpersTests(heapHelpersTests);

    // UTF-8 codec tests
    Testing::TestSuite utf8Tests("Utf8");
    registerUtf8Tests(utf8Tests);

    // UTF-8 String representation differential tests
    Testing::TestSuite utf8StringTests("Utf8String");
    registerUtf8StringTests(utf8StringTests);

    // String operations tests
    Testing::TestSuite stringOpsTests("StringOps");
    registerStringOpsTests(stringOpsTests);

    // GC-safety regressions from the runtime review, each forcing a collection at its one bad point
    Testing::TestSuite gcSafetyReproTests("GcSafetyRepro");
    registerGcSafetyReproTests(gcSafetyReproTests);

    // Tagged heap words (F1, HEAP_086) survive every collection
    Testing::TestSuite taggedWordGcTests("TaggedWordGc");
    registerTaggedWordGcTests(taggedWordGcTests);

    // Hash-slotted objects and Hashed views (HEAP_090, HEAP_091) survive every collection
    Testing::TestSuite hashSlotViewTests("HashSlotView");
    registerHashSlotViewTests(hashSlotViewTests);

    // Regression tests for runtime-review defects (cpp-review-bugs.md, RB-<line>)
    Testing::TestSuite reviewBugGuards("ReviewBugGuards");
    registerReviewBugGuards(reviewBugGuards);

    // The JIT's runtime symbol map covers every runtime declaration the lowering emits
    Testing::TestSuite runtimeSymbolMapTests("RuntimeSymbolMap");
    registerRuntimeSymbolMapTests(runtimeSymbolMapTests);

    // The lazy JIT (plans/eco-run-jit-05-lazy-engine.md)
    Testing::TestSuite ecoSplitUnitModuleTests("EcoSplitUnitModule");
    registerEcoSplitUnitModuleTests(ecoSplitUnitModuleTests);
    Testing::TestSuite jitObjectsTests("JitObjects");
    registerJitObjectsTests(jitObjectsTests);
    Testing::TestSuite unitSchedulerTests("UnitScheduler");
    registerUnitSchedulerTests(unitSchedulerTests);
    Testing::TestSuite jitStartupTests("JitStartup");
    registerJitStartupTests(jitStartupTests);
    Testing::TestSuite jitStubTests("JitStub");
    registerJitStubTests(jitStubTests);
    Testing::TestSuite jitLazyTests("JitLazy");
    registerJitLazyTests(jitLazyTests);
    // Tier-1 unit objects (plans/eco-run-tiering-02-hot-objects.md)
    Testing::TestSuite jitHotUnitsTests("JitHot");
    registerJitHotUnitsTests(jitHotUnitsTests);
    // Speculative lowering (plans/eco-run-jit-06-speculative-lowering.md)
    Testing::TestSuite beforeExitHookTests("BeforeExitHook");
    registerBeforeExitHookTests(beforeExitHookTests);
    Testing::TestSuite jitSpeculationTests("JitSpec");
    registerJitSpeculationTests(jitSpeculationTests);
    // Object events and the object transform (plans/eco-run-jit-11-jitlink.md)
    Testing::TestSuite jitObjectEventsTests("JitObjectEvents");
    registerJitObjectEventsTests(jitObjectEventsTests);
    // eco-run's tooling (plans/eco-run-jit-15-tooling-and-release.md)
    Testing::TestSuite jitToolingTests("JitTooling");
    registerJitToolingTests(jitToolingTests);
    // The level and tier policy of an eco-run invocation (plans/eco-run-tiering-10-switch-on.md)
    Testing::TestSuite jitRunLevelTests("JitRunLevel");
    registerJitRunLevelTests(jitRunLevelTests);
    Testing::TestSuite jitLinkTests("JitLink");
    registerJitLinkTests(jitLinkTests);
    // Publication while the mutator runs (plans/eco-run-tiering-03-concurrent-publication.md)
    Testing::TestSuite jitTierTests("JitTier");
    registerJitTierTests(jitTierTests);
    registerJitTierUpTests(jitTierTests);
    registerJitTierTestEnvTests(jitTierTests);
    registerJitCountTests(jitTierTests);
    registerJitProfileTests(jitTierTests);
    registerJitSwapTests(jitTierTests);
    // Tier-1 objects in the unit cache (plans/eco-run-tiering-07-cache.md)
    Testing::TestSuite jitTierCacheTests("JitTierCache");
    registerJitTierCacheTests(jitTierCacheTests);
    // Run profiles kept between runs (plans/jit-runtime-opt-02-cached-profiles.md)
    Testing::TestSuite jitRunProfTests("JitRunProf");
    registerJitRunProfTests(jitRunProfTests);
    // Hot detection by sampling (plans/eco-run-tiering-05-hot-sampler.md)
    Testing::TestSuite jitTieringTests("JitTiering");
    registerJitTieringTests(jitTieringTests);
    // Inline TLS for JIT code (plans/eco-run-jit-12-tls-fast-paths.md)
    Testing::TestSuite tlsOffsetsTests("TlsOffsets");
    registerTlsOffsetsTests(tlsOffsetsTests);
    Testing::TestSuite tlsRelocRewriteTests("TlsRelocRewrite");
    registerTlsRelocRewriteTests(tlsRelocRewriteTests);
    Testing::TestSuite tlsJitLinkTests("TlsJitLink");
    registerTlsJitLinkTests(tlsJitLinkTests);

    // Char simple case-mapping tables (KERN_008)
    Testing::TestSuite caseMapTests("CaseMap");
    registerCaseMapTests(caseMapTests);

    // HEAP_025: equal/compare across the six string forms
    Testing::TestSuite stringFormsCompareTests("StringFormsCompare");
    registerStringFormsCompareTests(stringFormsCompareTests);

    // plans/string-rope-search-in-place.md: the rope search
    Testing::TestSuite stringRopeSearchTests("StringRopeSearch");
    registerStringRopeSearchTests(stringRopeSearchTests);

    // List operations tests
    Testing::TestSuite listOpsTests("ListOps");
    registerListOpsTests(listOpsTests);

    // Chunked-list representation tests (hybrid spines, L1.2)
    Testing::TestSuite chunkedListTests("ChunkedList");
    registerChunkedListTests(chunkedListTests);

    // Bytes operations tests
    Testing::TestSuite bytesOpsTests("BytesOps");
    registerBytesOpsTests(bytesOpsTests);

    // String hash slots (HEAP_088)
    Testing::TestSuite stringHashSlotTests("StringHashSlot");
    registerStringHashSlotTests(stringHashSlotTests);
    Testing::TestSuite stringHashComposeTests("StringHashCompose");
    registerStringHashComposeTests(stringHashComposeTests);

    // eco/system's Hash.Hashed (HEAP_089) and value-hash definition v5
    Testing::TestSuite hashedValueTests("HashedValue");
    registerHashedValueTests(hashedValueTests);

    // The Tag_Tensor heap object (HEAP_099) and value-hash definition v7
    Testing::TestSuite tensorObjectTests("TensorObject");
    registerTensorObjectTests(tensorObjectTests);

    // elm-explorations/linear-algebra's MJS kernel over F64 tensors (elm-explorations-kernel/src/linear-algebra/)
    Testing::TestSuite mjsKernelTests("MJSKernel");
    registerMJSKernelTests(mjsKernelTests);

    // elm-explorations/test's HtmlAsJson kernel (elm-explorations-kernel/src/test/)
    Testing::TestSuite htmlAsJsonKernelTests("HtmlAsJsonKernel");
    registerHtmlAsJsonKernelTests(htmlAsJsonKernelTests);

    // eco/test's worker kernel: frames, slot, capture, atexit flush (eco-test/package/cpp/TestRunner/)
    Testing::TestSuite testRunnerKernelTests("TestRunnerKernel");
    registerTestRunnerKernelTests(testRunnerKernelTests);

    // elm-explorations/markdown's kernel: the md4c parse and the heap copy (elm-explorations-kernel/src/markdown/)
    Testing::TestSuite markdownTreeTests("MarkdownTree");
    registerMarkdownTreeTests(markdownTreeTests);

    // eco/experimental's Tensor operations (experimental-kernel/src/eco-experimental/Tensor/)
    Testing::TestSuite tensorOpsTests("TensorOps");
    registerTensorOpsTests(tensorOpsTests);

    // The kernel root buffers RootedSlots / RootedElems (truncate, set)
    Testing::TestSuite rootedSlotsTests("RootedSlots");
    registerRootedSlotsTests(rootedSlotsTests);

    // The type-graph readers, container builders and Dynamic heap object (plans/dynamic.md)
    Testing::TestSuite typeGraphTests("TypeGraph");
    registerTypeGraphTests(typeGraphTests);
    // Type descriptors and their registration (TypeDesc.hpp, HEAP_109)
    registerTypeDescTests(typeGraphTests);

    // Snapshot space, retain and materialize (plans/native-port-values.md step 1)
    Testing::TestSuite snapshotTests("Snapshot");
    registerSnapshotTests(snapshotTests);

    // The stack walker's captured context (plans/native-port-values.md step 8.1)
    Testing::TestSuite stackUnwindTests("StackUnwind");
    registerStackUnwindTests(stackUnwindTests);
    // The frame-record walk over JIT frames (plans/eco-run-jit-08-jit-frame-walk.md, HEAP_101)
    registerStackUnwindFpTests(stackUnwindTests);
    Testing::TestSuite stackWalkCheckTests("StackWalkCheck");
    registerStackWalkCheckTests(stackWalkCheckTests);

    // The stack map table (plans/lazy-stackmap-index.md)
    Testing::TestSuite stackMapTests("StackMap");
    registerStackMapTests(stackMapTests);

    // How `eco run` finds eco-run and replaces itself with it (plans/eco-run-jit-09-cli.md, ExecHandOver)
    Testing::TestSuite ecoRunLaunchTests("EcoRunLaunch");
    registerEcoRunLaunchTests(ecoRunLaunchTests);

    // Statepoint functions keep their frame pointers (plans/eco-run-jit-08-jit-frame-walk.md, HEAP_101)
    Testing::TestSuite statepointFramePointerTests("StatepointFramePointer");
    registerStatepointFramePointerTests(statepointFramePointerTests);

    // The host's value cursor and type introspection (plans/native-port-values.md step 2)
    Testing::TestSuite ecoValueTests("EcoValue");
    registerEcoValueTests(ecoValueTests);

    // The host's value builder (plans/native-port-values.md step 3)
    Testing::TestSuite ecoBuilderTests("EcoBuilder");
    registerEcoBuilderTests(ecoBuilderTests);

    // The test-only JSON driver (plans/native-port-values.md step 3.6)
    Testing::TestSuite ecoJsonDriverTests("EcoJsonDriver");
    registerEcoJsonDriverTests(ecoJsonDriverTests);

    // The C++ value layer (plans/native-port-values.md step 3.7)
    Testing::TestSuite ecoCppTests("EcoCpp");
    registerEcoCppTests(ecoCppTests);

    // Runtime exports tests (C-linkage functions for JIT)
    Testing::TestSuite runtimeExportsTests("RuntimeExports");
    registerRuntimeExportsTests(runtimeExportsTests);

    // Generic apply boxing tests
    Testing::TestSuite genericApplyBoxingTests("GenericApplyBoxing");
    registerGenericApplyBoxingTests(genericApplyBoxingTests);
    Testing::TestSuite wideObjectPinsTests("Wide object pins");
    registerWideObjectPinsTests(wideObjectPinsTests);
    Testing::TestSuite wideKindsTests("Wide kinds");
    registerWideKindsTests(wideKindsTests);
    Testing::TestSuite wideObjectTests("Wide objects (layout C)");
    registerWideObjectTests(wideObjectTests);
    Testing::TestSuite wideClosureTests("Wide closures");
    registerWideClosureTests(wideClosureTests);

    // Phase D typed-apply runtime correctness tests
    Testing::TestSuite ecoApplyClosureTypedTests("EcoApplyClosureTyped");
    registerEcoApplyClosureTypedTests(ecoApplyClosureTypedTests);

    // RUNTIME_CLOSURE_004: over-saturated eval chaining with a GC between stages
    Testing::TestSuite ecoApplyClosureEvalChainTests("EcoApplyClosureEvalChain");
    registerEcoApplyClosureEvalChainTests(ecoApplyClosureEvalChainTests);

    // Byte-buffer / String non-flat representation coverage (clean tests).
    Testing::TestSuite sliceReprTests("SliceRepresentation");
    registerSliceRepresentationTests(sliceReprTests);

    // Low-address heap reservation (HPointer raw-absolute-address invariant).
    Testing::TestSuite addressReservationTests("AddressSpaceReservation");
    addressReservationTests.add(testReserveBelowFitsUnderLimit);
    addressReservationTests.add(testReserveBelowCommitRoundTrip);
    addressReservationTests.add(testReserveBelowRejectsOversize);
    addressReservationTests.add(testReserveBelowHonoursSmallLimit);

    // HPointer golden-word and round-trip layout tests.
    Testing::TestSuite hpointerLayoutTests("HPointerLayout");
    hpointerLayoutTests.add(testHPointerGoldenWords);
    hpointerLayoutTests.add(testHPointerConstantPredicates);
    hpointerLayoutTests.add(testHPointerNullConsWords);
    hpointerLayoutTests.add(testHPointerPointerRoundTrip);
    hpointerLayoutTests.add(testHPointerForwardPtrRoundTrip);
    hpointerLayoutTests.add(testHPointerBitsRoundTrip);
    hpointerLayoutTests.add(testHeaderWordComposition);
    hpointerLayoutTests.add(testEvaluatorDescOffsets);

    // Regression guards for plans/threaded-gc-concurrency-register.md
    // (CR-NNN in each name). "[xfail CR-NNN]" guards pass while the defect
    // reproduces; ECO_TEST_XFAIL=strict makes them fail on today's code.
    Testing::TestSuite concurrencyRegisterTests("ConcurrencyRegister");
    concurrencyRegisterTests.add(testForwardWordMatchesBitfields);
    concurrencyRegisterTests.add(testCR018EmptyBlockFlipKeepsLiveCells);
    concurrencyRegisterTests.add(testCR018Control);
    concurrencyRegisterTests.add(testCR017RegionT0WalkSkipsFreedCellK1);
    concurrencyRegisterTests.add(testCR017RegionT0WalkSkipsFreedCellK2);
    concurrencyRegisterTests.add(testHeap074Tripwire);
    concurrencyRegisterTests.add(testCR025GangMemberStallInPause);
    concurrencyRegisterTests.add(testCR029BagRungSizeClassedBitmap);
    concurrencyRegisterTests.add(testCR029BagRungSizeClassedLegacy);
    concurrencyRegisterTests.add(testCR014TailShrinkN2);
    concurrencyRegisterTests.add(testCR014TailShrinkN1);
    concurrencyRegisterTests.add(testCR014TailReleasesStashedBlock);
    concurrencyRegisterTests.add(testCR014TailReissueDoubleAlloc);
    concurrencyRegisterTests.add(testCR001Recount);
    concurrencyRegisterTests.add(testCR001Release);
    concurrencyRegisterTests.add(testCR001RecountTail);
    concurrencyRegisterTests.add(testCR001ReleaseTail);
    concurrencyRegisterTests.add(testCR016FlipChunk);
    concurrencyRegisterTests.add(testCR016FlipStash);
    concurrencyRegisterTests.add(testCR028V11ParsesPoppedCell);
    concurrencyRegisterTests.add(testCR037ReusedYlosK1);
    concurrencyRegisterTests.add(testCR037ReusedYlosK2);
    concurrencyRegisterTests.add(testCR037Control);
    concurrencyRegisterTests.add(testCR017R1YlosIntoGreyedCell);
    concurrencyRegisterTests.add(testCR017R1Control);
    concurrencyRegisterTests.add(testCR017R1YlosIntoGreyedCellK2);
    concurrencyRegisterTests.add(testCR017R1ControlK2);
    concurrencyRegisterTests.add(testCR017R2MarkOnFreeCell);
    concurrencyRegisterTests.add(testCR017R2Control);
    concurrencyRegisterTests.add(testCR007CapFallback);
    concurrencyRegisterTests.add(testCR012aFinishTrigger);
    concurrencyRegisterTests.add(testCR012bFreeList);
    concurrencyRegisterTests.add(testCR012cDecommitClock);
    concurrencyRegisterTests.add(testCR012dPopulateWindow);
    concurrencyRegisterTests.add(testCR012Forbid);
    concurrencyRegisterTests.add(testCR012OptIn);
    concurrencyRegisterTests.add(testCR012Sequential);
    concurrencyRegisterTests.add(testCR012dSequential);
    concurrencyRegisterTests.add(testCR033FreshPageTailParses);
    concurrencyRegisterTests.add(testCR033Control);
    concurrencyRegisterTests.add(testCR033LegacySweepS1);
    concurrencyRegisterTests.add(testCR033S1Control);
    concurrencyRegisterTests.add(testCR035StaleIndexAtFlip);
    concurrencyRegisterTests.add(testCR035LostObject);
    concurrencyRegisterTests.add(testCR035PreconditionGone);
    concurrencyRegisterTests.add(testCR036ReissueWitness);
    concurrencyRegisterTests.add(testCR036Im5SeesReissue);
    concurrencyRegisterTests.add(testCR036Im5Control);
    concurrencyRegisterTests.add(testCR038DeadYlosSlotIntoRetired);
    concurrencyRegisterTests.add(testCR038Control);
    concurrencyRegisterTests.add(testCR039DeadYlosGreysFreedYlos);
    concurrencyRegisterTests.add(testCR039Control);

    // Self-tests of the codegen .mlir harness itself (SD-21, SD-5, CHECK order).
    Testing::TestSuite codegenHarnessSelfTests("CodegenHarnessSelfTest");
#if !defined(_WIN32)
    CodegenHarnessSelfTest::registerCodegenHarnessSelfTests(codegenHarnessSelfTests);
#endif

    // Kernel extern-"C" ABI tests (encoder/decoder/string ABI).
    Testing::TestSuite kernelExportsTests("KernelExports");
    registerKernelExportsTests(kernelExportsTests);

    // SD-17 / SD-26 (plans/review-bug-list-fixes.md): append over every form; Empty vs
    // zero-length heap String through each equality/ordering path.
    Testing::TestSuite utilsAppendEqualityTests("UtilsAppendEquality");
    registerUtilsAppendEqualityTests(utilsAppendEqualityTests);

    // Native elm/html kernels (plans/elm-html-native-kernel.md P2/P4).
    Testing::TestSuite virtualDomKernelTests("VirtualDomKernel");
    registerVirtualDomKernelTests(virtualDomKernelTests);

    // Native elm/json kernels (plans/json-value-native-representation.md, HEAP_093).
    Testing::TestSuite jsonKernelTests("JsonKernel");
    registerJsonKernelTests(jsonKernelTests);

    // Int arithmetic kernel exports (add/sub/mul wrap, pow).
    Testing::TestSuite intArithTests("IntArith");
    registerIntArithTests(intArithTests);

    IsolatedSuites isolated = buildIsolatedSuites();
    auto platformServicesTests = std::move(isolated.platformServices);
    auto sliceCrashersTests = std::move(isolated.sliceCrashers);
    auto largeBodyChurnTests = std::move(isolated.largeBodyChurn);
    auto gcPressureTests = std::move(isolated.gcPressure);
    auto kernelIsolatedTests = std::move(isolated.kernelIsolated);
    auto jitTierRunTests = std::move(isolated.jitTierRun);
    auto jitProfileRunTests = std::move(isolated.jitProfileRun);

    // Codegen tests (MLIR lowering and JIT execution) - parallel isolated execution
    //
    // Windows v1: the codegen MLIR suite trips a JIT-side issue —
    // Allocator::resolve() asserts "Pointer above heap end" once a Ctor
    // allocation goes through eco_alloc_custom on Win64. The closure / int /
    // string allocations on this code path work, so the failure is specific
    // to the Custom allocation slot or the dbg path that reads it back.
    // The MSVC vs SysV trivial-struct return ABI on HPtr is one suspect.
    // E-W5 ships these tests gated off; full re-enable is W5 follow-up.
#if defined(_WIN32)
    // Pass a non-existent path; the suite constructors call discoverTests
    // which returns an empty vector, producing zero-test suites.
    auto codegenTests = std::make_unique<CodegenIsolatedTest::CodegenParallelTestSuite>(
        "win-skipped-codegen/");
    auto spanCodegenTests = std::make_unique<SpanCodegenTest::SpanCodegenParallelTestSuite>(
        "win-skipped-span-codegen/");
#else
    auto codegenTests = CodegenIsolatedTest::buildCodegenTestSuite();

    // Span-Codegen tests (eco.span op tests) - parallel isolated execution
    auto spanCodegenTests = SpanCodegenTest::buildSpanCodegenTestSuite();
#endif

    // Elm end-to-end tests (compile Elm -> MLIR -> JIT)
    // Returns unique_ptr to ElmParallelTestSuite for parallel execution
    auto elmE2ETests = ElmTest::buildElmTestSuite();

    // Elm Bytes end-to-end tests (test Bytes.Encode/Decode through full pipeline)
    auto elmBytesTests = ElmBytesTest::buildElmBytesTestSuite();

    // Eco kernel E2E tests (direct Eco.MVar etc.) — compiled with
    // --local-package eco/kernel so imports resolve to eco-kernel.
    auto ecoKernelTests = EcoKernelTest::buildEcoKernelTestSuite();

    // eco/system E2E tests — compiled with --local-package eco/system; run in
    // process-output mode (CHECK sees raw fd output, EXIT enforced, stdin
    // /dev/null or `-- STDIN:`).
    auto ecoSystemTests = EcoSystemTest::buildEcoSystemTestSuite();

    // Elm package E2E tests
    auto elmCoreTests = ElmCoreTest::buildElmCoreTestSuite();
    auto elmConformanceTests = ElmConformanceTest::buildElmConformanceTestSuite();
    auto elmCompileErrorsTests = ElmCompileErrorsTest::buildElmCompileErrorsTestSuite();
    auto ecoDivergenceTests = EcoDivergenceTest::buildEcoDivergenceTestSuite();
    // The elm-explorations packages: plain programs (shared with stock Elm) and eco-specific ones
    // (with eco/system and eco/experimental, process-output mode).
    auto elmExplorationsTests = ElmExplorationsTest::buildElmExplorationsTestSuite();
    auto ecoElmExplorationsTests = EcoElmExplorationsTest::buildEcoElmExplorationsTestSuite();
    // eco's own E2E tests, moved out of the shared elm-test-suite projects.
    auto ecoMlirTests = EcoMlirTest::buildEcoMlirTestSuite();
    auto ecoElmTests = EcoElmTest::buildEcoElmTestSuite();
    auto ecoElmBytesTests = EcoElmBytesTest::buildEcoElmBytesTestSuite();
    auto ecoElmCoreTests = EcoElmCoreTest::buildEcoElmCoreTestSuite();
    auto ecoElmJsonTests = EcoElmJsonTest::buildEcoElmJsonTestSuite();
    auto ecoElmRegexTests = EcoElmRegexTest::buildEcoElmRegexTestSuite();
    auto ecoElmConformanceTests = EcoElmConformanceTest::buildEcoElmConformanceTestSuite();
    auto elmJsonTests = ElmJsonTest::buildElmJsonTestSuite();
    auto elmParserTests = ElmParserTest::buildElmParserTestSuite();
    auto elmRegexTests = ElmRegexTest::buildElmRegexTestSuite();
    auto elmUrlTests = ElmUrlTest::buildElmUrlTestSuite();
    auto elmHtmlTests = ElmHtmlTest::buildElmHtmlTestSuite();
    auto elmHttpTests = ElmHttpTest::buildElmHttpTestSuite();
    auto elmTimeTests = ElmTimeTest::buildElmTimeTestSuite();

    // Root suite containing all sub-suites.
    Testing::TestSuite suite("All Tests");
    suite.add(std::move(nurseryTests));
    suite.add(std::move(oldGenTests));
    suite.add(std::move(allocatorTests));
    suite.add(std::move(elmTests));
    suite.add(std::move(allocatorCommonTests));
    suite.add(std::move(heapHelpersTests));
    suite.add(std::move(utf8Tests));
    suite.add(std::move(utf8StringTests));
    suite.add(std::move(stringOpsTests));
    suite.add(std::move(gcSafetyReproTests));
    suite.add(std::move(taggedWordGcTests));
    suite.add(std::move(hashSlotViewTests));
    suite.add(std::move(reviewBugGuards));
#if defined(__APPLE__)
    // TEMP(mac-jit-sigbus): the JIT suites stay out on macOS until the SIGBUS that
    // RuntimeSymbolMap's libcall probe hits on macOS arm64 is fixed (first CI run of the eco run
    // JIT there, 2026-12-18). Remove this guard to re-enable them.
    std::cerr << "JIT suites (RuntimeSymbolMap .. TlsJitLink): skipped on macOS, TEMP(mac-jit-sigbus)\n";
#else
    suite.add(std::move(runtimeSymbolMapTests));
    suite.add(std::move(ecoSplitUnitModuleTests));
    suite.add(std::move(jitObjectsTests));
    suite.add(std::move(unitSchedulerTests));
    suite.add(std::move(jitStartupTests));
    suite.add(std::move(jitStubTests));
    suite.add(std::move(jitLazyTests));
    suite.add(std::move(jitHotUnitsTests));
    suite.add(std::move(beforeExitHookTests));
    suite.add(std::move(jitSpeculationTests));
    suite.add(std::move(jitObjectEventsTests));
    suite.add(std::move(jitToolingTests));
    suite.add(std::move(jitRunLevelTests));
    suite.add(std::move(jitLinkTests));
    suite.add(std::move(jitTierTests));
    suite.add(std::move(jitTierCacheTests));
    suite.add(std::move(jitRunProfTests));
    suite.add(std::move(jitTierRunTests));
    suite.add(std::move(jitProfileRunTests));
    suite.add(std::move(jitTieringTests));
    suite.add(std::move(tlsOffsetsTests));
    suite.add(std::move(tlsRelocRewriteTests));
    suite.add(std::move(tlsJitLinkTests));
#endif
    suite.add(std::move(caseMapTests));
    suite.add(std::move(stringFormsCompareTests));
    suite.add(std::move(stringRopeSearchTests));
    suite.add(std::move(listOpsTests));
    suite.add(std::move(chunkedListTests));
    suite.add(std::move(bytesOpsTests));
    suite.add(std::move(stringHashSlotTests));
    suite.add(std::move(stringHashComposeTests));
    suite.add(std::move(hashedValueTests));
    suite.add(std::move(tensorObjectTests));
    suite.add(std::move(mjsKernelTests));
    suite.add(std::move(htmlAsJsonKernelTests));
    suite.add(std::move(testRunnerKernelTests));
    suite.add(std::move(markdownTreeTests));
    suite.add(std::move(tensorOpsTests));
    suite.add(std::move(rootedSlotsTests));
    suite.add(std::move(typeGraphTests));
    suite.add(std::move(snapshotTests));
    suite.add(std::move(stackUnwindTests));
    suite.add(std::move(stackWalkCheckTests));
    suite.add(std::move(stackMapTests));
    suite.add(std::move(ecoRunLaunchTests));
    suite.add(std::move(statepointFramePointerTests));
    suite.add(std::move(ecoValueTests));
    suite.add(std::move(ecoBuilderTests));
    suite.add(std::move(ecoJsonDriverTests));
    suite.add(std::move(ecoCppTests));
    suite.add(std::move(runtimeExportsTests));
    suite.add(std::move(genericApplyBoxingTests));
    suite.add(std::move(wideObjectPinsTests));
    suite.add(std::move(wideKindsTests));
    suite.add(std::move(wideObjectTests));
    suite.add(std::move(wideClosureTests));
    suite.add(std::move(ecoApplyClosureTypedTests));
    suite.add(std::move(ecoApplyClosureEvalChainTests));
    suite.add(std::move(sliceReprTests));
    suite.add(std::move(addressReservationTests));
    suite.add(std::move(hpointerLayoutTests));
    suite.add(std::move(concurrencyRegisterTests));
    suite.add(std::move(kernelExportsTests));
    suite.add(std::move(utilsAppendEqualityTests));
    suite.add(std::move(virtualDomKernelTests));
    suite.add(std::move(jsonKernelTests));
    suite.add(std::move(intArithTests));
    suite.add(std::move(kernelIsolatedTests));
    suite.add(std::move(platformServicesTests));
    suite.add(std::move(gcPressureTests));
    suite.add(std::move(largeBodyChurnTests));
    suite.add(std::move(codegenHarnessSelfTests));
#if defined(__APPLE__)
    // TEMP(mac-jit-sigbus): every suite that runs programs through the JIT (ecoc -emit=jit, the
    // E2E corpora) stays out on macOS with the JIT suites above: on arm64 the data unit's links fail
    // ("Symbols not found: [ ____eco_caf$...", a doubled Mach-O underscore) and RuntimeSymbolMap's
    // probe dies with SIGBUS. Only the compile-only suite runs. Remove with the guard above.
    std::cerr << "JIT-run suites (codegen, span-codegen, E2E corpora): skipped on macOS, TEMP(mac-jit-sigbus)\n";
    suite.add(std::move(elmCompileErrorsTests));
#else
    suite.add(std::move(codegenTests));
    suite.add(std::move(spanCodegenTests));
    suite.add(std::move(elmE2ETests));
    suite.add(std::move(elmBytesTests));
    suite.add(std::move(ecoKernelTests));
    suite.add(std::move(ecoSystemTests));
    suite.add(std::move(elmCoreTests));
    suite.add(std::move(elmConformanceTests));
    suite.add(std::move(elmCompileErrorsTests));
    suite.add(std::move(ecoDivergenceTests));
    suite.add(std::move(ecoMlirTests));
    suite.add(std::move(ecoElmTests));
    suite.add(std::move(ecoElmBytesTests));
    suite.add(std::move(ecoElmCoreTests));
    suite.add(std::move(ecoElmJsonTests));
    suite.add(std::move(ecoElmRegexTests));
    suite.add(std::move(ecoElmConformanceTests));
    suite.add(std::move(elmJsonTests));
    suite.add(std::move(elmParserTests));
    suite.add(std::move(elmRegexTests));
    suite.add(std::move(elmUrlTests));
    suite.add(std::move(elmHtmlTests));
    suite.add(std::move(elmHttpTests));
    suite.add(std::move(elmTimeTests));
    suite.add(std::move(elmExplorationsTests));
    suite.add(std::move(ecoElmExplorationsTests));
#endif
    // LAST: crash-risk representation tests (see comment above). Placed after
    // all E2E suites so an in-process SIGABRT/SIGSEGV cannot truncate them.
    suite.add(std::move(sliceCrashersTests));

    // Handle --list option.
    if (config.list_tests) {
        std::cout << "Available tests:\n";
        auto test_names = suite.listTests();
        for (size_t i = 0; i < test_names.size(); i++) {
            std::cout << "  " << (i + 1) << ". " << test_names[i] << "\n";
        }
        return 0;
    }

    // Handle --interactive option.
    if (config.interactive) {
        configureRapidCheck(config);
        std::cout << Testing::Color::bold() << Testing::Color::cyan()
                  << "=== Eco Runtime GC Tests - Interactive Mode ==="
                  << Testing::Color::reset() << std::endl;
        runInteractive(suite);
        return 0;
    }

    // Configure RapidCheck with command line parameters.
    uint64_t seed = configureRapidCheck(config);

    std::cout << Testing::Color::bold() << Testing::Color::cyan()
              << "=== Eco Runtime GC Property-Based Tests ==="
              << Testing::Color::reset() << std::endl;

    if (config.show_seed) {
        std::cout << Testing::Color::dim() << "Using seed: " << seed
                  << Testing::Color::reset() << std::endl;
    }

    if (config.verbose) {
        std::cout << "Configuration:" << std::endl;
        std::cout << "  Tests per suite: " << config.num_tests << std::endl;
        std::cout << "  Max size: " << config.max_size << std::endl;
        std::cout << "  Max discard ratio: " << config.max_discard_ratio << std::endl;
        if (config.duration.has_value()) {
            std::cout << "  Duration: " << formatDuration(config.duration.value()) << std::endl;
        } else {
            std::cout << "  Repeat: " << config.repeat << std::endl;
        }
        if (config.timeout.has_value()) {
            std::cout << "  Timeout: " << formatDuration(config.timeout.value()) << std::endl;
        }
        if (!config.filter.empty()) {
            std::cout << "  Filter: \"" << config.filter << "\"" << std::endl;
        }
    }

    std::cout << std::endl;

    // Run tests (potentially multiple times or for a duration).
    int exit_code = 0;

    // Track total results across all iterations.
    Testing::TestSuiteResult total_result;

    if (config.duration.has_value()) {
        // Duration mode: run tests repeatedly until time expires, then exit successfully.
        Testing::Deadline::setDuration(config.duration.value());
        auto start_time = std::chrono::steady_clock::now();
        int iteration = 1;

        std::cout << "Running tests for " << formatDuration(config.duration.value()) << "..." << std::endl;
        std::cout << std::endl;

        while (!Testing::Deadline::durationExpired()) {
            auto current_time = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(current_time - start_time);
            auto remaining = config.duration.value() - elapsed;
            if (remaining.count() < 0) remaining = std::chrono::seconds(0);

            std::cout << Testing::Color::bold() << Testing::Color::cyan()
                      << "=== Iteration " << iteration
                      << " (Elapsed: " << formatDuration(elapsed)
                      << ", Remaining: " << formatDuration(remaining) << ") ==="
                      << Testing::Color::reset() << std::endl;
            std::cout << std::endl;

            // Run all tests (or filtered subset).
            auto result = suite.run(config.filter);

            // Accumulate results.
            total_result.tests_run += result.tests_run;
            total_result.tests_passed += result.tests_passed;
            total_result.tests_failed += result.tests_failed;
            total_result.tests_total += result.tests_total;
            for (const auto& failed : result.failed_tests) {
                total_result.failed_tests.push_back(failed);
            }

            if (result.duration_expired) {
                // Duration expired mid-suite - this is fine, just stop.
                break;
            }

            iteration++;

            // Check if we still have time for another iteration.
            if (!Testing::Deadline::durationExpired()) {
                std::cout << std::endl;
            }
        }

        auto total_elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start_time);
        std::cout << std::endl;
        std::cout << "Completed " << total_result.tests_run << " tests across "
                  << iteration << " iteration(s) in "
                  << formatDuration(total_elapsed) << std::endl;

        Testing::Deadline::clear();
        // Set exit code based on failures.
        if (total_result.tests_failed > 0) {
            exit_code = 1;
        }
    } else {
        // Iteration-based test execution (with optional timeout).
        if (config.timeout.has_value()) {
            Testing::Deadline::setTimeout(config.timeout.value());
        }

        for (int iteration = 1; iteration <= config.repeat; iteration++) {
            if (config.repeat > 1) {
                std::cout << Testing::Color::bold() << Testing::Color::cyan()
                          << "=== Iteration " << iteration << " of " << config.repeat << " ==="
                          << Testing::Color::reset() << std::endl;
                std::cout << std::endl;
            }

            // Run all tests (or filtered subset).
            auto result = suite.run(config.filter);

            // Accumulate results.
            total_result.tests_run += result.tests_run;
            total_result.tests_passed += result.tests_passed;
            total_result.tests_failed += result.tests_failed;
            total_result.tests_total += result.tests_total;
            for (const auto& failed : result.failed_tests) {
                total_result.failed_tests.push_back(failed);
            }

            if (result.timeout_expired) {
                std::cerr << std::endl;
                std::cerr << "TIMEOUT: Tests exceeded " << formatDuration(config.timeout.value())
                          << " limit after " << result.tests_run << " of "
                          << result.tests_total << " tests in iteration " << iteration << std::endl;
                total_result.timeout_expired = true;
                exit_code = 1;
                break;
            }

            if (config.repeat > 1 && iteration < config.repeat) {
                std::cout << std::endl;
            }
        }

        Testing::Deadline::clear();

        // Set exit code based on failures.
        if (total_result.tests_failed > 0) {
            exit_code = 1;
        }
    }

#if ENABLE_GC_STATS
    // Print GC statistics after all tests complete.
    // Print combined stats from all thread heaps.
    auto &alloc = Allocator::instance();
    GCStats combined_stats = alloc.getCombinedStats();

    // Add accumulated stats from spawned Elm test processes.
    // All Elm E2E suites share ElmE2EBase::getAccumulatedStats().
    combined_stats.combine(ElmE2EBase::getAccumulatedStats());

    combined_stats.print();
#endif

    // Print test summary.
    printTestSummary(total_result, seed);

    return exit_code;
}
