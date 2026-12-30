// The `test` program runs the project's native unit tests and its end-to-end (E2E) tests, the ones that compile Elm
// programs and run them. This file is its entry point: it registers the suites, reads the options and reports.
//
// The tests themselves are in the headers included below. A test runs in one of two ways:
//   - in this process, when it is a plain `Testing::TestSuite` case. A crash there ends the whole run, unless
//     the case forked a child for it.
//   - in a child process, when it belongs to an `IsolatedTestCaseSuite`, a codegen suite or an E2E suite. The child is
//     this program again, started with `--isolated-child`, and it runs one test. A crash there does not stop the
//     other tests. An E2E program that the compiler must reject is only compiled, so it has no such child.
//
// Some unit suites hold property tests, which run a check on several generated inputs. RapidCheck generates them, and
// this file passes it the seed and the sizes through the environment.
//
// A successful run does not show that every test ran. A filter that matches nothing passes. The codegen and E2E suites
// are empty on Windows, macOS leaves out the suites that run code through the JIT, and single tests may skip themselves
// on some platforms or unless an environment variable is set. `--list` prints the tests of this build.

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
#include "kernel/ExecutableHashTest.hpp"
#include "kernel/KernelExportsTest.hpp"
#include "kernel/KernelMaybeTest.hpp"
#include "kernel/RandomEffectManagerTest.hpp"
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
#include "elm-random/ElmRandomTest.hpp"
#include "elm-html/ElmHtmlTest.hpp"
#include "elm-http/ElmHttpTest.hpp"
#include "elm-time/ElmTimeTest.hpp"
#include "TestSuite.hpp"
#include "../runtime/src/allocator/BoxPolicy.hpp"

using namespace Elm;

// ============================================================================
// Test Configuration
// ============================================================================

/// The options of one run of the test program, with their defaults. `parseCommandLine` fills it in.
struct TestConfig {
    int num_tests = 5;                             ///< Generated cases per property.
    int max_size = 50;                             ///< Limit on RapidCheck's size. A generator can set its own.
    int max_discard_ratio = 10;                    ///< Most discarded cases allowed per successful case.
    std::optional<uint64_t> seed;                  ///< Empty: a seed is taken from the clock.
    bool verbose = false;                          ///< Print the main settings before the run.
    bool list_tests = false;                       ///< Print the test names and run nothing.
    bool show_seed = true;
    int repeat = 1;                                ///< Runs of the whole suite.
    std::optional<std::chrono::seconds> duration;  ///< Repeat the suite for this long. Empty: use `repeat`.
    std::optional<std::chrono::seconds> timeout;   ///< Stop and fail after this long. Empty: no limit.
    std::string filter = "";                       ///< A substring of the test names to run. Empty: all.
    bool no_shrink = false;                        ///< Not passed to RapidCheck, so it has no effect.
    std::string reproduce = "";                    ///< Not passed to RapidCheck, so it has no effect.
    bool interactive = false;
};

// ============================================================================
// Command Line Parsing and Helpers
// ============================================================================

/// Parses a whole number followed by a unit of seconds, minutes, hours or days, such as "30s" or "5m".
///
/// Returns nothing if `str` is empty, or if it has no number, no unit or an unknown unit; except for an empty `str` it
/// also prints an error to stderr. A number too large for `long long` throws `std::out_of_range`.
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

/// Formats a duration as its one or two largest units, such as "1m 5s" or "2h", dropping any smaller remainder.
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

/// Prints the options and some examples to stdout, with `program_name` as the command.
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


/// The seed of the last `configureRapidCheck` call. Nothing reads it.
static uint64_t g_test_seed = 0;

/// Returns the current clock reading in nanoseconds, to be used as a seed.
static uint64_t generateRandomSeed() {
    auto now = std::chrono::high_resolution_clock::now();
    auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
    return static_cast<uint64_t>(nanos);
}

/// Sets RapidCheck's seed, number of cases, size limit and discard ratio from `config`, and returns the seed.
///
/// The seed is `config.seed`, or one from the clock if that is empty. The settings go into the `RC_PARAMS` environment
/// variable, which RapidCheck reads and which child processes inherit.
uint64_t configureRapidCheck(const TestConfig& config) {
    std::string rc_params = "";

    uint64_t seed = config.seed.has_value() ? config.seed.value() : generateRandomSeed();
    rc_params = "seed=" + std::to_string(seed);

    rc_params += " max_success=" + std::to_string(config.num_tests);
    rc_params += " max_size=" + std::to_string(config.max_size);
    rc_params += " max_discard_ratio=" + std::to_string(config.max_discard_ratio);

#if defined(_WIN32)
    ::_putenv_s("RC_PARAMS", rc_params.c_str());
#else
    ::setenv("RC_PARAMS", rc_params.c_str(), 1);
#endif

    g_test_seed = seed;

    return seed;
}

/// Prints the counts in `result`, the names of the failed tests, and PASSED or FAILED as the last line.
///
/// The verdict depends only on the number of failed tests, so a run that ends at its time limit with no failure prints
/// PASSED. `seed` is printed, as the way to repeat the run, only when a test failed.
void printTestSummary(const Testing::TestSuiteResult& result, uint64_t seed) {
    std::cout << std::endl;
    std::cout << Testing::Color::bold() << Testing::Color::cyan() << "=== Test Summary ==="
              << Testing::Color::reset() << std::endl;
    std::cout << std::endl;

    std::cout << "Tests run:    " << result.tests_run << std::endl;
    std::cout << "Tests passed: " << Testing::Color::green() << result.tests_passed
              << Testing::Color::reset() << std::endl;
    std::cout << "Tests failed: " << Testing::Color::red() << result.tests_failed
              << Testing::Color::reset() << std::endl;

    if (!result.failed_tests.empty()) {
        std::cout << std::endl;
        std::cout << Testing::Color::red() << "Failed tests:" << Testing::Color::reset() << std::endl;
        for (const auto& failed : result.failed_tests) {
            std::cout << "  - " << failed.name << std::endl;
        }
    }

    if (result.tests_failed > 0) {
        std::cout << std::endl;
        std::cout << Testing::Color::yellow() << "To reproduce failures, run with: --seed "
                  << seed << Testing::Color::reset() << std::endl;
    }

    std::cout << std::endl;
    if (result.tests_failed == 0) {
        std::cout << "Result: " << Testing::Color::bold() << Testing::Color::green()
                  << "PASSED" << Testing::Color::reset() << std::endl;
    } else {
        std::cout << "Result: " << Testing::Color::bold() << Testing::Color::red()
                  << "FAILED" << Testing::Color::reset() << std::endl;
    }
}

/// Reads the command line into a `TestConfig`.
///
/// Ends the process instead of returning: with status 0 after `--help`, and with status 1 after a message for an
/// option that is unknown or lacks its value, a value that is not positive where one is needed, a malformed time, or
/// `--duration` combined with `--timeout` or with a `--repeat` above 1. An empty time ends it in the same way, but
/// without a message. A `--seed` that does not start with a number, or a number in `--seed` or a time that is too large
/// for its 64-bit type, throws from the standard library. Arguments that are not options are ignored.
TestConfig parseCommandLine(int argc, char* argv[]) {
    TestConfig config;

    static struct option long_options[] = {
        {"num-test-loops",     required_argument, 0, 'n'},
        {"num-tests",          required_argument, 0, 'n'},  // Alias of `num-test-loops`.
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

    if (config.repeat > 1 && config.duration.has_value()) {
        std::cerr << "Error: --repeat and --duration cannot be used together\n";
        exit(1);
    }

    if (config.duration.has_value() && config.timeout.has_value()) {
        std::cerr << "Error: --duration and --timeout cannot be used together\n";
        exit(1);
    }

    return config;
}

// ============================================================================
// Interactive Mode
// ============================================================================

/// Parses a list of choices from a menu of `max_val` items, separated by white space, into item numbers from 1.
///
/// A choice is a number, a range such as `1..5`, or `A` for every item, which also ends the parsing. The result is
/// empty if `input` is blank, or if a `Q` or a choice that is malformed or out of range comes before any `A`.
/// Characters after the digits of a number are ignored.
std::set<size_t> parseSelections(const std::string& input, size_t max_val) {
    std::set<size_t> selections;
    std::istringstream iss(input);
    std::string token;

    while (iss >> token) {
        if (token == "A" || token == "a") {
            for (size_t i = 1; i <= max_val; i++) {
                selections.insert(i);
            }
            return selections;
        }

        if (token == "Q" || token == "q") {
            return {};
        }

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

/// Prints what may be typed at the interactive prompt.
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

/// Shows the children of `suite` as a menu, runs what the user picks, and repeats until `Q` or the end of the input.
/// Returns at once if there are no children.
///
/// Picking a single `Testing::TestSuite` opens its own menu instead of running it. Isolated, codegen and E2E suites are
/// not of that type, so they are run whole. `path` is the heading; if empty, the suite's name is used.
///
/// Results are printed but not counted. A property or unit test picked directly is run without a handler, so if it
/// fails, its exception leaves this function.
void runInteractive(const Testing::TestSuite& suite, const std::string& path = "") {
    while (true) {
        std::string display_path = path.empty() ? suite.getName() : path;

        const auto& children = suite.getChildren();
        if (children.empty()) {
            std::cout << "(No tests in this suite)\n";
            return;
        }

        std::cout << "\n" << Testing::Color::bold() << Testing::Color::cyan()
                  << "=== " << display_path << " ===" << Testing::Color::reset() << "\n\n";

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

        std::cout << "Select (A=all, Q=back, ?=help): ";
        std::string input;
        if (!std::getline(std::cin, input)) {
            return;
        }

        size_t start = input.find_first_not_of(" \t");
        if (start == std::string::npos) {
            continue;
        }
        input = input.substr(start);

        if (input == "?" || input == "help") {
            printInteractiveHelp();
            continue;
        }

        if (input == "Q" || input == "q") {
            return;
        }

        auto selections = parseSelections(input, children.size());
        if (selections.empty()) {
            std::cout << "Invalid input. Type '?' for help.\n";
            continue;
        }

        if (selections.size() == 1) {
            size_t idx = *selections.begin() - 1;
            const auto& child = children[idx];
            if (auto* sub_suite = dynamic_cast<const Testing::TestSuite*>(child.get())) {
                std::string new_path = display_path + " > " + sub_suite->getName();
                runInteractive(*sub_suite, new_path);
                continue;
            }
        }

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

/// The suites that run each unit test in a child process of its own.
///
/// They are kept apart from the other suites so that a child can build these and nothing else. Building some of the E2E
/// suites has a side effect: except on Windows, it starts the HTTP test server.
///
/// A suite added here must also be added to the list in `runIsolatedChild`, or its tests fail in the child.
struct IsolatedSuites {
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> platformServices;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> sliceCrashers;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> largeBodyChurn;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> gcPressure;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> kernelIsolated;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> jitTierRun;
    std::unique_ptr<IsolatedTestRunner::IsolatedTestCaseSuite> jitProfileRun;
};

/// Builds every isolated suite and registers its cases. Runs none of them.
///
/// The parent calls this, and so does a child that runs one of these cases, which it looks up by suite and test name.
static IsolatedSuites buildIsolatedSuites() {
    IsolatedSuites s;
    // The scheduler, timers, child processes, signals, ports and program start. Many of these cases use or change
    // process-wide state, so they do not run in the parent.
    s.platformServices =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("PlatformServices");
    registerPlatformServicesTests(*s.platformServices);
    registerSpawnTests(*s.platformServices);
    registerSchedulerPidTests(*s.platformServices);
    registerHeapResetKernelStateTests(*s.platformServices);
    registerTimerServiceTests(*s.platformServices);
    registerWaitServiceTests(*s.platformServices);
    registerTaskBindingTests(*s.platformServices);
    registerPortBytesTests(*s.platformServices);
    registerPortDirectTests(*s.platformServices);
    registerProgramStartTests(*s.platformServices);
    registerSignalReserveTests(*s.platformServices);
    registerEintrAuditTests(*s.platformServices);

    // Byte slices across a collection, and the length of a byte slice as the kernels read it. A fault in either can
    // abort the process.
    s.sliceCrashers =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("SliceCrashers");
    registerSliceCrasherTests(*s.sliceCrashers);
    registerKernelExportsCrasherTests(*s.sliceCrashers);

    // Kernel cases, and some of the runtime's own, that set up the allocator, fork a child that crashes or exits, or
    // turn on the box census. The census counts the heap objects made to hold one Int, Float or Char, and cannot be
    // turned off again.
    s.kernelIsolated = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("KernelIsolated");
    registerBytesKernelTests(*s.kernelIsolated);
    registerIntArithIsolatedTests(*s.kernelIsolated);
    registerBoxCensusTests(*s.kernelIsolated);
    registerComposeTaggersTests(*s.kernelIsolated);
    registerListSortKernelTests(*s.kernelIsolated);
    registerTaskEffectManagerTests(*s.kernelIsolated);
    registerRandomEffectManagerTests(*s.kernelIsolated);
    registerKernelMaybeTests(*s.kernelIsolated);
    registerJsArrayKernelTests(*s.kernelIsolated);
    registerRegexKernelTests(*s.kernelIsolated);
    registerBrowserKernelTests(*s.kernelIsolated);
    registerDebugKernelTests(*s.kernelIsolated);
    registerUtilsCompareTests(*s.kernelIsolated);
    registerResolveConstantTests(*s.kernelIsolated);

    // A program with a heap, whose functions are redirected to their optimised versions while it runs. Each case needs
    // a JIT engine and a program run of its own.
    s.jitTierRun = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("JitTierRun");
    registerJitTierRunTests(*s.jitTierRun);

    // Profile-guided JIT cases that run a program on a heap, which must not be the heap of an earlier case.
    s.jitProfileRun = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("JitProfileRun");
    registerJitProfileRunTests(*s.jitProfileRun);

    // Large Strings and Bytes, whose contents are stored apart from their header. First, the collections that
    // allocating them triggers. A fault here can exhaust the heap and abort the process.
    s.largeBodyChurn =
        std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("LargeBodyChurn");
    s.largeBodyChurn->add(testLargeBodyChurnRunsMinors);
    // Running out of room for large young objects ends in an out-of-memory report. The cases after it are about churn
    // again, and about the `direct_alloc_minor_budget` setting.
    registerReviewBugIsolatedGuards(*s.largeBodyChurn);
    s.largeBodyChurn->add(testLargeBodyPromotedGarbageRunsMajors);
    s.largeBodyChurn->add(testLargeBodyRecoveryWithoutBudget);
    s.largeBodyChurn->add(testLargeBodyBudgetZeroIsOff);
    s.largeBodyChurn->add(testDirectAllocMinorBudgetConfig);
    // The early finish of a mark cycle that is holding back too many bytes of dead large bodies.
    s.largeBodyChurn->add(testDeferredFinishBoundsCycle);
    s.largeBodyChurn->add(testDeferredFinishDeterministic);
    s.largeBodyChurn->add(testDeferredFinishConfig);
    // The large-object space's free-space manager.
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
    // External bodies: Strings and Bytes that read memory lent by the host, in place.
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

    // Collections under sustained allocation, which a fault can end with a crash.
    s.gcPressure = std::make_unique<IsolatedTestRunner::IsolatedTestCaseSuite>("GCPressure");
    // Through the allocator's C++ interface.
    s.gcPressure->add(testNurseryChurnPromotesRootedFraction);
    s.gcPressure->add(testMajorGCTriggersAfterPromotionFloodAllocator);
    s.gcPressure->add(testOldGenGrowsTowardCapWithoutFailure);
    s.gcPressure->add(testCyclicGarbageBetweenGenerations);
    // Through the `eco_alloc_*` functions that compiled code calls.
    s.gcPressure->add(testEcoAllocChurnSurvivesManyMinorGCs);
    s.gcPressure->add(testEcoAllocClosureCapturesSurviveGC);
    s.gcPressure->add(testEcoAllocRecordWithMixedFieldsAfterGC);
    s.gcPressure->add(testEcoAllocStringChurnAndPromotion);
    s.gcPressure->add(testEcoAllocConsListLongPromotion);
    s.gcPressure->add(testEcoAllocCustomManyConstructors);
    // Mostly in the old generation.
    s.gcPressure->add(testOldGenSizeClassChurn);
    s.gcPressure->add(testLargeObjectPinnedAcrossMajorGC);
    s.gcPressure->add(testFragmentationAndCoalescingAfterRepeatedSweeps);
    s.gcPressure->add(testMajorGCInitiatedByOccupancyAndAllocFailure);
    // Mixed workloads.
    s.gcPressure->add(testRandomizedPressureWorkload);
    s.gcPressure->add(testRetentionRateSweep);
    s.gcPressure->add(testStackRootRangeUnderPressure);
    s.gcPressure->add(testSafepointPollingDrainsPressure);
    // The counters of bytes swept by allocation, which must not fall.
    s.gcPressure->add(testPanicSweepDrivesAllocationToCompletion);
    // `ensure`, which makes room for several allocations with one check, and among its cases the pause statistics.
    s.gcPressure->add(testEnsureHeadroomPostconditionAcrossAdvanceAndGC);
    s.gcPressure->add(testEnsureHeadroomEndBelowPtr);
    s.gcPressure->add(testGCPauseStatsMMU);
    s.gcPressure->add(testGCPauseStatsPercentiles);
    s.gcPressure->add(testGCPauseStatsCombine);
    s.gcPressure->add(testEnsureAtClampedBlockGCsInsteadOfAdvancing);
    s.gcPressure->add(testEnsureAfterRequestMinorRunsOneMinor);
    s.gcPressure->add(testEnsureFailSoftTinyConfigTerminates);
    s.gcPressure->add(testEnsureAbandonedTailsSurviveValidateWalk);
    // Fillers, which cover gaps between nursery survivors, and nursery accounting that counts object bytes only.
    s.gcPressure->add(testFillerSkippedBySurvivorWalk);
    s.gcPressure->add(testTriggerCountsObjectBytes);
    s.gcPressure->add(testGrowthCountsObjectBytes);
    s.gcPressure->add(testFailSoftUsesObjectBytes);
    s.gcPressure->add(testAllocEndCappedCounted);
    // The nursery reserve: survivors must leave room for the largest object below the large-object threshold.
    s.gcPressure->add(testNurseryLogJamRegion);
    s.gcPressure->add(testNurseryLogJamLegacy);
    s.gcPressure->add(testNurseryReserveRule);
    // The nursery's contiguous address range and the slices it is divided into.
    s.gcPressure->add(testNurseryExtentsAreContiguousAndMirrored);
    s.gcPressure->add(testNurseryGrowthExtendsInPlaceAndSurvivesGC);
    s.gcPressure->add(testNurserySliceReleaseRetainsCommitAcrossReacquire);
    s.gcPressure->add(testNurserySliceGeometryRebuiltOnReconfigure);
    s.gcPressure->add(testNurseryAllocEndFailSoftWhenSurvivorsPastThreshold);

    return s;
}

/// Runs the one test that the command line names, in a child process, and returns the exit status for the process.
///
/// The command line is `<self> --isolated-child <result> <kind> <args...>`. `<result>` is the file the parent reads the
/// outcome from; the last three kinds below do not use it. The kinds are:
///   - `case <suite> <test>`: a case of an isolated suite, by exact names;
///   - `codegen <path>` and `span-codegen <path>`: an MLIR fixture;
///   - `elm <test|process> <mlir> <elm> <flags>`: a compiled Elm program;
///   - `testrunner-exit <dir>`: a worker of `eco-test` that exits inside a test;
///   - `walk-floor-death`: a stack walk that must abort;
///   - `eco-run-exec <ok|fail|reserved|reserved-fail>`: a process that replaces itself with another program.
///
/// Returns 2 for an unknown kind, suite or test name, or if arguments are missing.
static int runIsolatedChild(int argc, char* argv[]) {
    if (argc < 4) {
        std::cerr << "usage: " << argv[0] << " " << eco_test::kChildFlag << " <result> <kind> <args…>\n";
        return 2;
    }
    const std::string result = argv[2];
    const std::string kind = argv[3];
    std::vector<std::string> args(argv + 3, argv + argc);   // `args[0]` is the kind.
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

/// Runs one test if started as a child with `--isolated-child`, and otherwise the suites that the options select.
///
/// The parent returns 1 if a test failed or `--timeout` stopped the run, and 0 otherwise, which includes a run that
/// matched no test. `--list` and `--interactive` ignore `--filter`. They return 0, unless in interactive mode the
/// exception of a failing test ends the process. The time limits are checked between tests, and an isolated, codegen or
/// E2E suite counts as one test there, so a run can exceed them.
int main(int argc, char* argv[]) {
#if !defined(_WIN32)
    // Many tests make a child abort on purpose, and children inherit this limit, so no core files are written. A crash
    // still shows in the child's wait status. Set `ECO_TEST_CORE_DUMPS` to keep the inherited limit when debugging.
    if (std::getenv("ECO_TEST_CORE_DUMPS") == nullptr) {
        struct rlimit noCore = {0, 0};
        ::setrlimit(RLIMIT_CORE, &noCore);
    }
    // Make stdout and stderr blocking. `O_NONBLOCK` belongs to the open file description, so another process that
    // shares the pipe may have set it for this one too. Writing a large result to a full non-blocking pipe fails
    // part-way with `EAGAIN`, and `std::cout` then drops everything until its error state is cleared.
    // `printChildResult` reports it if that still happens.
    for (int fd = 1; fd <= 2; ++fd) {
        const int fl = ::fcntl(fd, F_GETFL);
        if (fl >= 0 && (fl & O_NONBLOCK)) (void)::fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    }
#endif
#if ECO_FORBID_PRIMITIVE_BOXES
    // The unit tests and the hand-written MLIR fixtures box Int, Float and Char values on purpose, for instance to have
    // an object without children. A child that runs an Elm program must never do so.
    eco_primitive_boxes_permitted =
        !(argc >= 4 && std::string(argv[1]) == eco_test::kChildFlag && std::string(argv[3]) == "elm");
#endif
    // `_Exit` skips the static destructors, which would tear down the allocator and the runtime's singletons.
    if (argc >= 2 && std::string(argv[1]) == eco_test::kChildFlag) {
        const int rc = runIsolatedChild(argc, argv);
        std::cout.flush();
        std::fflush(nullptr);
        std::_Exit(rc);
    }
    TestConfig config = parseCommandLine(argc, argv);

    Testing::TestSuite nurseryTests("NurserySpace");
    nurseryTests.add(testMinorGCPreservesRoots);
    nurseryTests.add(testMultipleMinorGCCycles);
    nurseryTests.add(testContinuousGarbageAllocation);
    // Lists, copied with their cells kept together (hybrid depth-first) and breadth-first.
    nurseryTests.add(testListSurvivesGCWithHybridDFS);
    nurseryTests.add(testListSurvivesGCWithBFS);
    nurseryTests.add(testMultipleListsSurviveGCWithHybridDFS);
    nurseryTests.add(testMultipleListsSurviveGCWithBFS);
    nurseryTests.add(testListLocalityImprovedByHybridDFS);
    nurseryTests.add(testListSurvivesMultipleGCCyclesWithHybridDFS);
    nurseryTests.add(testListSurvivesMultipleGCCyclesWithBFS);
    nurseryTests.add(testDeepListLocalityCopying);
    // Needs the heap checks of an `ECO_HEAP_VALIDATE` build.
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
    // Size classes, reuse of freed cells, and rooted Ints that keep their values.
    oldGenTests.add(testSizeClassCorrectness);
    oldGenTests.add(testFreeListRoundTrip);
    oldGenTests.add(testMixedSizeAllocation);
    // Lazy sweeping.
    oldGenTests.add(testLazySweepPreservesLive);
    oldGenTests.add(testSweepProgressMonotonicity);
    oldGenTests.add(testAllocationDuringSweep);
    // Incremental marking.
    oldGenTests.add(testIncrementalMarkEquivalence);
    oldGenTests.add(testMarkingWithAllocation);
    // Statistics of use and fragmentation.
    oldGenTests.add(testUtilizationCalculation);
    oldGenTests.add(testLiveBytesAccuracy);
    // Compaction.
    oldGenTests.add(testEvacuationPreservesValues);
    oldGenTests.add(testForwardingPointerCorrectness);
    // Whole cycles, and heaps that are empty, all garbage or all live.
    oldGenTests.add(testMultipleCycleStability);
    oldGenTests.add(testHeaderConsistency);
    oldGenTests.add(testEmptyHeapBehavior);
    oldGenTests.add(testAllGarbageHeap);
    oldGenTests.add(testAllLiveHeap);
    // Embedded constants, which are not addresses, as roots and as fields during marking.
    oldGenTests.add(testStartMarkSkipsEmbeddedConstantRoot);
    oldGenTests.add(testStartMarkAcceptsAllEmbeddedConstantTags);
    oldGenTests.add(testMarkConsTailIsEmbeddedNil);
    oldGenTests.add(testMarkDynRecordWithEmbeddedConstants);
    oldGenTests.add(testMarkClosureCapturesEmbeddedConstant);
    // Giving memory back, and reusing the pages of large objects.
    oldGenTests.add(testCapacityShrinksAfterMajorGC);
    oldGenTests.add(testLargeBlockReuseSameAddress);
    oldGenTests.add(testEmptyPageConvertedToLarge);
    oldGenTests.add(testShrinkHysteresisGuard);
    oldGenTests.add(testShrinkHonorsFloor);
    oldGenTests.add(testUnassignedBlocksShrink);
    oldGenTests.add(testDecommitFlagPathExercised);
    oldGenTests.add(testReusedExtentTailIsReleased);
    // Reclaiming a block with no live objects, and the back-links of free lists.
    oldGenTests.add(testAllDeadBlockReclaimSkipsCells);
    oldGenTests.add(testFreeListBackLinkEncodeRoundTrip);
    oldGenTests.add(testFreeListBackLinksConsistentAfterChurn);
    // Block metadata: arrays that never move, stable block numbers, and heaps of several terabytes.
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
    // The debug census that looks for writes into objects that may no longer change.
    oldGenTests.add(testP1CensusModeParsing);
    oldGenTests.add(testP1OldGenCatchesWriteAfterPromotion);
    oldGenTests.add(testP1OldGenNoFalsePositiveAcrossMajors);
    oldGenTests.add(testP1OldGenPruneDropsDead);
    oldGenTests.add(testP1OldGenCompactionInvalidates);
    oldGenTests.add(testP1WriteSiteFreshIsLegal);
    oldGenTests.add(testP1WriteSiteAgedCaught);
    oldGenTests.add(testP1WriteSiteBuilderExempt);
    oldGenTests.add(testP1ChunkChainSurvivesMidConstructionGC);
    // Where large objects that hold pointers are placed, in the nursery or in the young large-object space. The
    // placement benchmark at the end does nothing unless `ECO_E1_BENCH` starts with `1`.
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
    // Mark cycles spread over several minor collections.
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
    // Marking on several threads.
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
    // Minor collections on several threads.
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
    // The region nursery, and tenure jobs, which copy survivors to the old generation.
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
    // Survivors that must reach a given age before they are tenured.
    oldGenTests.add(testAgeOracleLegacy);
    oldGenTests.add(testAgeLifetime);
    oldGenTests.add(testAgeNoNepotismAndZap);
    oldGenTests.add(testAgeHealThroughMark);
    oldGenTests.add(testAgeYoungLarge);
    oldGenTests.add(testAgeModesAgree);
    oldGenTests.add(testAgeLateHelpParallel);
    oldGenTests.add(testAgeNegativeControls);
    // Marking on several threads again: runs with one part of the protocol disabled.
    oldGenTests.add(testParMarkNegativeSkipMergeWorker1);
    oldGenTests.add(testParMarkNegativePlainBits);
    oldGenTests.add(testParMarkNegativeStealWithoutTicket);
    // Marking on background threads while the program runs. The scale benchmark at the end does nothing unless
    // `ECO_CONC_SCALE_BENCH` is set.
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
    // When a mark cycle starts.
    oldGenTests.add(testPromoRateEwmaDeterministic);
    oldGenTests.add(testOldAllocTotalMonotone);
    oldGenTests.add(testHeadroomTriggerThreshold);
    oldGenTests.add(testHeadroomFiresBeforePressure);
    oldGenTests.add(testPacedLiveBudgetFiresEarlierByHorizon);
    oldGenTests.add(testGarbageBackstop);
    oldGenTests.add(testPacingIgnoresMarkProgress);
    // The helper thread pool, and the page work it does: populating and releasing memory.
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
    // Allocation straight from the mark bitmap.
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
    // Lazy sweeping driven by allocation, and what may happen before it is finished.
    oldGenTests.add(testLazySweepDrivenFromAllocation);
    oldGenTests.add(testShrinkUsesMarkLiveBytes);
    oldGenTests.add(testCompactionBlockedDuringSweep);
    oldGenTests.add(testPageIndexBlockLookup);
    // Sweeping before the heap is grown.
    oldGenTests.add(testSweepBeforeGrow);
    oldGenTests.add(testPerAllocSweepCap);
    oldGenTests.add(testPendingBlocksCounterTracksFullySwept);
    oldGenTests.add(testMidCycleBlockReleaseDecrementsCounter);
    // How much sweeping one allocation does.
    oldGenTests.add(testSweepBudgetMonotonicByPressure);
    oldGenTests.add(testSweepBudgetUnsweptRatioBoost);
    oldGenTests.add(testSweepBudgetMinimumIsSweepWorkBudget);
    oldGenTests.add(testSweepBudgetClampedToHardCap);
    // The budget within which small objects take fresh pages before larger free cells are split.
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

    // `getObjectSize`, which gives the footprint of a heap object.
    Testing::TestSuite allocatorCommonTests("AllocatorCommon");
    // Objects of a fixed size.
    allocatorCommonTests.add(testGetObjectSizeInt);
    allocatorCommonTests.add(testGetObjectSizeFloat);
    allocatorCommonTests.add(testGetObjectSizeChar);
    allocatorCommonTests.add(testGetObjectSizeTuple2);
    allocatorCommonTests.add(testGetObjectSizeTuple3);
    allocatorCommonTests.add(testGetObjectSizeCons);
    allocatorCommonTests.add(testGetObjectSizeProcess);
    allocatorCommonTests.add(testGetObjectSizeTask);
    allocatorCommonTests.add(testGetObjectSizeForward);
    // Objects whose size depends on `header.size`.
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
    // Closures.
    allocatorCommonTests.add(testGetObjectSizeClosure);
    allocatorCommonTests.add(testGetObjectSizeClosureEdgeCases);
    // Generated tags, a tag that no object has, and the sizes for several tags in one test.
    allocatorCommonTests.add(testGetObjectSizeAlwaysAligned);
    allocatorCommonTests.add(testGetObjectSizeUnknownTag);
    allocatorCommonTests.add(testGetObjectSizeAllTagsExhaustive);

    Testing::TestSuite heapHelpersTests("HeapHelpers");
    registerHeapHelpersTests(heapHelpersTests);

    Testing::TestSuite utf8Tests("Utf8");
    registerUtf8Tests(utf8Tests);

    Testing::TestSuite utf8StringTests("Utf8String");
    registerUtf8StringTests(utf8StringTests);

    Testing::TestSuite stringOpsTests("StringOps");
    registerStringOpsTests(stringOpsTests);

    // Regression tests for two collector faults: a String slice that read its source from a stale address, and a large
    // String that lost its body after it was promoted.
    Testing::TestSuite gcSafetyReproTests("GcSafetyRepro");
    registerGcSafetyReproTests(gcSafetyReproTests);

    // Heap words that carry a constructor tag, across collections.
    Testing::TestSuite taggedWordGcTests("TaggedWordGc");
    registerTaggedWordGcTests(taggedWordGcTests);

    // Objects with a slot for a cached hash, and `Hashed` views of them, across collections.
    Testing::TestSuite hashSlotViewTests("HashSlotView");
    registerHashSlotViewTests(hashSlotViewTests);

    // A regression test: `HeapConfig::validate` must refuse an `alloc_buffer_size` that is not a multiple of the page
    // size.
    Testing::TestSuite reviewBugGuards("ReviewBugGuards");
    registerReviewBugGuards(reviewBugGuards);

    // The JIT's symbol table lists the runtime functions that lowering can declare.
    Testing::TestSuite runtimeSymbolMapTests("RuntimeSymbolMap");
    registerRuntimeSymbolMapTests(runtimeSymbolMapTests);

    // The lazy JIT, which compiles a unit of functions when one of them is first called.
    Testing::TestSuite ecoSplitUnitModuleTests("EcoSplitUnitModule");
    registerEcoSplitUnitModuleTests(ecoSplitUnitModuleTests);
    Testing::TestSuite jitObjectsTests("JitObjects");
    registerJitObjectsTests(jitObjectsTests);
    Testing::TestSuite unitSchedulerTests("UnitScheduler");
    registerUnitSchedulerTests(unitSchedulerTests);
    Testing::TestSuite jitStartupTests("JitStartup");
    registerJitStartupTests(jitStartupTests);
    Testing::TestSuite jitPartsTests("JitParts");
    registerJitPartsTests(jitPartsTests);
    Testing::TestSuite jitStubTests("JitStub");
    registerJitStubTests(jitStubTests);
    Testing::TestSuite jitLazyTests("JitLazy");
    registerJitLazyTests(jitLazyTests);
    // Tier-1 objects, the optimised versions of units that run often.
    Testing::TestSuite jitHotUnitsTests("JitHot");
    registerJitHotUnitsTests(jitHotUnitsTests);
    // Speculative lowering, which compiles units before they are called, and the hook that the runtime calls before it
    // exits.
    Testing::TestSuite beforeExitHookTests("BeforeExitHook");
    registerBeforeExitHookTests(beforeExitHookTests);
    Testing::TestSuite jitSpeculationTests("JitSpec");
    registerJitSpeculationTests(jitSpeculationTests);
    Testing::TestSuite jitObjectEventsTests("JitObjectEvents");
    registerJitObjectEventsTests(jitObjectEventsTests);
    // `eco-run`'s crash reports and code map.
    Testing::TestSuite jitToolingTests("JitTooling");
    registerJitToolingTests(jitToolingTests);
    // The optimisation level and tiering that an `eco-run` command line selects.
    Testing::TestSuite jitRunLevelTests("JitRunLevel");
    registerJitRunLevelTests(jitRunLevelTests);
    Testing::TestSuite jitLinkTests("JitLink");
    registerJitLinkTests(jitLinkTests);
    // Tiering: replacing a unit's code while the program runs, and deciding which units to replace.
    Testing::TestSuite jitTierTests("JitTier");
    registerJitTierTests(jitTierTests);
    registerJitTierUpTests(jitTierTests);
    registerJitTierTestEnvTests(jitTierTests);
    registerJitCountTests(jitTierTests);
    registerJitProfileTests(jitTierTests);
    registerJitSwapTests(jitTierTests);
    // Tier-1 objects in the cache kept between runs.
    Testing::TestSuite jitTierCacheTests("JitTierCache");
    registerJitTierCacheTests(jitTierCacheTests);
    // Profiles kept between runs.
    Testing::TestSuite jitRunProfTests("JitRunProf");
    registerJitRunProfTests(jitRunProfTests);
    // Finding the units that run often by sampling.
    Testing::TestSuite jitTieringTests("JitTiering");
    registerJitTieringTests(jitTieringTests);
    // Thread-local variables read inline by JIT code.
    Testing::TestSuite tlsOffsetsTests("TlsOffsets");
    registerTlsOffsetsTests(tlsOffsetsTests);
    Testing::TestSuite tlsRelocRewriteTests("TlsRelocRewrite");
    registerTlsRelocRewriteTests(tlsRelocRewriteTests);
    Testing::TestSuite tlsJitLinkTests("TlsJitLink");
    registerTlsJitLinkTests(tlsJitLinkTests);

    // The tables that map a character to its upper or lower case.
    Testing::TestSuite caseMapTests("CaseMap");
    registerCaseMapTests(caseMapTests);

    // Equality and order of Strings across their different heap forms.
    Testing::TestSuite stringFormsCompareTests("StringFormsCompare");
    registerStringFormsCompareTests(stringFormsCompareTests);

    // Searching a String that is still a tree of pieces.
    Testing::TestSuite stringRopeSearchTests("StringRopeSearch");
    registerStringRopeSearchTests(stringRopeSearchTests);

    Testing::TestSuite listOpsTests("ListOps");
    registerListOpsTests(listOpsTests);

    // Lists stored partly as chunks of several elements.
    Testing::TestSuite chunkedListTests("ChunkedList");
    registerChunkedListTests(chunkedListTests);

    Testing::TestSuite bytesOpsTests("BytesOps");
    registerBytesOpsTests(bytesOpsTests);

    // The hash cached in a String, and computing it from the hashes of its pieces.
    Testing::TestSuite stringHashSlotTests("StringHashSlot");
    registerStringHashSlotTests(stringHashSlotTests);
    Testing::TestSuite stringHashComposeTests("StringHashCompose");
    registerStringHashComposeTests(stringHashComposeTests);

    // `Hash.Hashed` of `eco/system`, and the hash of a value.
    Testing::TestSuite hashedValueTests("HashedValue");
    registerHashedValueTests(hashedValueTests);

    // The Tensor heap object, and its hash.
    Testing::TestSuite tensorObjectTests("TensorObject");
    registerTensorObjectTests(tensorObjectTests);

    // The vector and matrix kernel of `elm-explorations/linear-algebra`.
    Testing::TestSuite mjsKernelTests("MJSKernel");
    registerMJSKernelTests(mjsKernelTests);

    // The kernel of `elm-explorations/test` that turns an Html value into Json.
    Testing::TestSuite htmlAsJsonKernelTests("HtmlAsJsonKernel");
    registerHtmlAsJsonKernelTests(htmlAsJsonKernelTests);

    // The kernel of the `eco-test` worker, which reports results to its supervisor.
    Testing::TestSuite testRunnerKernelTests("TestRunnerKernel");
    registerTestRunnerKernelTests(testRunnerKernelTests);

    // The kernel of `elm-explorations/markdown`: parsing, and copying the result into the heap.
    Testing::TestSuite markdownTreeTests("MarkdownTree");
    registerMarkdownTreeTests(markdownTreeTests);

    // The Tensor operations of `eco/experimental`.
    Testing::TestSuite tensorOpsTests("TensorOps");
    registerTensorOpsTests(tensorOpsTests);

    // The buffers in which kernels keep a growing number of rooted values.
    Testing::TestSuite rootedSlotsTests("RootedSlots");
    registerRootedSlotsTests(rootedSlotsTests);

    // Reading and building values through a description of their type, and `Dynamic` values.
    Testing::TestSuite typeGraphTests("TypeGraph");
    registerTypeGraphTests(typeGraphTests);
    // Registering the type descriptions that compiled code supplies.
    registerTypeDescTests(typeGraphTests);

    // Values copied out of the Elm heap and back.
    Testing::TestSuite snapshotTests("Snapshot");
    registerSnapshotTests(snapshotTests);

    // Walking the stack from a captured context, and by the frame records of functions that stand in for JIT code.
    Testing::TestSuite stackUnwindTests("StackUnwind");
    registerStackUnwindTests(stackUnwindTests);
    registerStackUnwindFpTests(stackUnwindTests);
    Testing::TestSuite stackWalkCheckTests("StackWalkCheck");
    registerStackWalkCheckTests(stackWalkCheckTests);

    // The table that gives the roots at each return address.
    Testing::TestSuite stackMapTests("StackMap");
    registerStackMapTests(stackMapTests);

    // How `eco run` finds `eco-run` and replaces itself with it.
    Testing::TestSuite ecoRunLaunchTests("EcoRunLaunch");
    registerEcoRunLaunchTests(ecoRunLaunchTests);

    // Functions with a GC point must keep a frame pointer, or code generation fails.
    Testing::TestSuite statepointFramePointerTests("StatepointFramePointer");
    registerStatepointFramePointerTests(statepointFramePointerTests);

    // The embedding API: reading a value, then building one, then the C++ layer over both. The JSON driver between them
    // is test support, used by the E2E harness.
    Testing::TestSuite ecoValueTests("EcoValue");
    registerEcoValueTests(ecoValueTests);

    Testing::TestSuite ecoBuilderTests("EcoBuilder");
    registerEcoBuilderTests(ecoBuilderTests);

    Testing::TestSuite ecoJsonDriverTests("EcoJsonDriver");
    registerEcoJsonDriverTests(ecoJsonDriverTests);

    Testing::TestSuite ecoCppTests("EcoCpp");
    registerEcoCppTests(ecoCppTests);

    // The C functions of the runtime that compiled code calls.
    Testing::TestSuite runtimeExportsTests("RuntimeExports");
    registerRuntimeExportsTests(runtimeExportsTests);

    // Applying closures, and objects with too many fields for the kinds to fit in their header.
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

    Testing::TestSuite ecoApplyClosureTypedTests("EcoApplyClosureTyped");
    registerEcoApplyClosureTypedTests(ecoApplyClosureTypedTests);

    // Applying a closure to more arguments than it takes, with a collection between the calls.
    Testing::TestSuite ecoApplyClosureEvalChainTests("EcoApplyClosureEvalChain");
    registerEcoApplyClosureEvalChainTests(ecoApplyClosureEvalChainTests);

    // Byte and String slices: the cases that report a fault by failing. Those that may abort are in `SliceCrashers`.
    Testing::TestSuite sliceReprTests("SliceRepresentation");
    registerSliceRepresentationTests(sliceReprTests);

    // Reserving address space below a limit, which the heap needs because a heap word has 43 address bits.
    Testing::TestSuite addressReservationTests("AddressSpaceReservation");
    addressReservationTests.add(testReserveBelowFitsUnderLimit);
    addressReservationTests.add(testReserveBelowCommitRoundTrip);
    addressReservationTests.add(testReserveBelowRejectsOversize);
    addressReservationTests.add(testReserveBelowHonoursSmallLimit);

    // The bit layout of heap words and object headers.
    Testing::TestSuite hpointerLayoutTests("HPointerLayout");
    hpointerLayoutTests.add(testHPointerGoldenWords);
    hpointerLayoutTests.add(testHPointerConstantPredicates);
    hpointerLayoutTests.add(testHPointerNullConsWords);
    hpointerLayoutTests.add(testHPointerPointerRoundTrip);
    hpointerLayoutTests.add(testHPointerForwardPtrRoundTrip);
    hpointerLayoutTests.add(testHPointerBitsRoundTrip);
    hpointerLayoutTests.add(testHeaderWordComposition);
    hpointerLayoutTests.add(testEvaluatorDescOffsets);

    // Regression tests for garbage collector faults, most of them in its concurrent and parallel code. `CR-NNN` in a
    // name identifies the fault. A test marked `[won't-fix ...]` records behaviour that is accepted because only tests
    // and benchmarks opt in to it: it passes while the behaviour is still there, and fails when it is gone. The tests
    // that fork check nothing on Windows.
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

    // The harness of the codegen suites, given input that it must reject.
    Testing::TestSuite codegenHarnessSelfTests("CodegenHarnessSelfTest");
#if !defined(_WIN32)
    CodegenHarnessSelfTest::registerCodegenHarnessSelfTests(codegenHarnessSelfTests);
#endif

    // The C interface of the kernels.
    Testing::TestSuite kernelExportsTests("KernelExports");
    registerKernelExportsTests(kernelExportsTests);

    // The string that names the running executable's build, and the hash of a file.
    Testing::TestSuite executableHashTests("ExecutableHash");
    registerExecutableHashTests(executableHashTests);

    // Appending every form of String and List, and comparing the empty String constant with a String object of length
    // 0.
    Testing::TestSuite utilsAppendEqualityTests("UtilsAppendEquality");
    registerUtilsAppendEqualityTests(utilsAppendEqualityTests);

    // The kernel of `elm/virtual-dom`, on which `elm/html` is built.
    Testing::TestSuite virtualDomKernelTests("VirtualDomKernel");
    registerVirtualDomKernelTests(virtualDomKernelTests);

    // The kernels of `elm/json`.
    Testing::TestSuite jsonKernelTests("JsonKernel");
    registerJsonKernelTests(jsonKernelTests);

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

    // MLIR fixtures. Most say in their comments how to run `ecoc` on them, often through the JIT, and what the output
    // must contain.
    //
    // The two suites are empty on Windows. There, resolving an object allocated by `eco_alloc_custom` has failed with
    // an address past the end of the heap, while closures, Ints and Strings worked. The cause is not known. A
    // difference in how the Windows calling convention returns an `HPtr` is one suspect.
#if defined(_WIN32)
    // The path does not exist, so no test is found.
    auto codegenTests = std::make_unique<CodegenIsolatedTest::CodegenParallelTestSuite>(
        "win-skipped-codegen/");
    auto spanCodegenTests = std::make_unique<SpanCodegenTest::SpanCodegenParallelTestSuite>(
        "win-skipped-span-codegen/");
#else
    auto codegenTests = CodegenIsolatedTest::buildCodegenTestSuite();

    // Fixtures for the operations of the `eco.span` dialect group.
    auto spanCodegenTests = SpanCodegenTest::buildSpanCodegenTestSuite();
#endif

    // The E2E suites, which are empty on Windows. Each compiles the Elm programs of one directory and runs them through
    // the JIT, apart from those that must be rejected or that a directive skips.
    auto elmE2ETests = ElmTest::buildElmTestSuite();

    auto elmBytesTests = ElmBytesTest::buildElmBytesTestSuite();

    // Programs that import `eco/kernel` directly, compiled against the copy in this repository.
    auto ecoKernelTests = EcoKernelTest::buildEcoKernelTestSuite();

    // Programs over `eco/system`, compiled against the copy in this repository. Their checks see everything the process
    // writes, and their exit status is checked.
    auto ecoSystemTests = EcoSystemTest::buildEcoSystemTestSuite();

    // Programs over the Elm packages. The compile-error programs must be rejected, so none of them runs.
    auto elmCoreTests = ElmCoreTest::buildElmCoreTestSuite();
    auto elmConformanceTests = ElmConformanceTest::buildElmConformanceTestSuite();
    auto elmCompileErrorsTests = ElmCompileErrorsTest::buildElmCompileErrorsTestSuite();
    auto ecoDivergenceTests = EcoDivergenceTest::buildEcoDivergenceTestSuite();
    // Programs over the elm-explorations packages: those that also run under the original Elm compiler, then those that
    // need eco's own packages.
    auto elmExplorationsTests = ElmExplorationsTest::buildElmExplorationsTestSuite();
    auto ecoElmExplorationsTests = EcoElmExplorationsTest::buildEcoElmExplorationsTestSuite();
    // Programs written to test eco itself.
    auto ecoMlirTests = EcoMlirTest::buildEcoMlirTestSuite();
    auto ecoElmTests = EcoElmTest::buildEcoElmTestSuite();
    auto ecoElmBytesTests = EcoElmBytesTest::buildEcoElmBytesTestSuite();
    auto ecoElmCoreTests = EcoElmCoreTest::buildEcoElmCoreTestSuite();
    auto ecoElmJsonTests = EcoElmJsonTest::buildEcoElmJsonTestSuite();
    auto ecoElmRegexTests = EcoElmRegexTest::buildEcoElmRegexTestSuite();
    auto ecoElmConformanceTests = EcoElmConformanceTest::buildEcoElmConformanceTestSuite();
    // Programs over more of the Elm packages.
    auto elmJsonTests = ElmJsonTest::buildElmJsonTestSuite();
    auto elmParserTests = ElmParserTest::buildElmParserTestSuite();
    auto elmRegexTests = ElmRegexTest::buildElmRegexTestSuite();
    auto elmUrlTests = ElmUrlTest::buildElmUrlTestSuite();
    auto elmRandomTests = ElmRandomTest::buildElmRandomTestSuite();
    auto elmHtmlTests = ElmHtmlTest::buildElmHtmlTestSuite();
    auto elmHttpTests = ElmHttpTest::buildElmHttpTestSuite();
    auto elmTimeTests = ElmTimeTest::buildElmTimeTestSuite();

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
    // TEMP(mac-jit-sigbus): the JIT suites are left out on macOS, because on arm64 the library-call test of
    // `RuntimeSymbolMap` dies with SIGBUS. Remove this guard once that is fixed.
    std::cerr << "JIT suites (RuntimeSymbolMap .. TlsJitLink): skipped on macOS, TEMP(mac-jit-sigbus)\n";
#else
    suite.add(std::move(runtimeSymbolMapTests));
    suite.add(std::move(ecoSplitUnitModuleTests));
    suite.add(std::move(jitObjectsTests));
    suite.add(std::move(unitSchedulerTests));
    suite.add(std::move(jitStartupTests));
    suite.add(std::move(jitPartsTests));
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
    suite.add(std::move(executableHashTests));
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
    // TEMP(mac-jit-sigbus): the suites that run programs through the JIT are left out on macOS for the reason given
    // above, and because on arm64 linking the data unit fails with "Symbols not found": the symbol names get their
    // underscore prefix twice. The compile-error suite runs no program, so it stays. Remove this guard with the one
    // above.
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
    suite.add(std::move(elmRandomTests));
    suite.add(std::move(elmHtmlTests));
    suite.add(std::move(elmHttpTests));
    suite.add(std::move(elmTimeTests));
    suite.add(std::move(elmExplorationsTests));
    suite.add(std::move(ecoElmExplorationsTests));
#endif
    // Added last, so these cases run after everything else.
    suite.add(std::move(sliceCrashersTests));

    if (config.list_tests) {
        std::cout << "Available tests:\n";
        auto test_names = suite.listTests();
        for (size_t i = 0; i < test_names.size(); i++) {
            std::cout << "  " << (i + 1) << ". " << test_names[i] << "\n";
        }
        return 0;
    }

    if (config.interactive) {
        configureRapidCheck(config);
        std::cout << Testing::Color::bold() << Testing::Color::cyan()
                  << "=== Eco Runtime GC Tests - Interactive Mode ==="
                  << Testing::Color::reset() << std::endl;
        runInteractive(suite);
        return 0;
    }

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

    int exit_code = 0;

    Testing::TestSuiteResult total_result;

    if (config.duration.has_value()) {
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

            auto result = suite.run(config.filter);

            total_result.tests_run += result.tests_run;
            total_result.tests_passed += result.tests_passed;
            total_result.tests_failed += result.tests_failed;
            total_result.tests_total += result.tests_total;
            for (const auto& failed : result.failed_tests) {
                total_result.failed_tests.push_back(failed);
            }

            if (result.duration_expired) {
                // The time ran out part-way through the suite, which is not a failure.
                break;
            }

            iteration++;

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
        if (total_result.tests_failed > 0) {
            exit_code = 1;
        }
    } else {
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

            auto result = suite.run(config.filter);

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

        if (total_result.tests_failed > 0) {
            exit_code = 1;
        }
    }

#if ENABLE_GC_STATS
    // The statistics cover this process and the E2E children that ended by themselves with a complete report. Those of
    // the isolated and codegen children are not collected.
    auto &alloc = Allocator::instance();
    GCStats combined_stats = alloc.getCombinedStats();

    combined_stats.combine(ElmE2EBase::getAccumulatedStats());

    combined_stats.print();
#endif

    printTestSummary(total_result, seed);

    return exit_code;
}
