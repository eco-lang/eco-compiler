//===- Cli.cpp - eco-test's command line ------------------------------------===//
//
// A hand-written parser in the manner of clap, the argument parser elm-test-rs uses. A long option takes its value
// from the next argument, whatever that looks like, or after `=`. `-v` may be repeated, also as `-vvv`. `--` ends
// the options.
//
// Parsing takes two passes. The first splits the line into options and positional arguments, for which the option
// table is enough. The second checks each option's value, and that the option belongs to the subcommand. It has to
// wait for the whole line, because an option may be written before the subcommand it is checked against.
//
//===----------------------------------------------------------------------===//

#include "Cli.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

// `ECO_TEST_ISATTY` tells whether a file descriptor is a terminal, and `ECO_TEST_FILENO` gives the descriptor of a
// `FILE*`. They are macros because the functions have other names on Windows.
#if defined(_WIN32)
#include <io.h>
#define ECO_TEST_ISATTY _isatty
#define ECO_TEST_FILENO _fileno
#else
#include <unistd.h>
#define ECO_TEST_ISATTY isatty
#define ECO_TEST_FILENO fileno
#endif

#ifndef ECO_TEST_VERSION
/// The version to report. This value is for a build that does not define one.
#define ECO_TEST_VERSION "0.0.0"
#endif

namespace Elm::EcoTest {

namespace {

// ========== Option table ==========

// Sets of subcommands, one bit for each, saying where an option is valid.
constexpr unsigned kRun = 1u << 0;      ///< The set of `run` alone.
constexpr unsigned kInit = 1u << 1;     ///< The set of `init` alone.
constexpr unsigned kMake = 1u << 2;     ///< The set of `make` alone.
constexpr unsigned kInstall = 1u << 3;  ///< The set of `install` alone.
constexpr unsigned kAll = kRun | kInit | kMake | kInstall;  ///< Every subcommand.
constexpr unsigned kBuild = kRun | kMake;                   ///< The subcommands that build the tests.

/// The syntax of one long option.
struct OptionSpec {
    const char* name;       ///< Without the leading `--`. A string literal.
    bool takesValue;
    unsigned validFor;      ///< A set of subcommands, such as `kBuild`.
    bool repeatable;        ///< Whether giving it twice is allowed.
    const char* valueName;  ///< What messages call the value. A string literal, or null if it takes none.
};

/// Every long option that is recognised, `--deno` included, although it is not supported. The short options `-v`, `-h`
/// and `-V` are not here.
const OptionSpec kOptions[] = {
    {"project", true, kAll, false, "path"},
    {"elm-home", true, kAll, false, "path"},
    {"compiler", true, kAll, false, "compiler"},
    {"offline", false, kAll, false, nullptr},
    {"local-package", true, kAll, true, "author/project=path"},
    {"help", false, kAll, true, nullptr},
    {"version", false, kAll, true, nullptr},
    {"watch", false, kBuild, false, nullptr},
    {"dependencies", true, kBuild, false, "strategy"},
    {"report", true, kBuild, false, "report"},
    {"output", true, kBuild, false, "output_path"},
    {"target", true, kBuild, false, "target"},
    {"seed", true, kRun, false, "seed"},
    {"fuzz", true, kRun, false, "N"},
    {"workers", true, kRun, false, "N"},
    {"filter", true, kRun, false, "string"},
    {"deno", false, kRun, false, nullptr},
    {"record-all", false, kRun, false, nullptr},
    {"only-id", true, kRun, true, "ids"},
    {"timeout", true, kRun, false, "seconds"},
    {"results-dir", true, kRun, false, "dir"},
    {"keep-results", false, kRun, false, nullptr},
};

/// Returns the entry of `kOptions` for `name`, given without `--`, or null if there is none. The entry lasts as long as
/// the program.
const OptionSpec* findOption(const std::string& name) {
    for (const OptionSpec& spec : kOptions) {
        if (name == spec.name) {
            return &spec;
        }
    }
    return nullptr;
}

/// Returns the set that holds only `subcommand`.
unsigned bitOf(Subcommand subcommand) {
    switch (subcommand) {
        case Subcommand::Run:
            return kRun;
        case Subcommand::Init:
            return kInit;
        case Subcommand::Make:
            return kMake;
        case Subcommand::Install:
            return kInstall;
    }
    return kRun;
}

/// Returns the word that selects `subcommand` on the command line, as a string literal.
const char* nameOf(Subcommand subcommand) {
    switch (subcommand) {
        case Subcommand::Run:
            return "run";
        case Subcommand::Init:
            return "init";
        case Subcommand::Make:
            return "make";
        case Subcommand::Install:
            return "install";
    }
    return "run";
}

/// Returns the line that shows the form of a `subcommand` command line, for help and error texts.
std::string usageLine(Subcommand subcommand) {
    switch (subcommand) {
        case Subcommand::Run:
            return "eco-test [OPTIONS] [PATH or GLOB]... [SUBCOMMAND]";
        case Subcommand::Init:
            return "eco-test init [OPTIONS]";
        case Subcommand::Make:
            return "eco-test make [OPTIONS] [PATH or GLOB]...";
        case Subcommand::Install:
            return "eco-test install [OPTIONS] [PACKAGE]...";
    }
    return "";
}

/// Builds the outcome of a command line that is wrong as `message` says, with exit code 1. The text for stderr adds the
/// usage line of `subcommand`.
CliOutcome usageError(const std::string& message, Subcommand subcommand) {
    CliOutcome outcome;
    outcome.proceed = false;
    outcome.exitCode = 1;
    outcome.err = "error: " + message + "\n\nUSAGE:\n    " + usageLine(subcommand) +
                  "\n\nFor more information try --help\n";
    return outcome;
}

/// Reads `text` as a decimal number into `out`. Returns false, leaving `out` as it was, if `text` is empty, has more
/// than 20 characters, holds anything but digits, or is above `max`. `max` must be at least 9.
bool parseUnsigned(const std::string& text, uint64_t max, uint64_t& out) {
    if (text.empty() || text.size() > 20) {
        return false;
    }
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (max - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

/// Returns whether `text` has the form `author/project=path`, with no part empty and one `/` before the `=`.
bool validLocalPackage(const std::string& text) {
    const size_t eq = text.find('=');
    if (eq == std::string::npos || eq + 1 >= text.size()) {
        return false;
    }
    const std::string name = text.substr(0, eq);
    const size_t slash = name.find('/');
    return slash != std::string::npos && slash > 0 && slash + 1 < name.size() &&
           name.find('/', slash + 1) == std::string::npos;
}

/// Returns `word` if it names a subcommand, and nothing otherwise. `help` and `completions` count, although
/// `Subcommand` has no value for them.
std::optional<std::string> subcommandWord(const std::string& word) {
    static const char* const kWords[] = {"run", "init", "make", "install", "help", "completions"};
    for (const char* candidate : kWords) {
        if (word == candidate) {
            return std::string(candidate);
        }
    }
    return std::nullopt;
}

} // namespace

// ========== Environment ==========

CliEnvironment CliEnvironment::current() {
    CliEnvironment env;
    env.getenv = [](const std::string& name) -> std::optional<std::string> {
        const char* value = std::getenv(name.c_str());
        if (value == nullptr) {
            return std::nullopt;
        }
        return std::string(value);
    };
    env.stdoutIsTerminal = ECO_TEST_ISATTY(ECO_TEST_FILENO(stdout)) != 0;
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    env.defaultSeed = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
    env.hardwareThreads = std::thread::hardware_concurrency();
    return env;
}

bool consoleColor(const CliEnvironment& env) {
    const std::optional<std::string> force = env.getenv("CLICOLOR_FORCE");
    if (force && *force != "0") {
        return true;
    }
    if (env.getenv("NO_COLOR")) {
        return false;
    }
    if (!env.stdoutIsTerminal) {
        return false;
    }
    const std::optional<std::string> clicolor = env.getenv("CLICOLOR");
    return !(clicolor && *clicolor == "0");
}

// ========== Values ==========

void normalizeRanges(std::vector<std::pair<uint64_t, uint64_t>>& ranges) {
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<uint64_t, uint64_t>> merged;
    for (const auto& range : ranges) {
        if (range.first >= range.second) {
            continue;
        }
        if (!merged.empty() && range.first <= merged.back().second) {
            merged.back().second = std::max(merged.back().second, range.second);
        } else {
            merged.push_back(range);
        }
    }
    ranges = std::move(merged);
}

bool parseOnlyIds(const std::string& text, std::vector<std::pair<uint64_t, uint64_t>>& out, std::string& error) {
    size_t start = 0;
    while (start <= text.size()) {
        size_t comma = text.find(',', start);
        if (comma == std::string::npos) {
            comma = text.size();
        }
        const std::string item = text.substr(start, comma - start);
        const size_t dash = item.find('-');
        uint64_t first = 0;
        uint64_t last = 0;
        // One below the largest number, so that the end of the half-open range, one past the id, still fits.
        const uint64_t maxId = UINT64_MAX - 1;
        if (dash == std::string::npos) {
            if (!parseUnsigned(item, maxId, first)) {
                error = "'" + item + "' is not a test id";
                return false;
            }
            last = first;
        } else {
            const std::string a = item.substr(0, dash);
            const std::string b = item.substr(dash + 1);
            if (!parseUnsigned(a, maxId, first) || !parseUnsigned(b, maxId, last)) {
                error = "'" + item + "' is not a range of test ids (a-b)";
                return false;
            }
            if (first > last) {
                error = "the range '" + item + "' ends before it starts";
                return false;
            }
        }
        out.emplace_back(first, last + 1);
        start = comma + 1;
    }
    normalizeRanges(out);
    return true;
}

std::string versionString() {
    return ECO_TEST_VERSION;
}

// ========== Help ==========

std::string helpText(Subcommand subcommand) {
    const std::string global =
        "        --project <path>       Path to the root directory of the project [default: .]\n"
        "        --compiler <path>      The eco executable [default: $ECO, else eco next to eco-test, else eco on "
        "PATH]\n"
        "        --elm-home <path>      Use a custom directory for eco's package cache (passed to eco as ECO_HOME)\n"
        "        --offline              No network call made by eco-test (eco's solver uses its registry cache)\n"
        "        --local-package <author/project=path>\n"
        "                               Resolve a package from a local directory in every eco call (repeatable)\n"
        "    -v                         Increase verbosity. Can be used multiple times -vvv\n"
        "    -h, --help                 Prints help information\n"
        "    -V, --version              Prints version information\n";
    const std::string build =
        "        --watch                Rerun tests on file changes\n"
        "        --dependencies <strategy>\n"
        "                               Choose the newest compatible dependencies (packages only) [possible "
        "values: newest]\n"
        "        --report <report>      Print results to stdout in the given format [default: console] [possible\n"
        "                               values: console, consoleDebug, json, junit, exercism]\n"
        "        --output <output_path> Ignored; accepted for `elm make --output=/dev/null` compatibility\n"
        "                               [possible values: /dev/null]\n"
        "        --target <target>      The backend of the test workers [default: native] [possible values: "
        "native,\n"
        "                               jvm, js]\n";
    const std::string run =
        "        --seed <seed>          Initial random seed for fuzz tests [default: <random>]\n"
        "        --fuzz <N>             Number of iterations in fuzz tests [default: 100]\n"
        "        --workers <N>          Number of worker processes [default: <number of logic cores>]\n"
        "        --filter <string>      Keep only tests whose description contains the given string\n"
        "        --record-all           Write a full record for every test, not only failing ones\n"
        "        --only-id <ids>        Run only these test ids: comma-separated ids and a-b ranges (repeatable)\n"
        "        --timeout <seconds>    Per-test timeout; 0 means none [default: 0]\n"
        "        --results-dir <dir>    Where the run's files go [default: elm-stuff/eco-test/results/<time>]\n"
        "        --keep-results         Keep the results directory after a run with no failure\n";
    const std::string version = "eco-test " + versionString() + "\n";
    switch (subcommand) {
        case Subcommand::Run:
            return version +
                   "Run the tests of an Elm project, as elm-test-rs does, with eco.\n\n"
                   "USAGE:\n    " +
                   usageLine(subcommand) +
                   "\n\nOPTIONS:\n" + global + build + run +
                   "\nARGS:\n"
                   "    <PATH or GLOB>...    Path to a test module, or glob pattern such as tests/*.elm\n"
                   "\nSUBCOMMANDS:\n"
                   "    run        Build and run the tests (the default)\n"
                   "    init       Initialize tests dependencies and directory\n"
                   "    make       Compile tests modules\n"
                   "    install    Not provided: use `eco install --test <package>`\n"
                   "    help       Prints this message or the help of the given subcommand\n"
                   "\nEXIT CODES:\n"
                   "    0    every test passed\n"
                   "    2    a test failed, a todo remains, Test.only or Test.skip was used, the tests are\n"
                   "         invalid, or there are no tests\n"
                   "    1    a usage error, a compile error, no test file, or a tool error\n";
        case Subcommand::Make:
            return version + "Compile tests modules\n\nUSAGE:\n    " + usageLine(subcommand) + "\n\nOPTIONS:\n" +
                   global + build +
                   "\nARGS:\n"
                   "    <PATH or GLOB>...    Path to a test module, or glob pattern such as tests/*.elm\n";
        case Subcommand::Init:
            return version + "Initialize tests dependencies and directory\n\nUSAGE:\n    " + usageLine(subcommand) +
                   "\n\nOPTIONS:\n" + global;
        case Subcommand::Install:
            return version + "Not provided: use `eco install --test <package>`\n\nUSAGE:\n    " +
                   usageLine(subcommand) + "\n\nOPTIONS:\n" + global +
                   "\nARGS:\n    <PACKAGE>...    Package to install\n";
    }
    return version;
}

// ========== Parsing ==========

CliOutcome parseCommandLine(const std::vector<std::string>& args, const CliEnvironment& env) {
    CliOptions options;
    options.seed = env.defaultSeed;
    options.workers = env.hardwareThreads > 0 ? env.hardwareThreads : 1;

    std::optional<std::string> chosenSubcommand;  // No value until a subcommand is named.
    std::vector<std::string> positionals;         // Without the subcommand word.
    std::vector<std::pair<const OptionSpec*, std::string>> given;  // Each option and its value, in order.
    bool wantHelp = false;
    bool wantVersion = false;
    bool optionsEnded = false;
    bool sawPositional = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (!optionsEnded && arg == "--") {
            optionsEnded = true;
            continue;
        }
        if (!optionsEnded && arg.size() > 2 && arg.compare(0, 2, "--") == 0) {
            const size_t eq = arg.find('=');
            const std::string name = arg.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
            const OptionSpec* spec = findOption(name);
            if (spec == nullptr) {
                return usageError("Found argument '" + arg + "' which wasn't expected, or isn't valid in this context",
                                  Subcommand::Run);
            }
            std::string value;
            if (spec->takesValue) {
                if (eq != std::string::npos) {
                    value = arg.substr(eq + 1);
                } else if (i + 1 < args.size()) {
                    value = args[++i];
                } else {
                    return usageError("The argument '--" + name + " <" + spec->valueName +
                                          ">' requires a value but none was supplied",
                                      Subcommand::Run);
                }
            } else if (eq != std::string::npos) {
                return usageError("The argument '--" + name + "' takes no value", Subcommand::Run);
            }
            if (name == "help") {
                wantHelp = true;
            } else if (name == "version") {
                wantVersion = true;
            }
            given.emplace_back(spec, value);
            continue;
        }
        if (!optionsEnded && arg.size() > 1 && arg[0] == '-' && arg[1] != '-') {
            const std::string letters = arg.substr(1);
            if (letters == "h") {
                wantHelp = true;
                continue;
            }
            if (letters == "V") {
                wantVersion = true;
                continue;
            }
            if (std::all_of(letters.begin(), letters.end(), [](char c) { return c == 'v'; })) {
                options.verbosity += static_cast<int>(letters.size());
                continue;
            }
            return usageError("Found argument '" + arg + "' which wasn't expected, or isn't valid in this context",
                              Subcommand::Run);
        }
        if (!sawPositional && !chosenSubcommand) {
            if (std::optional<std::string> word = subcommandWord(arg)) {
                chosenSubcommand = *word;
                continue;
            }
        }
        sawPositional = true;
        positionals.push_back(arg);
    }

    // ========== Subcommand ==========
    if (chosenSubcommand == std::string("help")) {
        CliOutcome outcome;
        outcome.exitCode = 0;
        Subcommand about = Subcommand::Run;
        if (!positionals.empty()) {
            const std::string& topic = positionals.front();
            if (topic == "init") {
                about = Subcommand::Init;
            } else if (topic == "make") {
                about = Subcommand::Make;
            } else if (topic == "install") {
                about = Subcommand::Install;
            } else if (topic != "run") {
                return usageError("The subcommand '" + topic + "' wasn't recognized", Subcommand::Run);
            }
        }
        outcome.out = helpText(about);
        return outcome;
    }
    if (chosenSubcommand == std::string("completions")) {
        CliOutcome outcome;
        outcome.exitCode = 1;
        outcome.err = "error: shell completions are not supported by eco-test\n";
        return outcome;
    }
    if (chosenSubcommand == std::string("init")) {
        options.subcommand = Subcommand::Init;
    } else if (chosenSubcommand == std::string("make")) {
        options.subcommand = Subcommand::Make;
    } else if (chosenSubcommand == std::string("install")) {
        options.subcommand = Subcommand::Install;
    }
    const Subcommand sub = options.subcommand;

    if (wantHelp) {
        CliOutcome outcome;
        outcome.exitCode = 0;
        outcome.out = helpText(sub);
        return outcome;
    }
    if (wantVersion) {
        CliOutcome outcome;
        outcome.exitCode = 0;
        outcome.out = "eco-test " + versionString() + "\n";
        return outcome;
    }

    // ========== Options ==========
    std::vector<std::string> seen;
    bool consoleReport = true;
    for (const auto& [spec, value] : given) {
        const std::string name = spec->name;
        if ((spec->validFor & bitOf(sub)) == 0) {
            return usageError("The argument '--" + name + "' isn't valid for the " + nameOf(sub) + " subcommand",
                              sub);
        }
        if (!spec->repeatable) {
            if (std::find(seen.begin(), seen.end(), name) != seen.end()) {
                return usageError("The argument '--" + name + "' was provided more than once", sub);
            }
            seen.push_back(name);
        }
        const std::string bad = "'" + value + "' isn't a valid value for '--" + name + " <" +
                                (spec->valueName ? spec->valueName : "") + ">'";
        if (name == "project") {
            options.project = value;
        } else if (name == "elm-home") {
            options.elmHome = value;
        } else if (name == "compiler") {
            if (value.empty()) {
                return usageError(bad, sub);
            }
            options.compiler = value;
        } else if (name == "offline") {
            options.offline = true;
        } else if (name == "local-package") {
            if (!validLocalPackage(value)) {
                return usageError(bad + " (expected author/project=path)", sub);
            }
            options.localPackages.push_back(value);
        } else if (name == "watch") {
            options.watch = true;
        } else if (name == "dependencies") {
            if (value == "newest") {
                options.dependenciesNewest = true;
            } else if (value == "oldest") {
                return usageError("--dependencies oldest is not supported by eco: eco's solver picks the newest "
                                  "compatible versions",
                                  sub);
            } else {
                return usageError(bad + "\n\t[possible values: newest, oldest]", sub);
            }
        } else if (name == "report") {
            if (value == "console") {
                consoleReport = true;
            } else if (value == "consoleDebug") {
                consoleReport = false;
                options.report = RunConfig::Report::ConsoleDebug;
            } else if (value == "json") {
                consoleReport = false;
                options.report = RunConfig::Report::Json;
            } else if (value == "junit") {
                consoleReport = false;
                options.report = RunConfig::Report::Junit;
            } else if (value == "exercism") {
                consoleReport = false;
                options.report = RunConfig::Report::Exercism;
            } else {
                return usageError(bad + "\n\t[possible values: console, consoleDebug, json, junit, exercism]", sub);
            }
        } else if (name == "output") {
            if (value != "/dev/null") {
                return usageError(bad + "\n\t[possible values: /dev/null]", sub);
            }
        } else if (name == "target") {
            if (value == "native") {
                options.target = RunConfig::Target::Native;
            } else if (value == "jvm") {
                options.target = RunConfig::Target::Jvm;
            } else if (value == "js") {
                options.target = RunConfig::Target::Js;
            } else {
                return usageError(bad + "\n\t[possible values: native, jvm, js]", sub);
            }
        } else if (name == "seed") {
            uint64_t seed = 0;
            if (!parseUnsigned(value, UINT32_MAX, seed)) {
                return usageError(bad + " (expected an integer from 0 to 4294967295)", sub);
            }
            options.seed = static_cast<uint32_t>(seed);
        } else if (name == "fuzz" || name == "workers") {
            uint64_t n = 0;
            if (!parseUnsigned(value, UINT32_MAX, n) || n == 0) {
                return usageError(bad + " (expected an integer from 1 to 4294967295)", sub);
            }
            if (name == "fuzz") {
                options.fuzz = static_cast<uint32_t>(n);
            } else {
                options.workers = static_cast<unsigned>(n);
            }
        } else if (name == "filter") {
            options.filter = value;
        } else if (name == "deno") {
            return usageError("--deno is not supported by eco-test: use --target js to run the tests on node", sub);
        } else if (name == "record-all") {
            options.recordAll = true;
        } else if (name == "only-id") {
            std::string error;
            if (!parseOnlyIds(value, options.onlyIds, error)) {
                return usageError(bad + ": " + error, sub);
            }
        } else if (name == "timeout") {
            char* end = nullptr;
            const double seconds = value.empty() ? -1 : std::strtod(value.c_str(), &end);
            if (value.empty() || end == nullptr || *end != '\0' || !std::isfinite(seconds) || seconds < 0) {
                return usageError(bad + " (expected a number of seconds, 0 for none)", sub);
            }
            options.timeoutSeconds = seconds;
        } else if (name == "results-dir") {
            if (value.empty()) {
                return usageError(bad, sub);
            }
            options.resultsDir = value;
        } else if (name == "keep-results") {
            options.keepResults = true;
        }
    }
    if (options.offline && options.dependenciesNewest) {
        return usageError("The argument '--offline' cannot be used with '--dependencies <strategy>'", sub);
    }
    if (consoleReport) {
        options.report = consoleColor(env) ? RunConfig::Report::ConsoleColor : RunConfig::Report::ConsoleNoColor;
    }

    // ========== Positionals ==========
    switch (sub) {
        case Subcommand::Run:
        case Subcommand::Make:
            options.testArgs = positionals;
            break;
        case Subcommand::Init:
            if (!positionals.empty()) {
                return usageError("Found argument '" + positionals.front() +
                                      "' which wasn't expected, or isn't valid in this context",
                                  sub);
            }
            break;
        case Subcommand::Install:
            options.installPackages = positionals;
            break;
    }

    if (sub == Subcommand::Install) {
        CliOutcome outcome;
        outcome.exitCode = 1;
        outcome.err = "eco-test install is not provided: use `eco install --test <package>` to add a test "
                      "dependency.\n";
        return outcome;
    }

    CliOutcome outcome;
    outcome.proceed = true;
    outcome.options = std::move(options);
    return outcome;
}

} // namespace Elm::EcoTest
