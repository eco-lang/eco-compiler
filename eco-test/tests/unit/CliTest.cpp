//===- CliTest.cpp - eco-test's command line ---------------------------------===//
//
// eco-test's command line follows that of elm-test-rs, another test runner for Elm, with options of its own added.
// These tests check how that command line is read. Without them, an option could be ignored, given the wrong default or
// accepted with a bad value, and a run would go ahead with settings nobody asked for.
//
// Each case passes arguments and a `CliEnvironment` made here to `parseCommandLine`, or calls `consoleColor` or
// `parseOnlyIds` directly. Parsing returns text and an exit code, so nothing is printed, no process starts, and the
// environment of the test process has no influence. Unless a case says otherwise, no environment variable is set,
// stdout is not a terminal, the default seed is 1234 and there are 8 hardware threads.
//
// What the tests establish:
//
//   - An empty command line means `run` with the expected defaults, among them the environment's seed, 100 fuzz runs,
//     one worker for each hardware thread and a console report without colour. With the number of threads unknown there
//     is one worker.
//   - For `run`, `--project`, `--compiler`, `--elm-home`, `--offline`, `-v` and `--local-package` reach `CliOptions`,
//     with a value given in the next argument or after `=`. `-v` and `-vv` add up to 3. Of two local packages, the
//     number and the second one are checked.
//   - The options for building reach `CliOptions` too, and `--output /dev/null` is accepted. Each of the three targets
//     is given once. Of a path and a glob, the number and the second one are checked.
//   - So do the options that only `run` takes, except `--deno`, which is refused. `--only-id` accumulates: `5,1-3` and
//     `10` give the sorted half-open ranges {1, 4}, {5, 6} and {10, 11}. The largest seed and 0 are given.
//   - Each `--report` value gives its format, with `console` in colour for the terminal and without for the other
//     stdout. An unknown value is refused with a list of the known ones.
//   - `consoleColor` gives the expected answer for eight environments. `CLICOLOR_FORCE=1` wins over `NO_COLOR` and
//     over the lack of a terminal, `CLICOLOR_FORCE=0` forces nothing, an empty `NO_COLOR` counts as set, and
//     `CLICOLOR=0` turns colour off on a terminal.
//   - `run`, `make` and `init` are recognised as the first argument. A subcommand's name after a path is another path,
//     and an option's name after `--` is a path too.
//   - `install` and `completions` are refused with exit code 1, `install` with a pointer to `eco install --test`.
//   - `--help`, `-h` and `help` give the text for `run` with exit code 0, `-h` even next to a bad `--seed` value. The
//     texts for `make` and `init` are told apart by their usage line and by an option that they must not list. `help`
//     with an unknown name is an error. `--version` and `-V` give one line, `eco-test` and the version, with exit
//     code 0.
//   - These are usage errors, each with the expected words in its message: an unknown long or short option, a missing
//     value, a value for an option that takes none, a repeated `--seed`, a value of `--output`, `--dependencies` or
//     `--target` that is not accepted, `--offline` with `--dependencies newest`, `--deno`, a local package that is
//     malformed or has an empty path, and an empty `--compiler` or `--results-dir`.
//   - Bad numbers are usage errors that name the option: a seed that is negative, above 4294967295 or not all digits,
//     a fuzz count of 0, a worker count of 0 or nothing, and a timeout that is negative, not a number or has a unit.
//   - `parseOnlyIds` merges ranges that overlap or touch. It returns false for a range that ends before it starts, for
//     an empty text or item, for a letter and for a range without an end; the first of these has its message checked.
//     A bad `--only-id` value is a usage error.
//   - `make` refuses `--seed`, before or after the word `make`, and `--keep-results`. `init` refuses `--report` and a
//     path. `make` accepts `--watch` and `--target`.
//
// Among what is not tested: `CliEnvironment::current`; an empty `--project` or `--elm-home`, which is accepted; an
// empty `CLICOLOR_FORCE`; the usage line in an error; `--help` next to an unknown option; `install --help`; a
// subcommand's name after `--`; and an id too large for `--only-id`. The checks of `--target native`, of `--timeout 0`
// and of `--report console` without a terminal would also pass if the option were refused or ignored. Those of
// `--seed 0` and of the single worker would also pass if the command line were refused, because a refusal leaves the
// members of `CliOptions` with their initial values.
//
//===----------------------------------------------------------------------===//

#include "Cli.hpp"
#include "UnitTest.hpp"

#include <map>

using namespace Elm::EcoTest;

namespace {

/// Returns an environment with a default seed of 1234 and 8 hardware threads, in which only `vars` are set. `tty` says
/// whether stdout is a terminal.
CliEnvironment fixedEnv(std::map<std::string, std::string> vars = {}, bool tty = false) {
    CliEnvironment env;
    env.getenv = [vars](const std::string& name) -> std::optional<std::string> {
        const auto it = vars.find(name);
        if (it == vars.end()) {
            return std::nullopt;
        }
        return it->second;
    };
    env.stdoutIsTerminal = tty;
    env.defaultSeed = 1234;
    env.hardwareThreads = 8;
    return env;
}

/// Returns the outcome of parsing `args`, the command line without the program name, in `env`.
CliOutcome parse(std::vector<std::string> args, const CliEnvironment& env = fixedEnv()) {
    return parseCommandLine(args, env);
}

/// Returns whether `args` is refused with exit code 1, no text for stdout, and a text for stderr that contains both
/// "error:" and `needle`. The environment is the one `fixedEnv()` gives.
bool usageErrorWith(std::vector<std::string> args, const std::string& needle) {
    const CliOutcome o = parse(std::move(args));
    return !o.proceed && o.exitCode == 1 && o.out.empty() && o.err.find("error:") != std::string::npos &&
           o.err.find(needle) != std::string::npos;
}

} // namespace

ECO_UNIT_TEST("cli/defaults") {
    const CliOutcome o = parse({});
    ECO_CHECK(o.proceed);
    const CliOptions& opt = o.options;
    ECO_CHECK(opt.subcommand == Subcommand::Run);
    ECO_CHECK_EQ(opt.project, std::string("."));
    ECO_CHECK(!opt.compiler);
    ECO_CHECK(!opt.elmHome);
    ECO_CHECK(!opt.offline);
    ECO_CHECK_EQ(opt.verbosity, 0);
    ECO_CHECK(opt.localPackages.empty());
    ECO_CHECK(!opt.watch);
    ECO_CHECK(!opt.dependenciesNewest);
    ECO_CHECK(opt.report == RunConfig::Report::ConsoleNoColor);
    ECO_CHECK(opt.target == RunConfig::Target::Native);
    ECO_CHECK(opt.testArgs.empty());
    ECO_CHECK_EQ(opt.seed, 1234u);
    ECO_CHECK_EQ(opt.fuzz, 100u);
    ECO_CHECK_EQ(opt.workers, 8u);
    ECO_CHECK(!opt.filter);
    ECO_CHECK(!opt.recordAll);
    ECO_CHECK(opt.onlyIds.empty());
    ECO_CHECK_EQ(opt.timeoutSeconds, 0.0);
    ECO_CHECK(!opt.resultsDir);
    ECO_CHECK(!opt.keepResults);
}

ECO_UNIT_TEST("cli/workers-default-without-thread-count") {
    CliEnvironment env = fixedEnv();
    env.hardwareThreads = 0;
    ECO_CHECK_EQ(parse({}, env).options.workers, 1u);
}

ECO_UNIT_TEST("cli/global-options") {
    const CliOutcome o = parse({"--project", "proj", "--compiler=../bin/eco", "--elm-home", "/h", "--offline", "-v",
                                "-vv", "--local-package", "eco/system=../sys", "--local-package=a/b=/x=y"});
    ECO_CHECK(o.proceed);
    ECO_CHECK_EQ(o.options.project, std::string("proj"));
    ECO_CHECK_EQ(*o.options.compiler, std::string("../bin/eco"));
    ECO_CHECK_EQ(*o.options.elmHome, std::string("/h"));
    ECO_CHECK(o.options.offline);
    ECO_CHECK_EQ(o.options.verbosity, 3);
    ECO_CHECK_EQ(o.options.localPackages.size(), size_t(2));
    ECO_CHECK_EQ(o.options.localPackages[1], std::string("a/b=/x=y"));
}

ECO_UNIT_TEST("cli/make-and-run-options") {
    const CliOutcome o = parse({"--watch", "--dependencies", "newest", "--report", "junit", "--output", "/dev/null",
                                "--target", "jvm", "tests/A.elm", "tests/**/*.elm"});
    ECO_CHECK(o.proceed);
    ECO_CHECK(o.options.watch);
    ECO_CHECK(o.options.dependenciesNewest);
    ECO_CHECK(o.options.report == RunConfig::Report::Junit);
    ECO_CHECK(o.options.target == RunConfig::Target::Jvm);
    ECO_CHECK_EQ(o.options.testArgs.size(), size_t(2));
    ECO_CHECK_EQ(o.options.testArgs[1], std::string("tests/**/*.elm"));
    ECO_CHECK(parse({"--target=js"}).options.target == RunConfig::Target::Js);
    ECO_CHECK(parse({"--target", "native"}).options.target == RunConfig::Target::Native);
}

ECO_UNIT_TEST("cli/run-options") {
    const CliOutcome o = parse({"--seed", "4294967295", "--fuzz=7", "--workers", "3", "--filter", "a b",
                                "--record-all", "--only-id", "5,1-3", "--only-id=10", "--timeout", "2.5",
                                "--results-dir", "out", "--keep-results"});
    ECO_CHECK(o.proceed);
    ECO_CHECK_EQ(o.options.seed, 4294967295u);
    ECO_CHECK_EQ(o.options.fuzz, 7u);
    ECO_CHECK_EQ(o.options.workers, 3u);
    ECO_CHECK_EQ(*o.options.filter, std::string("a b"));
    ECO_CHECK(o.options.recordAll);
    using R = std::vector<std::pair<uint64_t, uint64_t>>;
    ECO_CHECK(o.options.onlyIds == (R{{1, 4}, {5, 6}, {10, 11}}));
    ECO_CHECK_EQ(o.options.timeoutSeconds, 2.5);
    ECO_CHECK_EQ(*o.options.resultsDir, std::string("out"));
    ECO_CHECK(o.options.keepResults);
    ECO_CHECK_EQ(parse({"--seed", "0"}).options.seed, 0u);
}

ECO_UNIT_TEST("cli/reports") {
    ECO_CHECK(parse({"--report", "consoleDebug"}).options.report == RunConfig::Report::ConsoleDebug);
    ECO_CHECK(parse({"--report", "json"}).options.report == RunConfig::Report::Json);
    ECO_CHECK(parse({"--report", "exercism"}).options.report == RunConfig::Report::Exercism);
    ECO_CHECK(parse({"--report", "console"}).options.report == RunConfig::Report::ConsoleNoColor);
    ECO_CHECK(parse({"--report", "console"}, fixedEnv({}, true)).options.report == RunConfig::Report::ConsoleColor);
    ECO_CHECK(usageErrorWith({"--report", "tap"}, "possible values: console, consoleDebug, json, junit, exercism"));
}

ECO_UNIT_TEST("cli/console-color-rules") {
    ECO_CHECK(!consoleColor(fixedEnv({}, false)));
    ECO_CHECK(consoleColor(fixedEnv({}, true)));
    ECO_CHECK(consoleColor(fixedEnv({{"CLICOLOR_FORCE", "1"}}, false)));
    ECO_CHECK(consoleColor(fixedEnv({{"CLICOLOR_FORCE", "1"}, {"NO_COLOR", "1"}}, false)));
    ECO_CHECK(!consoleColor(fixedEnv({{"CLICOLOR_FORCE", "0"}}, false)));
    ECO_CHECK(!consoleColor(fixedEnv({{"NO_COLOR", ""}}, true)));
    ECO_CHECK(!consoleColor(fixedEnv({{"CLICOLOR", "0"}}, true)));
    ECO_CHECK(consoleColor(fixedEnv({{"CLICOLOR", "1"}}, true)));
}

ECO_UNIT_TEST("cli/subcommands") {
    ECO_CHECK(parse({"run", "tests/A.elm"}).options.subcommand == Subcommand::Run);
    ECO_CHECK_EQ(parse({"run", "tests/A.elm"}).options.testArgs.size(), size_t(1));
    const CliOutcome make = parse({"make", "--report=json", "x.elm"});
    ECO_CHECK(make.proceed && make.options.subcommand == Subcommand::Make);
    ECO_CHECK_EQ(make.options.testArgs[0], std::string("x.elm"));
    const CliOutcome init = parse({"init", "--project", "p"});
    ECO_CHECK(init.proceed && init.options.subcommand == Subcommand::Init);
    // A subcommand name after a path is a path.
    const CliOutcome path = parse({"tests/A.elm", "make"});
    ECO_CHECK(path.options.subcommand == Subcommand::Run);
    ECO_CHECK_EQ(path.options.testArgs.size(), size_t(2));
    // `--` ends the options.
    const CliOutcome dashes = parse({"--", "--seed"});
    ECO_CHECK(dashes.proceed);
    ECO_CHECK_EQ(dashes.options.testArgs[0], std::string("--seed"));
}

ECO_UNIT_TEST("cli/install-and-completions-are-refused") {
    const CliOutcome install = parse({"install", "elm/json"});
    ECO_CHECK(!install.proceed);
    ECO_CHECK_EQ(install.exitCode, 1);
    ECO_CHECK(install.err.find("eco install --test") != std::string::npos);
    const CliOutcome completions = parse({"completions", "bash"});
    ECO_CHECK(!completions.proceed);
    ECO_CHECK_EQ(completions.exitCode, 1);
    ECO_CHECK(completions.err.find("not supported") != std::string::npos);
}

ECO_UNIT_TEST("cli/help-and-version") {
    for (const auto& args : std::vector<std::vector<std::string>>{{"--help"}, {"-h"}, {"help"}, {"--seed", "x", "-h"}}) {
        const CliOutcome o = parse(args);
        ECO_CHECK(!o.proceed);
        ECO_CHECK_EQ(o.exitCode, 0);
        ECO_CHECK(o.out.find("USAGE:") != std::string::npos);
        ECO_CHECK(o.out.find("--only-id") != std::string::npos);
    }
    const CliOutcome makeHelp = parse({"help", "make"});
    ECO_CHECK(makeHelp.out.find("eco-test make") != std::string::npos);
    ECO_CHECK(makeHelp.out.find("--seed") == std::string::npos);
    const CliOutcome initHelp = parse({"init", "--help"});
    ECO_CHECK(initHelp.out.find("eco-test init") != std::string::npos);
    ECO_CHECK(initHelp.out.find("--report") == std::string::npos);
    ECO_CHECK(usageErrorWith({"help", "frobnicate"}, "wasn't recognized"));
    for (const auto& args : std::vector<std::vector<std::string>>{{"--version"}, {"-V"}}) {
        const CliOutcome o = parse(args);
        ECO_CHECK(!o.proceed && o.exitCode == 0);
        ECO_CHECK_EQ(o.out, "eco-test " + versionString() + "\n");
    }
}

ECO_UNIT_TEST("cli/usage-errors") {
    ECO_CHECK(usageErrorWith({"--bogus"}, "Found argument '--bogus'"));
    ECO_CHECK(usageErrorWith({"-x"}, "Found argument '-x'"));
    ECO_CHECK(usageErrorWith({"--seed"}, "requires a value"));
    ECO_CHECK(usageErrorWith({"--offline=yes"}, "takes no value"));
    ECO_CHECK(usageErrorWith({"--seed", "1", "--seed", "2"}, "provided more than once"));
    ECO_CHECK(usageErrorWith({"--output", "foo"}, "possible values: /dev/null"));
    ECO_CHECK(usageErrorWith({"--offline", "--dependencies", "newest"}, "cannot be used with"));
    ECO_CHECK(usageErrorWith({"--dependencies", "oldest"}, "not supported by eco"));
    ECO_CHECK(usageErrorWith({"--dependencies", "latest"}, "possible values: newest, oldest"));
    ECO_CHECK(usageErrorWith({"--deno"}, "use --target js"));
    ECO_CHECK(usageErrorWith({"--target", "wasm"}, "possible values: native, jvm, js"));
    ECO_CHECK(usageErrorWith({"--local-package", "nonsense"}, "author/project=path"));
    ECO_CHECK(usageErrorWith({"--local-package", "eco/system="}, "author/project=path"));
    ECO_CHECK(usageErrorWith({"--compiler="}, "isn't a valid value"));
    ECO_CHECK(usageErrorWith({"--results-dir="}, "isn't a valid value"));
}

ECO_UNIT_TEST("cli/numbers") {
    ECO_CHECK(usageErrorWith({"--seed", "4294967296"}, "--seed"));
    ECO_CHECK(usageErrorWith({"--seed", "-1"}, "--seed"));
    ECO_CHECK(usageErrorWith({"--seed", "1x"}, "--seed"));
    ECO_CHECK(usageErrorWith({"--fuzz", "0"}, "--fuzz"));
    ECO_CHECK(usageErrorWith({"--workers", "0"}, "--workers"));
    ECO_CHECK(usageErrorWith({"--workers", ""}, "--workers"));
    ECO_CHECK(usageErrorWith({"--timeout", "-1"}, "--timeout"));
    ECO_CHECK(usageErrorWith({"--timeout", "nan"}, "--timeout"));
    ECO_CHECK(usageErrorWith({"--timeout", "1s"}, "--timeout"));
    ECO_CHECK_EQ(parse({"--timeout", "0"}).options.timeoutSeconds, 0.0);
}

ECO_UNIT_TEST("cli/only-id") {
    std::vector<std::pair<uint64_t, uint64_t>> r;
    std::string error;
    ECO_CHECK(parseOnlyIds("3-5,4-9,20,21", r, error));
    ECO_CHECK(r == (std::vector<std::pair<uint64_t, uint64_t>>{{3, 10}, {20, 22}}));
    r.clear();
    ECO_CHECK(!parseOnlyIds("5-3", r, error));
    ECO_CHECK(error.find("ends before it starts") != std::string::npos);
    ECO_CHECK(!parseOnlyIds("", r, error));
    ECO_CHECK(!parseOnlyIds("1,", r, error));
    ECO_CHECK(!parseOnlyIds("a", r, error));
    ECO_CHECK(!parseOnlyIds("1-", r, error));
    ECO_CHECK(usageErrorWith({"--only-id", "x"}, "--only-id"));
}

ECO_UNIT_TEST("cli/options-checked-against-subcommand") {
    ECO_CHECK(usageErrorWith({"make", "--seed", "3"}, "isn't valid for the make subcommand"));
    ECO_CHECK(usageErrorWith({"--seed", "3", "make"}, "isn't valid for the make subcommand"));
    ECO_CHECK(usageErrorWith({"init", "--report", "json"}, "isn't valid for the init subcommand"));
    ECO_CHECK(usageErrorWith({"init", "tests/A.elm"}, "Found argument 'tests/A.elm'"));
    ECO_CHECK(usageErrorWith({"make", "--keep-results"}, "isn't valid for the make subcommand"));
    ECO_CHECK(parse({"make", "--watch", "--target", "js"}).proceed);
}
