// The runner that runs the Elm end-to-end tests outside the JIT test host: as native executables, or under
// `eco-run`.
//
// The JIT end-to-end suite (the `test` binary) runs the same Elm programs inside a test host. That shows neither
// that a program works when it is compiled ahead of time and linked into an executable of its own, nor that it
// works under `eco-run`, the program that runs a program's MLIR through the JIT. This runner covers both.
//
// A test is an Elm source file, `test/<pkg>/src/<stem>.elm`, whose comments hold directives: lines such as
// `-- CHECK: <pattern>` that say what the program must print and how it must be run. `CheckPatterns.hpp`
// describes those that this runner acts on, apart from `-- SKIP-AOT:`, for which see `skip_aot_reason`. For each test
// the runner gets the program's MLIR, runs the program with one of two engines, and judges the run by the directives.
// A run is never compared with a run of the other engine.
//
// The engine (`--engine=`) is one of:
//
//   aot      The default. `eco-boot-native` lowers the MLIR to an executable, which is then run. A test that talks
//            to the harness through ports, or takes the flags of a stress program, needs a host, which an
//            executable does not have. It is lowered to a shared library instead, and `aot-port-host` runs it.
//   eco-run  `eco-run <-O2 or -O0> --program-name=<P> --ready-file=<R> [forwarded flags] <mlir>` runs the MLIR.
//            There is no port host here, so a test that needs one is skipped.
//
// The MLIR (`--mlir-from=`) comes from one of:
//
//   compile  The default. The Stage 3 compiler, which is the Elm compiler compiled to JavaScript with eco's own
//            kernel IO, compiles the test through `eco-boot-2-runner.js`.
//   jit      The file that the JIT end-to-end suite wrote for the same test, in
//            `${BUILD_DIR}/test/<pkg>/eco-stuff/mlir/`. Only the eco-run engine takes it. Stage 3 is not needed.
//
// How a run is judged:
//
//   - A run that a signal ended fails.
//   - An exit status other than the one in `-- EXIT: <n>` fails. Without that directive the status is not looked
//     at. (In the eco-system suite of the JIT harness, a missing `-- EXIT:` means 0.)
//   - Every `-- CHECK:` pattern must be found in the combined stdout and stderr, in any order, and no
//     `-- CHECK-NOT:` pattern may be. A test with no pattern passes.
//   - `-- XFAIL-NATIVE:` turns a failure of these checks into a pass, and a pass into a failure. It does not apply
//     to a failed compile or lowering.
//   - `eco-run` can itself fail, with status 125, which a program may also return. The ready file, which `eco-run`
//     writes just before the program's `main` and rewrites if it fails later, tells the two apart.
//   - `--require-hot` adds a check of the unit log that `eco-run` writes, for signs of tier-1 code, which is the
//     optimised code that `eco-run` puts in place while a program runs. See `run_eco_run` and `require_hot_check`.
//
// Some tests are listed as skipped and not run: see `TestCase::skip_reason` and `jit_suite_mlir`.
//
// Files are written below a tree for each use, apart from the JIT suite's `${BUILD_DIR}/test/<pkg>/`:
//
//   aot                          ${BUILD_DIR}/test/aot-e2e/<pkg>/{eco-stuff,aot-bin,run-out}
//   eco-run                      ${BUILD_DIR}/test/eco-run-e2e/<pkg>/{eco-stuff,aot-bin,run-out}
//   eco-run, --mlir-from=jit     ${BUILD_DIR}/test/eco-run-quick/<pkg>/{aot-bin,run-out}
//
// Configuring the build puts each package's `elm.json` and a link to its `src` into the first two trees. A compile
// needs both.
//
// The results go to `results-<engine>[-dev][-<tag>].tsv` in the tree, and are copied to `results-last.tsv` when no
// `--filter` was given, even if `--list-file` chose the tests. Each line is
// `<pkg>/<stem> TAB <verdict> TAB <native status> TAB <eco-run status> TAB <reason>`.
//
// The exit status is 0 if no test failed, even if every matching test was skipped, and 1 if a test failed or none
// matched. With `--list` no test is run, and the status is 0 even if none matched. It is 2 for a bad option value other
// than a number of jobs, a tool missing when tests are to be run, an unreadable list file, or a tree that another
// eco-run run holds. An argument that is not recognised prints the help and, on its own, exits with 0 without running
// anything.
//
// Environment:
//   AOT_E2E_JOBS                   The number of tests run at once, at most 16. It replaces `--jobs`. The default
//                                  is the number of cores, and at most 8 for the eco-run engine.
//   ECO_E2E_DEV_MODE               Dev mode: compile without `--optimize`, and lower and run at -O0.
//   ECO_AOT_EXTRA_FLAGS            More flags for `eco-boot-native`, separated by blanks.
//   ECO_AOT_PACKAGES               The packages to test, separated by blanks, in place of the built-in list.
//   ECO_RUN                        The `eco-run` binary. It replaces `--eco-run=`.
//   ECO_RUN_EXTRA_FLAGS            Flags added to every `eco-run` command after those of `--eco-run-flag=`,
//                                  separated by blanks. There is no quoting.
//   ECO_RUN_E2E_TAG                As `--tag=`, which wins if both are given. Read for the eco-run engine only.
//   ECO_RUN_E2E_REQUIRE_HOT=1      As `--require-hot`.
//   ECO_RUN_E2E_TIMEOUT_SECONDS    The time limit of one `eco-run` run, 600 by default. The compiler, the lowering
//                                  and native programs have no limit.
//   ECO_TEST_TIMES=1               Each PASS and FAIL line shows how long the test's steps took.
//
// For the eco-run engine, `ECO_RUN_REPORT_LOWERING` is removed from the environment and `ECO_RUN_CRASH_REPORT` is
// set to 0, because both change what `eco-run` prints. Child processes inherit the rest of the environment, with the
// test server's variables (`TestServerConfig.hpp`) added.
//
// `--self-test` runs the runner's own cases and needs no toolchain. See `self_test`.
//
// Among what is not tested: stress programs, unless `ECO_AOT_PACKAGES` names `stress-elm`, and with the eco-run engine
// those that need a port host even then; tests that the compiler must reject; and the MLIR itself, since
// `-- CHECK-MLIR:` lines are not read here.
//
// The runner needs a POSIX system, and is not built on Windows.

#include "CheckPatterns.hpp"
#include "ChildStdin.hpp"
#include "SpawnedChildren.hpp"
#include "TestPort.hpp"
#include "NodeBigStack.hpp"
#include "TestServerConfig.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

extern char** environ;

/// The root of the source tree. The build defines it, and this value is only a fallback.
#ifndef REPO_ROOT
#define REPO_ROOT "/work"
#endif

/// The root of the build tree. The build defines it, and this value is only a fallback.
#ifndef BUILD_DIR
#define BUILD_DIR "/work/build"
#endif

namespace {

/// The terminal escape sequences for coloured output, or empty strings when colour is off.
///
/// The returned strings are literals, which stay valid for the whole run.
struct Color {
    bool enabled;
    /// Returns the sequence that starts red text.
    const char* red()    const { return enabled ? "\033[31m" : ""; }
    /// Returns the sequence that starts green text.
    const char* green()  const { return enabled ? "\033[32m" : ""; }
    /// Returns the sequence that starts yellow text.
    const char* yellow() const { return enabled ? "\033[33m" : ""; }
    /// Returns the sequence that starts cyan text.
    const char* cyan()   const { return enabled ? "\033[36m" : ""; }
    /// Returns the sequence that starts grey text.
    const char* dim()    const { return enabled ? "\033[90m" : ""; }
    /// Returns the sequence that starts bold text.
    const char* bold()   const { return enabled ? "\033[1m"  : ""; }
    /// Returns the sequence that ends all colours and styles.
    const char* reset()  const { return enabled ? "\033[0m"  : ""; }
};

/// The colours of all messages. They are on if stdout is a terminal, also for what goes to stderr.
Color g_color{ static_cast<bool>(isatty(fileno(stdout))) };

/// The script that runs the Stage 3 compiler under node.
const char* ECO_BOOT_2_RUNNER = BUILD_DIR "/compiler/build-kernel/bin/eco-boot-2-runner.js";
/// The program that lowers MLIR to an executable or a shared library.
const char* ECO_BOOT_NATIVE   = BUILD_DIR "/runtime/src/codegen/eco-boot-native";
/// The source of the package `eco/kernel`, given to the compiler as a local package.
const char* ECO_KERNEL_DIR    = REPO_ROOT "/eco-kernel";
/// The source of the package `eco/system`.
const char* ECO_SYSTEM_DIR    = REPO_ROOT "/system-kernel";
/// The source of the package `eco/experimental`.
const char* ECO_EXPERIMENTAL_DIR = REPO_ROOT "/experimental-kernel";
/// The source of the package `eco/test`.
const char* ECO_TEST_PACKAGE_DIR = REPO_ROOT "/eco-test/package";
/// The program that runs a test's shared library and answers its ports. The build defines the path.
const char* ECO_AOT_PORT_HOST = AOT_PORT_HOST;

/// What runs the tests: native code compiled ahead of time, or `eco-run`.
enum class Engine { Aot, EcoRun };
/// Where the tests' MLIR comes from: the Stage 3 compiler, or the files that the JIT end-to-end suite wrote.
enum class MlirFrom { Compile, Jit };

/// The runner's options, from the command line and the environment.
struct Args {
    std::string filter;            ///< Text that a display name must contain. Empty selects every test.
    int jobs = 0;                  ///< Tests run at once. `parse_args` returns a number from 1 to 16.
    bool help = false;             ///< `--help` was given, or an argument that is not recognised.
    bool list = false;
    bool bad = false;              ///< An option has a bad value: exit with 2.
    Engine engine = Engine::Aot;
    MlirFrom mlirFrom = MlirFrom::Compile;
    std::string ecoRunFlag;        ///< The value of `--eco-run=`.
    std::string ecoRun;            ///< The absolute path of the `eco-run` in use. Empty for the aot engine.
    bool ecoRunFromEnv = false;    ///< Whether `ECO_RUN` gave that path.
    std::vector<std::string> ecoRunFlags;   ///< From `--eco-run-flag=`, then from `ECO_RUN_EXTRA_FLAGS`.
    std::string listFile;          ///< A file that names the tests to run. Empty if not given.
    bool requireHot = false;       ///< Also apply `require_hot_check`, as `run_eco_run` describes.
    std::string tag;               ///< Added to the name of the results file, unless empty.
};

/// Returns the name of `e`, as `--engine=` takes it. The string is a literal.
const char* engine_name(Engine e) {
    switch (e) {
        case Engine::Aot: return "aot";
        case Engine::EcoRun: return "eco-run";
    }
    return "?";
}

/// Returns the directory that this run writes below, with a `/` at its end.
std::string tree_root(const Args& a) {
    if (a.engine == Engine::Aot) return BUILD_DIR "/test/aot-e2e/";
    if (a.mlirFrom == MlirFrom::Jit) return BUILD_DIR "/test/eco-run-quick/";
    return BUILD_DIR "/test/eco-run-e2e/";
}

/// Returns whether `path` is a regular file, or a link to one, that this process may execute.
bool is_executable_file(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

/// Returns whether the tools that the run needs directly exist, after printing each missing one on stderr.
bool preflight(const Args& a) {
    bool ok = true;
    auto check = [&](const char* path) {
        if (!fs::exists(path)) {
            std::cerr << g_color.red() << "[aot-e2e] missing: " << path
                      << g_color.reset() << "\n";
            ok = false;
        }
    };
    if (a.mlirFrom == MlirFrom::Compile) check(ECO_BOOT_2_RUNNER);
    if (a.engine == Engine::Aot) {
        check(ECO_BOOT_NATIVE);
        check(ECO_AOT_PORT_HOST);
    }
    if (a.engine != Engine::Aot && !is_executable_file(a.ecoRun)) {
        std::cerr << g_color.red() << "[eco-run-e2e] no executable eco-run: '" << a.ecoRun
                  << "' (give --eco-run=<path> or ECO_RUN)" << g_color.reset() << "\n";
        ok = false;
    }
    if (!ok) {
        std::cerr << "Build the eco-boot-2 and eco-boot-native targets first "
                     "(or run guides/bootstrap.md Stages 1..4).\n";
    }
    return ok;
}

/// Starts the test HTTP server in this process and publishes its URLs in the environment, as
/// `TestServerConfig::prepare` describes.
///
/// It must be called before the programs are started, because they get the URLs by inheriting the environment. The
/// tests that make HTTP requests read them there at run time.
void prepare_http_server() {
    TestServerConfig::prepare();
}

/// One test: its source, where its files go, and those of its directives that are read when it is found.
struct TestCase {
    std::string package_name;  ///< The directory below `test/`, such as "elm".
    std::string stem;          ///< The source file's name without `.elm`.
    std::string elm_file;      ///< The absolute path of the source file.
    /// The package's directory in the engine's tree. It is the working directory of the compile, the lowering and
    /// the run, so tests of one package share it.
    std::string aot_shadow;
    std::string display_name;  ///< `<package_name>/<stem>`.
    /// Why the test is listed and not run, or empty. It starts with the kind of reason:
    ///
    /// - `SKIP-AOT:` The source has that directive.
    /// - `LINUX-ONLY:` or `JS-ONLY:` The source has that directive, and `eco_test::hostSkipReason` applies it here.
    /// - `COMPILE-ERROR:` The compiler must reject the program, which this runner does not check.
    /// - `PORT-HOST:` The test needs a port host, and the engine is eco-run.
    /// - `LEVEL-DEPENDENT:` The source has that directive, the engine is eco-run, and its flags do not compile
    ///   everything at the native level. See `eco_run_at_native_level`.
    std::string skip_reason;
    std::optional<std::string> xfail_reason;  ///< From `-- XFAIL-NATIVE:`. Absent: must pass.
    bool port_host = false;    ///< Whether the test needs `aot-port-host`.
    std::optional<std::string> level_dependent;   ///< From `-- LEVEL-DEPENDENT:`, if present.
    /// What is wrong with the `-- LEVEL-DEPENDENT:` lines, or empty. The test then fails, unless it is
    /// skipped, whatever `xfail_reason` says.
    std::string directive_error;
};

/// Returns the packages whose tests are run: those in `ECO_AOT_PACKAGES` if it is set, else the built-in list.
///
/// Among the packages that the built-in list leaves out are `stress-elm`, whose programs run long and have a harness of
/// their own (`stress-test`), and `elm-compile-errors`, whose tests are programs that the compiler must reject. The
/// variable is read at the first call. The reference is valid until the process exits.
const std::vector<std::string>& aot_test_packages() {
    static const std::vector<std::string> pkgs = [] {
        if (const char* env = std::getenv("ECO_AOT_PACKAGES")) {
            std::vector<std::string> out;
            std::istringstream iss(env);
            std::string pkg;
            while (iss >> pkg)
                out.push_back(pkg);
            return out;
        }
        return std::vector<std::string>{
            "elm", "elm-bytes", "eco-kernel", "eco-system", "elm-core", "elm-html", "elm-http",
            "elm-json", "elm-parser", "elm-random", "elm-regex", "elm-time", "elm-url", "elm-conformance", "eco-divergence",
            "eco-mlir", "eco-elm", "eco-elm-bytes", "eco-elm-core", "eco-elm-json", "eco-elm-regex", "eco-elm-conformance",
            "elm-explorations", "eco-elm-explorations",
        };
    }();
    return pkgs;
}

/// Returns whether a line of `elm_file` starts with `main` followed by a blank, a tab, `:` or `=`. Returns false if
/// the file cannot be read.
///
/// The modules that tests import have no `main`, and compiling one as a program would be reported as an error. The
/// JIT harness's `hasTopLevelMain` also accepts a file with a `-- COMPILE-ERROR:` line and no `main`. Such a file is
/// not a test here, not even a skipped one.
bool has_top_level_main(const fs::path& elm_file) {
    std::ifstream f(elm_file);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (line.size() >= 4 && line.compare(0, 4, "main") == 0) {
            char next = line[4];
            if (next == ' ' || next == '\t' || next == ':' || next == '=')
                return true;
        }
    }
    return false;
}

/// Returns the reason in the first `-- SKIP-AOT: <reason>` line of `elm_file`, "no reason given" if the line has
/// none, or "" if there is no such line or the file cannot be read. The directive must start its line.
///
/// It is for a test that needs something this runner does not have, such as `-- FLAGS:` JSON for the program. Both
/// engines skip the test, and the JIT suite still runs it.
std::string skip_aot_reason(const fs::path& elm_file) {
    std::ifstream f(elm_file);
    if (!f) return std::string();
    const std::string marker = "-- SKIP-AOT:";
    std::string line;
    while (std::getline(f, line)) {
        if (line.compare(0, marker.size(), marker) != 0) continue;
        std::string reason = line.substr(marker.size());
        std::size_t b = reason.find_first_not_of(" \t\r");
        std::size_t e = reason.find_last_not_of(" \t\r");
        return b == std::string::npos ? std::string("no reason given")
                                      : reason.substr(b, e - b + 1);
    }
    return std::string();
}


/// Returns whether the source `src` declares ports that a harness must answer.
///
/// Those are either pair of an outgoing and an incoming port of an echo (`echoOut` and `echoIn`, `directOut` and
/// `directIn`), the pair `emitOut` and `emitIn`, or any one of `sealNamed`, `sealNamedStale` and `lendOut`. A
/// declaration counts only if `port` starts its line and one blank follows each word.
bool uses_port_echo(const std::string& src) {
    auto declares = [&](const std::string& port) {
        const std::string decl = "port " + port + " ";
        for (std::size_t pos = src.find(decl); pos != std::string::npos; pos = src.find(decl, pos + 1))
            if (pos == 0 || src[pos - 1] == '\n') return true;
        return false;
    };
    return (declares("echoOut") && declares("echoIn")) || (declares("emitOut") && declares("emitIn")) ||
           (declares("directOut") && declares("directIn")) || declares("sealNamed") || declares("sealNamedStale") ||
           declares("lendOut");
}

/// Returns whether the source `src` contains the text `Program StressFlags `, as a stress program's type does. Such a
/// program is given its flags by `aot-port-host`.
bool uses_stress_flags(const std::string& src) {
    return src.find("Program StressFlags ") != std::string::npos;
}

/// Returns whether the test with the source `src` needs `aot-port-host`, so that it is lowered to a shared library.
bool needs_port_host(const std::string& src) {
    return uses_port_echo(src) || uses_stress_flags(src);
}

/// Returns the flags for a stress program as JSON: the defaults of `stress-test`, with the current time, in
/// milliseconds since the Unix epoch, as `startMs`.
std::string stress_flags_json() {
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return "{\"maxSize\":100,\"numLoops\":100,\"seed\":0,\"startMs\":" + std::to_string(now) +
           ",\"timeoutMs\":0,\"verbose\":false}";
}

/// Returns whether `eco-run`, given `-O2` and then `flags`, compiles every unit at -O2 from the start, which is the
/// level native code has. A `-- LEVEL-DEPENDENT:` test is run only then.
///
/// `tierEnv` is the value of `ECO_RUN_TIER`, or empty. As in `eco-run`, the last of `-O<n>` and `--optimize` decides
/// the level. -O2 never tiers. `--optimize` starts at -O0 and moves up, unless tiering is off. Only `--tier=off`, or
/// "off" in `tierEnv` when there is no `--tier=` flag, counts as off here. `eco-run` also turns tiering off for other
/// reasons, such as `--eager`, and the result is then false although all code is at -O2.
///
/// In dev mode the runner passes `-O0` and not `-O2` before `flags`, which this does not take into account.
bool eco_run_at_native_level(const std::vector<std::string>& flags, const std::string& tierEnv) {
    int level = 2;
    bool optimize = false;
    std::string tier = tierEnv;
    for (const std::string& f : flags) {
        if (f.size() == 3 && f.rfind("-O", 0) == 0 && f[2] >= '0' && f[2] <= '3') {
            level = f[2] - '0';
            optimize = false;
        } else if (f == "--optimize") {
            optimize = true;
        } else if (f.rfind("--tier=", 0) == 0) {
            tier = f.substr(7);
        }
    }
    return optimize ? tier == "off" : level == 2;
}

/// Returns the tests of all packages, sorted by display name, with the skipped ones included.
///
/// A test is a file directly in `test/<pkg>/src` that has a top-level `main` and whose name ends in `Test.elm`, or in
/// `stress-elm` any `.elm` file with a `main`. A package without that directory is passed over silently.
std::vector<TestCase> discover_all(const Args& args) {
    std::vector<TestCase> cases;
    const std::string root = tree_root(args);
    for (const std::string& pkg : aot_test_packages()) {
        fs::path src = fs::path(REPO_ROOT) / "test" / pkg / "src";
        std::error_code ec;
        if (!fs::is_directory(src, ec)) continue;
        for (const auto& ent : fs::directory_iterator(src, ec)) {
            if (!ent.is_regular_file()) continue;
            const fs::path& p = ent.path();
            if (p.extension() != ".elm") continue;
            const std::string stem = p.stem().string();
            if (pkg != "stress-elm" && (stem.size() < 4 || stem.rfind("Test") != stem.size() - 4))
                continue;
            if (!has_top_level_main(p)) continue;

            TestCase tc;
            tc.package_name = pkg;
            tc.stem         = stem;
            tc.elm_file     = fs::absolute(p).string();
            tc.aot_shadow   = root + pkg;
            tc.display_name = pkg + "/" + stem;
            tc.skip_reason  = skip_aot_reason(p);
            if (!tc.skip_reason.empty()) {
                tc.skip_reason = "SKIP-AOT: " + tc.skip_reason;
            } else {
                std::ifstream in(p);
                std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (auto why = eco_test::hostSkipReason(src)) tc.skip_reason = *why;
                if (eco_test::compileErrorDirective(src)) tc.skip_reason = "COMPILE-ERROR: JIT suite only";
                tc.xfail_reason = eco_test::xfailNativeReason(src);
                tc.port_host = needs_port_host(src);
                try {
                    tc.level_dependent = eco_test::levelDependentReason(src);
                } catch (const std::exception& e) {
                    tc.directive_error = e.what();
                }
                if (tc.skip_reason.empty() && tc.port_host && args.engine == Engine::EcoRun)
                    tc.skip_reason = "PORT-HOST: eco-run runs standalone programs only";
                if (tc.skip_reason.empty() && tc.directive_error.empty() && tc.level_dependent &&
                    args.engine == Engine::EcoRun) {
                    const char* tierEnv = std::getenv("ECO_RUN_TIER");
                    if (!eco_run_at_native_level(args.ecoRunFlags, tierEnv ? tierEnv : ""))
                        tc.skip_reason = "LEVEL-DEPENDENT: " + *tc.level_dependent;
                }
            }
            cases.push_back(std::move(tc));
        }
    }
    std::sort(cases.begin(), cases.end(),
              [](const TestCase& a, const TestCase& b) {
                  return a.display_name < b.display_name;
              });
    return cases;
}

/// How a child process ended, and what it wrote.
struct ProcResult {
    int exit_code = -1;        ///< 128 plus the signal if a signal ended the child, and 127 if it did not start.
    int term_signal = 0;       ///< The signal that ended the child, or 0. Also 0 after a timeout.
    bool timed_out = false;
    long max_rss_kib = -1;     ///< `eco_test::CapturedRun::maxRssKiB`, or -1 when not known.
    int port = 0;              ///< The `ECO_TEST_PORT` given to the program, or 0 for none.
    std::string output;        ///< All of stdout and stderr, in one stream.
};

/// Runs the program `argv[0]` to its end and returns its status and output.
///
/// `extra_env` holds `NAME=value` entries to add to this process's environment. An empty `cwd` keeps the working
/// directory. The child reads `stdin_text`, or the null device if that is absent, so no child reads the runner's
/// stdin. If `timeout_seconds` is positive, a child that runs longer is killed, and `timed_out` is set. Several
/// threads call this at once. The output is kept whole, because CHECK patterns are matched against all of it.
ProcResult spawn_capture(const std::vector<std::string>& argv,
                          const std::vector<std::string>& extra_env,
                          const std::string& cwd,
                          const std::optional<std::string>& stdin_text = std::nullopt,
                          int timeout_seconds = 0) {
    eco_test::CapturedRun run =
        eco_test::runCaptured(argv, extra_env, cwd, stdin_text, timeout_seconds);
    ProcResult r;
    r.exit_code = run.exitCode;
    r.term_signal = run.timedOut ? 0 : run.termSignal;
    r.timed_out = run.timedOut;
    r.max_rss_kib = run.maxRssKiB;
    r.output = std::move(run.output);
    return r;
}

/// The outcome of one test, with what the result line, the results file and the summary show.
struct TestResult {
    std::string display_name;
    bool passed = false;
    bool skipped = false;           ///< Not run, because the JIT suite's MLIR is missing. See `jit_suite_mlir`.
    bool startup_failure = false;   ///< `eco-run` ended, not by the time limit, and left no ready file.
    std::string failure_reason;     ///< One line. For a skipped test, why it was skipped.
    std::string failure_detail;     ///< More about the failure, such as the end of the output.
    std::string xfail_note;         ///< Not empty: the pass is an expected failure, and this describes it.
    /// `status_of` the run, or "-" for a run step that did not run or that ended in a bad directive.
    std::string native_status = "-", eco_run_status = "-";
    long eco_run_rss_kib = -1;      ///< `ProcResult::max_rss_kib` of the `eco-run` run.
    /// The seconds that each step took, or -1 for a step that did not run or, for the two run steps, that ended in a
    /// bad directive.
    double compile_s = -1, lower_s = -1, run_s = -1, eco_run_s = -1;
};

/// Returns the seconds that have passed since `start`.
double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

/// Returns the contents of the file at `path`, or nullopt if it cannot be opened.
std::optional<std::string> slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

/// Returns `s`, or if it has more than `cap` bytes, its last `cap` bytes after a line that says so.
std::string truncated_tail(const std::string& s, std::size_t cap = 4096) {
    if (s.size() <= cap) return s;
    return "... (truncated) ...\n" + s.substr(s.size() - cap);
}

/// Returns whether `ECO_E2E_DEV_MODE` asks for dev mode, which is when it is set, not empty and not `0`.
///
/// The programs are then compiled without `--optimize`, and lowered and run at -O0, as `eco make` builds them in its
/// dev mode. The MLIR that the JIT suite left behind does not record its mode, so with `--mlir-from=jit` that suite
/// should have run in the same mode.
bool e2eDevMode() {
    const char* e = std::getenv("ECO_E2E_DEV_MODE");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// Compiles the test with the Stage 3 compiler, writing the MLIR to `mlir_out`, and returns the compiler's status and
/// output.
ProcResult compile_to_mlir(const TestCase& tc, const std::string& mlir_out) {
    // A build directory for each test, so that compiles running at once do not share the files they write.
    const std::string builddir = "aot_e2e_" + tc.stem;

    // The eco packages that the compiler is to read from this repository. Each test package gets eco/kernel, but these
    // two get eco/system and eco/experimental in its place.
    static const std::set<std::string> kEcoSystemPackages = {"eco-system", "eco-elm-explorations"};
    const bool ecoSystem = kEcoSystemPackages.count(tc.package_name) != 0;
    const std::string local_package =
        ecoSystem
            ? std::string("--local-package=eco/system=") + ECO_SYSTEM_DIR
            : std::string("--local-package=eco/kernel=") + ECO_KERNEL_DIR;

    // The script gives node a big stack, which the widest generated programs need.
    std::vector<std::string> argv = {
        "sh", "-c", kNodeBigStackScript, "sh",
        ECO_BOOT_2_RUNNER,
        "make",
        std::string("--builddir=") + builddir,
        "--kernel-package", "eco/compiler",
        local_package,
    };
    if (ecoSystem)
        argv.push_back(std::string("--local-package=eco/experimental=") + ECO_EXPERIMENTAL_DIR);
    if (tc.package_name == "eco-divergence")
        argv.push_back(std::string("--local-package=eco/system=") + ECO_SYSTEM_DIR);
    if (tc.package_name == "eco-elm-explorations")
        argv.push_back(std::string("--local-package=eco/test=") + ECO_TEST_PACKAGE_DIR);
    // Optimized mode refuses `Debug`, which the tests print with, unless `--debug` is given. Dev mode allows it.
    if (!e2eDevMode()) {
        argv.push_back("--optimize");
        argv.push_back("--debug");
    }
    argv.push_back(std::string("--output=") + mlir_out);
    argv.push_back(tc.elm_file);
    std::vector<std::string> env = {
        "NODE_OPTIONS=--max-old-space-size=12000",
    };
    return spawn_capture(argv, env, tc.aot_shadow);
}

/// Lowers the MLIR file `mlir_in` to `elf_out` with `eco-boot-native`, run in `cwd`, and returns its status and
/// output. On Linux, a name that ends in `.so` makes `elf_out` a shared library.
ProcResult lower_to_elf(const std::string& mlir_in, const std::string& elf_out,
                        const std::string& cwd) {
    std::vector<std::string> argv = {
        ECO_BOOT_NATIVE,
        mlir_in,
        "-o", elf_out,
    };
    if (e2eDevMode())
        argv.push_back("-O=0");
    if (const char* extra = std::getenv("ECO_AOT_EXTRA_FLAGS")) {
        std::istringstream iss(extra);
        std::string tok;
        while (iss >> tok)
            argv.push_back(tok);
    }
    return spawn_capture(argv, {}, cwd);
}

/// Runs a program after changing what a test's directives ask for in its environment. This is the runner started by
/// itself, as `<self> --exec-wrapped <fsize|-> <delay-ms|-> [UNSET...] -- <prog> [args...]`.
///
/// It serves `-- UNSETENV:`, `-- RLIMIT-FSIZE:` and `-- STDIN-DELAY-MS:`. The variables named by UNSET are removed.
/// `fsize` becomes the limit on the size of a file the program writes, with `SIGXFSZ` ignored, so that a write past
/// it fails and does not kill the program. With a delay, stdin becomes a pipe that stays empty for that many
/// milliseconds and then delivers this process's own stdin. A `-` leaves the limit or the stdin alone.
///
/// The process then becomes `<prog>`, which must be a path, so whoever waits for it sees the program's own status. If
/// that is not possible it prints the reason on stderr and returns 127.
int exec_wrapped(int argc, char** argv) {
    auto fail = [&](const std::string& what) {
        std::cerr << "aot-e2e --exec-wrapped: " << what << "\n";
        return 127;
    };
    if (argc < 6) return fail("usage: --exec-wrapped <fsize|-> <delay-ms|-> [UNSET...] -- <prog> [args...]");
    const std::string fsize = argv[2], delay = argv[3];
    int i = 4;
    for (; i < argc && std::string(argv[i]) != "--"; ++i) ::unsetenv(argv[i]);
    if (i + 1 >= argc) return fail("no program after --");
    char** prog = argv + i + 1;
    if (fsize != "-") {
        std::signal(SIGXFSZ, SIG_IGN);
        struct rlimit rl;
        rl.rlim_cur = rl.rlim_max = static_cast<rlim_t>(std::stoll(fsize));
        if (::setrlimit(RLIMIT_FSIZE, &rl) != 0) return fail(std::string("setrlimit: ") + std::strerror(errno));
    }
    if (delay != "-") {
        // A process in the background feeds the pipe. The shell that starts it exits at once and is waited for here,
        // so that the program does not find itself with a child it never started.
        int p[2];
        if (::pipe(p) != 0) return fail(std::string("pipe: ") + std::strerror(errno));
        char secs[32];
        std::snprintf(secs, sizeof(secs), "%lld.%03lld", std::stoll(delay) / 1000, std::stoll(delay) % 1000);
        const char* shArgv[] = {"sh", "-c", "exec 3<&0; (sleep \"$1\"; exec cat <&3) & exit 0",
                                "sh", secs, nullptr};
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, p[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, p[0]);
        posix_spawn_file_actions_addclose(&fa, p[1]);
        pid_t pid = 0;
        int rc = posix_spawn(&pid, "/bin/sh", &fa, nullptr, const_cast<char**>(shArgv), environ);
        posix_spawn_file_actions_destroy(&fa);
        if (rc != 0) return fail(std::string("posix_spawn(/bin/sh): ") + std::strerror(rc));
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        ::close(p[1]);
        if (::dup2(p[0], STDIN_FILENO) < 0) return fail(std::string("dup2: ") + std::strerror(errno));
        ::close(p[0]);
    }
    ::execv(prog[0], prog);
    return fail(std::string("exec ") + prog[0] + ": " + std::strerror(errno));
}

/// The command of one program run.
struct RunSpec {
    std::vector<std::string> cmd;        ///< The program and its arguments.
    int timeoutSeconds = 0;              ///< 0 for no limit.
    std::vector<std::string> extraEnv;   ///< `NAME=value` entries for this child only.
};

/// Runs `spec.cmd` in `cwd` under the directives of the source `src`, and returns the program's own status and output.
///
/// The environment gets `spec.extraEnv`, the flags of a stress program in `ECO_AOT_FLAGS_JSON`, a TCP port that was
/// free a moment ago in `ECO_TEST_PORT` if one was found, and the `-- ENV:` entries. The other directives about the
/// child go through `exec_wrapped`. Throws `std::runtime_error` if one of the directives it reads is malformed, before
/// anything is run. It does not read `-- EXIT:` or the CHECK lines.
ProcResult run_program(const RunSpec& spec, const std::string& cwd, const std::string& src,
                       const std::optional<std::string>& stdin_text) {
    std::vector<std::string> env = spec.extraEnv;
    if (uses_stress_flags(src)) env.push_back("ECO_AOT_FLAGS_JSON=" + stress_flags_json());
    std::vector<std::pair<std::string, std::string>> known;
    const int port = eco_test::pickFreeTcpPort();
    if (port > 0) {
        env.push_back(eco_test::testPortEnvEntry(port));
        known.push_back({"ECO_TEST_PORT", std::to_string(port)});
    }
    for (const auto& kv : eco_test::resolveEnvDirectives(src, known))
        env.push_back(kv.first + "=" + kv.second);
    const auto unset = eco_test::extractUnsetenvDirectives(src);
    const auto fsize = eco_test::extractRlimitFsizeDirective(src);
    const auto delay = eco_test::extractStdinDelayMsDirective(src);
    // This runner does not count boxed numbers. These two are parsed only so that a malformed `-- BOXES:` line fails
    // the test here too.
    (void)eco_test::extractBoxesDirective(src);
    (void)eco_test::xfailBoxesReason(src);
    std::vector<std::string> argv = spec.cmd;
    if (!unset.empty() || fsize || delay) {
        argv = {eco_test::selfExePath(), "--exec-wrapped",
                fsize ? std::to_string(*fsize) : "-", delay ? std::to_string(*delay) : "-"};
        argv.insert(argv.end(), unset.begin(), unset.end());
        argv.push_back("--");
        argv.insert(argv.end(), spec.cmd.begin(), spec.cmd.end());
    }
    ProcResult p = spawn_capture(argv, env, cwd, stdin_text, spec.timeoutSeconds);
    p.port = port > 0 ? port : 0;
    return p;
}

/// Runs the lowered test at `elf_path`, under `aot-port-host` if it needs one, as `run_program` does.
ProcResult run_elf(const std::string& elf_path, const std::string& cwd,
                   const std::string& src,
                   const std::optional<std::string>& stdin_text,
                   int timeout_seconds = 0) {
    RunSpec spec;
    spec.cmd = { elf_path };
    if (needs_port_host(src)) spec.cmd = { ECO_AOT_PORT_HOST, elf_path };
    spec.timeoutSeconds = timeout_seconds;
    return run_program(spec, cwd, src, stdin_text);
}

/// Returns how a run ended, as the results file shows it: `timeout`, `signal:<n>` or `exit:<n>`.
std::string status_of(const ProcResult& p) {
    if (p.timed_out) return "timeout";
    if (p.term_signal != 0) return "signal:" + std::to_string(p.term_signal);
    return "exit:" + std::to_string(p.exit_code);
}

/// Returns the number of seconds in the environment variable `name`, or `fallback` if it is unset or is not a
/// positive number. Text after the number is ignored.
int env_seconds(const char* name, int fallback) {
    const char* e = std::getenv(name);
    if (!e || !*e) return fallback;
    const int v = std::atoi(e);
    return v > 0 ? v : fallback;
}

/// What the test's directives say about one run.
struct CheckVerdict {
    bool ran = false;          ///< The run was judged. If false, `apply_xfail` does nothing.
    bool passed = false;
    std::string who;           ///< What ran, for messages: "ELF" or "eco-run".
    std::string reason, detail, xfail_note;   ///< As in `TestResult`.
};

/// Judges a run that ended by itself or by a signal, by the directives of the source `src`. `who` names the run in the
/// messages.
///
/// A signal is a failure. Then the exit status must be the one in `-- EXIT:`, if the test has that directive. Without
/// it the status is ignored, because many test programs return a view from `main` and give the status no meaning. A
/// test with no CHECK pattern then passes. That includes a program that could not be started, which has status 127.
/// Otherwise all patterns must hold, in any order, as in the JIT harness. Throws `std::runtime_error` if it reads a
/// malformed `-- EXIT:` or an unsupported CHECK variant. The CHECK lines are not read after a signal or a wrong status.
CheckVerdict judge_run(const std::string& src, const ProcResult& p, const char* who) {
    CheckVerdict v;
    v.ran = true;
    v.who = who;
    if (p.term_signal != 0) {
        v.reason = std::string(who) + " crashed (signal " + std::to_string(p.term_signal) + ")";
        v.detail = truncated_tail(p.output);
        return v;
    }
    const std::optional<int> expected_exit = eco_test::extractExitDirective(src);
    if (expected_exit && p.exit_code != *expected_exit) {
        v.reason = std::string(who) + " exited with status " + std::to_string(p.exit_code) +
                   ", expected " + std::to_string(*expected_exit) + " (-- EXIT:)";
        v.detail = std::string("Captured ") + who + " output:\n" + truncated_tail(p.output);
        return v;
    }
    auto patterns = eco_test::extractCheckPatterns(src, "-- CHECK:", "-- CHECK-NOT:");
    if (patterns.empty()) {
        v.passed = true;
        return v;
    }
    std::string err = eco_test::verifyPatterns(p.output, patterns, eco_test::CheckOrder::Unordered);
    if (!err.empty()) {
        v.reason = err;
        std::ostringstream d;
        d << who << " exited with status " << p.exit_code << "\n"
          << "Captured " << who << " output:\n" << truncated_tail(p.output);
        v.detail = d.str();
        return v;
    }
    v.passed = true;
    return v;
}

/// Applies the test's `-- XFAIL-NATIVE:` directive, if it has one, to the verdict on a run that was judged.
///
/// A failure becomes a pass with a note. A pass becomes a failure, so that the directive is removed once the test
/// works. Where `v.ran` is false, as after a timeout or a failure of `eco-run` itself, nothing changes.
void apply_xfail(const TestCase& tc, CheckVerdict& v) {
    if (!tc.xfail_reason || !v.ran) return;
    if (!v.passed) {
        v.passed = true;
        v.xfail_note = "XFAIL: " + *tc.xfail_reason + " -- " + v.reason;
        v.reason.clear();
        v.detail.clear();
    } else {
        v.passed = false;
        v.reason = v.who == "ELF"
            ? "XPASS: the test passes natively; remove its -- XFAIL-NATIVE line"
            : "XPASS: the test passes under " + v.who + "; remove its -- XFAIL-NATIVE line";
    }
}

/// One run of a test under `eco-run`, and the verdict on it.
struct EcoRunOutcome {
    ProcResult p;
    /// `ran` is false after a timeout, a failure of `eco-run` itself, or a failure of `--require-hot`.
    CheckVerdict verdict;
    bool startup_failure = false;   ///< As in `TestResult`.
};

/// What the unit log of one `eco-run` child says about tiering.
struct HotCheck {
    /// `Exempt` means that the program had no unit that could be tiered.
    enum class Kind { Pass, Exempt, Fail } kind = Kind::Fail;
    std::string reason;   ///< Empty for `Pass`.
};

/// Checks `events`, the text of the `.events.csv` file of a program's unit log, for signs of tier-1 code.
///
/// A program whose first log line says `tier_eligible=0` is exempt. Any other must have a `tier-check` row, which
/// `eco-run` writes at exit when tiering is on. The row is read in one of two ways:
///
/// - If `sync` is true, the run was in sync mode (`ECO_RUN_TIER_TEST_SYNC=1`), where a unit should be at tier 1 by its
///   first call. At least one first call must have got tier-1 code (`entries`), and none tier-0 code
///   (`first_calls_tier0`).
/// - Otherwise at least one unit must have been put in place at tier 1 (`published`). This does not show that its
///   code was called.
///
/// The log's rows with the outcome `hot` do not count, since they too say only that a unit was put in place.
HotCheck require_hot_check(const std::string& events, bool sync) {
    HotCheck c;
    const std::string first = events.substr(0, events.find('\n'));
    const size_t eligible = first.find(" tier_eligible=");
    if (eligible != std::string::npos && first.compare(eligible + 15, 1, "0") == 0 &&
        (eligible + 16 == first.size() || first[eligible + 16] < '0' || first[eligible + 16] > '9')) {
        c.kind = HotCheck::Kind::Exempt;
        c.reason = "tier leg: no eligible unit";
        return c;
    }
    const std::string key = "\n-5,tier-check,";
    const size_t at = events.find(key);
    if (at == std::string::npos) {
        c.reason = "tier leg: no tier-check row (tiering did not run)";
        return c;
    }
    const std::string row = events.substr(at + 1, events.find('\n', at + 1) - at - 1);
    auto field = [&row](const char* name) -> long long {
        const std::string k = std::string(name) + "=";
        size_t p = row.find(k);
        // The name must not be the end of a longer one, so it must follow a comma or a blank.
        while (p != std::string::npos && p > 0 && row[p - 1] != ',' && row[p - 1] != ' ')
            p = row.find(k, p + 1);
        if (p == std::string::npos) return -1;
        return std::strtoll(row.c_str() + p + k.size(), nullptr, 10);
    };
    const long long entries = field("entries"), tier0 = field("first_calls_tier0"),
                    published = field("published");
    if (sync) {
        if (entries >= 1 && tier0 == 0) {
            c.kind = HotCheck::Kind::Pass;
        } else {
            c.reason = "tier leg: tier-1 code did not run (" + std::to_string(entries) +
                       " entries, " + std::to_string(tier0) + " first calls at tier 0)";
        }
    } else if (published >= 1) {
        c.kind = HotCheck::Kind::Pass;
    } else {
        c.reason = "tier leg: no Hot unit";
    }
    return c;
}

/// Guards `g_hot_notes` while the worker threads run.
std::mutex g_hot_notes_mutex;
/// One line for each program that `--require-hot` exempted, or could not check because a signal ended it. The summary
/// prints them.
std::vector<std::string> g_hot_notes;

/// Returns the `eco-run` command for the MLIR file `mlir`, with `program_path` as the program's name and `ready` as the
/// ready file.
///
/// The forwarded flags come after the runner's own level, because in `eco-run` the last level given wins.
std::vector<std::string> eco_run_command(const Args& args, const std::string& program_path,
                                         const std::string& ready, const std::string& mlir) {
    std::vector<std::string> cmd = { args.ecoRun, e2eDevMode() ? "-O0" : "-O2",
                                     "--program-name=" + program_path, "--ready-file=" + ready };
    cmd.insert(cmd.end(), args.ecoRunFlags.begin(), args.ecoRunFlags.end());
    cmd.push_back(mlir);
    return cmd;
}

/// Runs the MLIR file `mlir` under `eco-run` and judges the run. The program's output, the ready file and the unit log
/// go to `run_dir`.
///
/// The ready file decides whose failure it is. If it holds "ready", the program is judged by its directives. If it
/// holds "failed", `eco-run` failed after the program had started. If it is missing, `eco-run` is taken to have ended
/// before that, which is a start-up failure. A timeout is a failure whatever the file holds.
///
/// With `--require-hot`, a program that was started and that no signal ended must also pass `require_hot_check`. If
/// it does not, that failure replaces the verdict of the directives, and `-- XFAIL-NATIVE:` does not apply to it.
/// Throws `std::runtime_error` on a malformed directive or an unsupported CHECK variant that it reads.
EcoRunOutcome run_eco_run(const Args& args, const TestCase& tc, const std::string& src,
                          const std::optional<std::string>& stdin_text, const fs::path& mlir,
                          const fs::path& bin_dir, const fs::path& run_dir) {
    EcoRunOutcome o;
    const std::string program_path = (bin_dir / tc.stem).string();   // Only a name. This runner makes no file there.
    const std::string ready = (run_dir / (tc.stem + ".eco-run.ready")).string();
    std::error_code ignore;
    fs::remove(ready, ignore);
    RunSpec spec;
    spec.cmd = eco_run_command(args, program_path, ready, mlir.string());
    spec.timeoutSeconds = env_seconds("ECO_RUN_E2E_TIMEOUT_SECONDS", 600);
    const std::string ulog = (run_dir / (tc.stem + ".ulog")).string();
    if (args.requireHot) {
        for (const char* ext : {".events.csv", ".plan.csv", ".functions.csv", ".code.csv", ".objects.csv", ".hot.csv"})
            fs::remove(ulog + ext, ignore);
        spec.extraEnv.push_back("ECO_RUN_UNIT_LOG=" + ulog);
    }
    o.p = run_program(spec, tc.aot_shadow, src, stdin_text);
    std::ofstream(run_dir / (tc.stem + ".eco-run.out"), std::ios::binary) << o.p.output;
    const std::optional<std::string> ready_text = slurp(ready);

    CheckVerdict& v = o.verdict;
    v.who = "eco-run";
    const std::string captured = "Captured eco-run output:\n" + truncated_tail(o.p.output);
    if (o.p.timed_out) {
        v.reason = "eco-run timed out after " + std::to_string(spec.timeoutSeconds) +
                   " s (guest started: " + (ready_text ? "yes" : "no") + ")";
        v.detail = captured;
        return o;
    }
    if (ready_text && *ready_text == "ready\n") {
        o.verdict = judge_run(src, o.p, "eco-run");
        if (args.requireHot) {
            // The row that is checked is written at exit, which a signal skips.
            if (o.p.term_signal != 0) {
                std::lock_guard<std::mutex> lock(g_hot_notes_mutex);
                g_hot_notes.push_back("tier leg: not checked (ended by signal " +
                                      std::to_string(o.p.term_signal) + "): " + tc.display_name);
                return o;
            }
            const char* sync = std::getenv("ECO_RUN_TIER_TEST_SYNC");
            const HotCheck c = require_hot_check(slurp(ulog + ".events.csv").value_or(""),
                                                 sync && std::string(sync) == "1");
            if (c.kind == HotCheck::Kind::Exempt) {
                std::lock_guard<std::mutex> lock(g_hot_notes_mutex);
                g_hot_notes.push_back(c.reason + ": " + tc.display_name);
            } else if (c.kind == HotCheck::Kind::Fail) {
                o.verdict = CheckVerdict();
                o.verdict.who = "eco-run";
                o.verdict.reason = c.reason;
                o.verdict.detail = captured;
            }
        }
        return o;
    }
    if (ready_text && *ready_text == "failed\n") {
        v.reason = o.p.term_signal == 0 && o.p.exit_code == 125
            ? std::string("eco-run failed after the guest started (exit 125)")
            : "ready file says failed but eco-run ended with " + status_of(o.p) + " (contract: 125)";
        v.detail = captured;
        return o;
    }
    if (ready_text) {
        v.reason = "ready file is neither \"ready\\n\" nor \"failed\\n\"";
        v.detail = captured;
        return o;
    }
    o.startup_failure = true;
    if (o.p.term_signal != 0)
        v.reason = "eco-run died before the guest started (signal " + std::to_string(o.p.term_signal) + ")";
    else if (o.p.exit_code == 125)
        v.reason = "eco-run start-up failure (exit 125)";
    else
        v.reason = "eco-run exited " + std::to_string(o.p.exit_code) + " before the guest started (contract: 125)";
    v.detail = captured;
    return o;
}

/// Returns the path of the MLIR that the JIT end-to-end suite wrote for the test, or "" with the reason in `r`.
///
/// If the file is missing, `r` becomes a skip under `--filter`, since the suite may have been filtered too, and
/// otherwise a failure. A file older than the test's source is a failure either way. Only that one source file is
/// compared: a change to a module it imports, or to the compiler, is not noticed.
std::string jit_suite_mlir(const Args& args, const TestCase& tc, TestResult& r) {
    const fs::path mlir =
        fs::path(BUILD_DIR) / "test" / tc.package_name / "eco-stuff" / "mlir" / (tc.stem + ".mlir");
    std::error_code ec;
    const bool missing = !fs::exists(mlir, ec);
    if (missing && !args.filter.empty()) {
        r.skipped = true;
        r.failure_reason = "JIT-SUITE: not compiled by the filtered test run";
        return "";
    }
    if (missing || fs::last_write_time(tc.elm_file, ec) > fs::last_write_time(mlir, ec)) {
        r.failure_reason = "no current JIT-suite MLIR: run build/test/test first";
        r.failure_detail = mlir.string();
        return "";
    }
    return mlir.string();
}

/// Copies the reason of the failure `v` into `r`, with `prefix` before it, and adds its detail to what `r` has.
void take_failure(TestResult& r, const CheckVerdict& v, const char* prefix) {
    r.failure_reason = std::string(prefix) + v.reason;
    if (r.failure_detail.empty()) r.failure_detail = v.detail;
    else if (!v.detail.empty()) r.failure_detail += "\n" + v.detail;
}

/// Runs one test through all its steps and returns the result.
///
/// The MLIR and the executable or library that its own steps are to make are deleted first, so that none is left from
/// an earlier run. A failed compile or lowering ends the test, and `-- XFAIL-NATIVE:` does not apply to it. Worker
/// threads call this at once, for different tests.
///
/// It throws `std::filesystem::filesystem_error` if an output directory cannot be made and, with the aot engine,
/// `std::runtime_error` if `judge_run` reads an unsupported CHECK variant. Nothing catches either, so the runner ends.
TestResult run_one_unmarked(const TestCase& tc, const Args& args) {
    TestResult r;
    r.display_name = tc.display_name;

    if (!tc.directive_error.empty()) {
        r.failure_reason = "bad test directive: " + tc.directive_error;
        return r;
    }

    const bool from_jit = args.mlirFrom == MlirFrom::Jit;
    fs::path mlir_dir = fs::path(tc.aot_shadow) / "eco-stuff" / "mlir";
    fs::path bin_dir  = fs::path(tc.aot_shadow) / "aot-bin";
    fs::path run_dir  = fs::path(tc.aot_shadow) / "run-out";
    if (!from_jit) fs::create_directories(mlir_dir);
    fs::create_directories(bin_dir);
    fs::create_directories(run_dir);

    auto src = slurp(tc.elm_file);
    if (!src) {
        r.failure_reason = "Failed to read source file " + tc.elm_file;
        return r;
    }
    const std::string elf_out  = (bin_dir / (tc.port_host ? tc.stem + ".so" : tc.stem)).string();
    const std::string out_log  = (run_dir / (tc.stem + ".out")).string();

    // Parsed here so that a malformed `-- EXIT:` fails the test before the slow steps.
    try {
        (void)eco_test::extractExitDirective(*src);
    } catch (const std::exception& e) {
        r.failure_reason = e.what();
        return r;
    }
    const std::optional<std::string> stdin_text = eco_test::extractStdinDirective(*src);

    std::error_code ignore;
    fs::remove(elf_out, ignore);
    fs::remove(out_log, ignore);

    std::string mlir;
    if (from_jit) {
        mlir = jit_suite_mlir(args, tc, r);
        if (mlir.empty()) return r;
    } else {
        mlir = (mlir_dir / (tc.stem + ".mlir")).string();
        fs::remove(mlir, ignore);
        const auto t0 = std::chrono::steady_clock::now();
        ProcResult p = compile_to_mlir(tc, mlir);
        r.compile_s = seconds_since(t0);
        if (p.exit_code != 0 || !fs::is_regular_file(mlir)) {
            r.failure_reason = "Elm->MLIR failed (exit " + std::to_string(p.exit_code) + ")";
            r.failure_detail = truncated_tail(p.output);
            return r;
        }
    }

    if (args.engine == Engine::EcoRun) {
        const auto t0 = std::chrono::steady_clock::now();
        EcoRunOutcome o;
        try {
            o = run_eco_run(args, tc, *src, stdin_text, mlir, bin_dir, run_dir);
        } catch (const std::exception& e) {
            r.failure_reason = std::string("bad test directive: ") + e.what();
            return r;
        }
        r.eco_run_s = seconds_since(t0);
        r.eco_run_status = status_of(o.p);
        r.eco_run_rss_kib = o.p.max_rss_kib;
        r.startup_failure = o.startup_failure;
        apply_xfail(tc, o.verdict);
        if (!o.verdict.passed) {
            take_failure(r, o.verdict, "");
            return r;
        }
        r.xfail_note = o.verdict.xfail_note;
        r.passed = true;
        return r;
    }

    {
        const auto t0 = std::chrono::steady_clock::now();
        ProcResult p = lower_to_elf(mlir, elf_out, tc.aot_shadow);
        r.lower_s = seconds_since(t0);
        if (p.exit_code != 0 || !fs::is_regular_file(elf_out)) {
            r.failure_reason = "MLIR->ELF failed (exit " + std::to_string(p.exit_code) + ")";
            r.failure_detail = truncated_tail(p.output);
            return r;
        }
    }

    ProcResult native;
    {
        const auto t0 = std::chrono::steady_clock::now();
        try {
            native = run_elf(elf_out, tc.aot_shadow, *src, stdin_text, 0);
            r.run_s = seconds_since(t0);
        } catch (const std::exception& e) {
            r.failure_reason = std::string("bad test directive: ") + e.what();
            return r;
        }
        std::ofstream(out_log) << native.output;
    }
    r.native_status = status_of(native);
    CheckVerdict nv = judge_run(*src, native, "ELF");
    apply_xfail(tc, nv);
    if (!nv.passed) {
        take_failure(r, nv, "");
        return r;
    }
    r.xfail_note = nv.xfail_note;
    r.passed = true;
    return r;
}

/// Runs one test, as `run_one_unmarked` does.
TestResult run_one(const TestCase& tc, const Args& args) {
    return run_one_unmarked(tc, args);
}

/// Returns how many tests to run at once when nothing sets it: the number of cores, or 4 if that is unknown, and at
/// most 8 for the eco-run engine.
///
/// Each `eco-run` has compile threads of its own and keeps its program's module in memory for the whole run.
/// `parse_args` limits the result to 16.
int default_jobs(Engine engine) {
    unsigned int cores = std::thread::hardware_concurrency();
    int jobs = cores > 0 ? static_cast<int>(cores) : 4;
    if (engine != Engine::Aot) jobs = std::min(jobs, 8);
    return jobs;
}

/// Returns whether `w` may be forwarded to `eco-run`: it must start with `-`, and not be `--`, the ready file or the
/// program name, which the runner sets itself, or `--delete-input`, which would delete MLIR that the runner keeps.
bool forwarded_flag_allowed(const std::string& w) {
    if (w.empty() || w[0] != '-' || w == "--") return false;
    if (w.rfind("--ready-file=", 0) == 0 || w.rfind("--program-name=", 0) == 0) return false;
    return w != "--delete-input";
}

/// Returns the options from the command line and the environment, after printing on stderr what is wrong with them.
///
/// A value that is found to be bad here sets `bad`. A number of jobs that is not positive is not reported, the program
/// that `--eco-run=` names is left to `preflight`, and the file that `--list-file=` names is opened by `main`. An
/// argument that is not recognised, or `--filter` or `--jobs` as the last argument with no value, sets `help`. The
/// variables for `eco-run` are read only for that engine, except `ECO_RUN_E2E_REQUIRE_HOT`, whose value `1` is an error
/// with the aot engine.
Args parse_args(int argc, char** argv) {
    Args a;
    std::string engine = "aot", mlir_from = "compile";
    for (int i = 1; i < argc; ++i) {
        std::string s = argv[i];
        if (s == "--help" || s == "-h") {
            a.help = true;
        } else if (s == "--list") {
            a.list = true;
        } else if (s == "--filter" && i + 1 < argc) {
            a.filter = argv[++i];
        } else if (s.rfind("--filter=", 0) == 0) {
            a.filter = s.substr(9);
        } else if (s == "--jobs" && i + 1 < argc) {
            a.jobs = std::atoi(argv[++i]);
        } else if (s.rfind("--jobs=", 0) == 0) {
            a.jobs = std::atoi(s.c_str() + 7);
        } else if (s.rfind("--engine=", 0) == 0) {
            engine = s.substr(9);
        } else if (s.rfind("--mlir-from=", 0) == 0) {
            mlir_from = s.substr(12);
        } else if (s.rfind("--eco-run=", 0) == 0) {
            a.ecoRunFlag = s.substr(10);
        } else if (s.rfind("--eco-run-flag=", 0) == 0) {
            const std::string f = s.substr(15);
            if (!forwarded_flag_allowed(f)) {
                std::cerr << "[eco-run-e2e] --eco-run-flag: '" << f
                          << "' is not allowed (the runner sets it)\n";
                a.bad = true;
            }
            a.ecoRunFlags.push_back(f);
        } else if (s.rfind("--list-file=", 0) == 0) {
            a.listFile = s.substr(12);
        } else if (s.rfind("--tag=", 0) == 0) {
            a.tag = s.substr(6);
        } else if (s == "--require-hot") {
            a.requireHot = true;
        } else {
            std::cerr << "Unknown arg: " << s << "\n";
            a.help = true;
        }
    }
    if (engine == "aot") a.engine = Engine::Aot;
    else if (engine == "eco-run") a.engine = Engine::EcoRun;
    else {
        std::cerr << "[eco-run-e2e] --engine=" << engine << ": expected aot or eco-run\n";
        a.bad = true;
    }
    if (mlir_from == "compile") a.mlirFrom = MlirFrom::Compile;
    else if (mlir_from == "jit") a.mlirFrom = MlirFrom::Jit;
    else {
        std::cerr << "[eco-run-e2e] --mlir-from=" << mlir_from << ": expected compile or jit\n";
        a.bad = true;
    }
    if (a.mlirFrom == MlirFrom::Jit && a.engine == Engine::Aot) {
        std::cerr << "[eco-run-e2e] --mlir-from=jit needs --engine=eco-run\n";
        a.bad = true;
    }
    if (const char* e = std::getenv("ECO_RUN_E2E_REQUIRE_HOT"); e && std::string(e) == "1")
        a.requireHot = true;
    if (a.requireHot && a.engine == Engine::Aot) {
        std::cerr << "[eco-run-e2e] --require-hot needs --engine=eco-run\n";
        a.bad = true;
    }
    if (a.engine != Engine::Aot) {
        if (const char* extra = std::getenv("ECO_RUN_EXTRA_FLAGS")) {
            std::istringstream iss(extra);
            std::string w;
            while (iss >> w) {
                if (!forwarded_flag_allowed(w)) {
                    std::cerr << "[eco-run-e2e] ECO_RUN_EXTRA_FLAGS: '" << w
                              << "' is not allowed (the runner sets it)\n";
                    a.bad = true;
                }
                a.ecoRunFlags.push_back(w);
            }
        }
        if (const char* e = std::getenv("ECO_RUN"); e && *e) {
            a.ecoRun = fs::absolute(e).string();
            a.ecoRunFromEnv = true;
            if (!is_executable_file(a.ecoRun)) {
                std::cerr << "[eco-run-e2e] ECO_RUN: '" << e << "' is not an executable file\n";
                a.bad = true;
            }
        } else if (!a.ecoRunFlag.empty()) {
            a.ecoRun = fs::absolute(a.ecoRunFlag).string();
        }
        if (a.tag.empty()) {
            if (const char* t = std::getenv("ECO_RUN_E2E_TAG")) a.tag = t;
        }
    }
    if (const char* env = std::getenv("AOT_E2E_JOBS")) {
        int v = std::atoi(env);
        if (v > 0) a.jobs = v;
    }
    if (a.jobs <= 0) a.jobs = default_jobs(a.engine);
    if (a.jobs < 1) a.jobs = 1;
    if (a.jobs > 16) a.jobs = 16;
    return a;
}

/// Prints the usage text on stdout, with `prog` as the runner's name.
void print_help(const char* prog) {
    std::cout
        << "Usage: " << prog << " [--filter <pat>] [--jobs <N>] [--list] [--engine=aot|eco-run]\n"
        << "       [--mlir-from=compile|jit] [--eco-run=<path>] [--eco-run-flag=<flag>]...\n"
        << "       [--list-file=<path>] [--tag=<name>] [--require-hot]\n"
        << "       " << prog << " --self-test\n"
        << "\n"
        << "Compiles each Elm E2E test via Stage 3's eco-boot-2.js, lowers to\n"
        << "native ELF via eco-boot-native, runs the binary, and verifies its\n"
        << "stdout against `-- CHECK:` / `-- CHECK-NOT:` patterns. The eco-run engine\n"
        << "runs eco-run on the MLIR instead, judged by the same checks\n"
        << "(plans/eco-run-jit-10-parity-gate.md).\n"
        << "\n"
        << "  --filter <pat>  Only run tests whose display name contains <pat>.\n"
        << "  --jobs <N>      Concurrent tests (default: number of system cores; at most 8\n"
        << "                  for eco-run). Override via AOT_E2E_JOBS or this flag.\n"
        << "  --list          List discovered tests and exit (needs no toolchain).\n"
        << "  --engine=<e>    aot (default): the native ELF; eco-run: eco-run on the MLIR.\n"
        << "  --mlir-from=<s> compile (default): Stage 3 compiles each test; jit: the MLIR\n"
        << "                  the JIT E2E suite wrote (build/test/test), eco-run only.\n"
        << "  --eco-run=<p>   The eco-run binary (ECO_RUN replaces it).\n"
        << "  --eco-run-flag=<f>  One more eco-run flag (repeatable; ECO_RUN_EXTRA_FLAGS adds\n"
        << "                  blank-separated ones after these).\n"
        << "  --list-file=<p> Only the tests named in <p> (<pkg>/<stem> per line, # comments).\n"

        << "  --tag=<name>    Results file results-<engine>[-dev]-<name>.tsv (ECO_RUN_E2E_TAG).\n"
        << "  --require-hot   eco-run: each eco-run child writes a unit log, and a program\n"
        << "                  that ran fails unless tier-1 code ran in it (sync mode,\n"
        << "                  ECO_RUN_TIER_TEST_SYNC=1: at least one entry and no first call at\n"
        << "                  tier 0; else: at least one unit published). A program with no\n"
        << "                  eligible unit is exempt and listed (ECO_RUN_E2E_REQUIRE_HOT=1).\n"
        << "  --self-test     Run the runner's own cases (the level rule, --require-hot) and exit.\n"
        << "  --help          Show this message.\n";
}

/// Runs the cases that test the runner itself, prints one line for each, and returns the exit status: 0 if all pass,
/// else 1. They need no toolchain and start no process.
///
/// Without them a fault in these rules would skip tests, or pass them, unnoticed. The cases check:
///
/// 1. `eco_test::levelDependentReason`: it returns the reason of a `-- LEVEL-DEPENDENT:` line and nothing for a source
///    without one, and throws for a line with no reason and for two lines.
/// 2. `eco_run_at_native_level`, on fourteen combinations of level and tier flags and the value of `ECO_RUN_TIER`.
/// 3. `require_hot_check`, on nine made-up unit logs. In sync mode one passes, and these fail: no entry, a first call
///    at tier 0, `hot` rows without a `tier-check` row, and an empty log. Without sync mode, a published unit passes
///    and none fails. A log with `tier_eligible=0` is exempt, and one with `tier_eligible=10` is not.
///
/// Among what is not tested: the directives other than `-- LEVEL-DEPENDENT:`, `judge_run`, `apply_xfail`, the ready
/// file rules of `run_eco_run`, and the parsing of the command line.
int self_test() {
    int failures = 0;
    // Passes if `got` contains `want_substr`, or is empty where that is empty.
    auto expect = [&](const char* name, const std::string& got, const std::string& want_substr) {
        const bool ok = want_substr.empty() ? got.empty() : got.find(want_substr) != std::string::npos;
        if (ok) {
            std::cout << "PASS self-test/" << name << "\n";
        } else {
            ++failures;
            std::cout << "FAIL self-test/" << name << ": expected "
                      << (want_substr.empty() ? std::string("agreement") : "'" + want_substr + "'")
                      << ", got '" << got << "'\n";
        }
    };
    {
        auto throws = [](const std::string& src) {
            try {
                (void)eco_test::levelDependentReason(src);
            } catch (const std::exception&) {
                return true;
            }
            return false;
        };
        const auto r = eco_test::levelDependentReason("-- LEVEL-DEPENDENT: folds at -O2\n");
        const bool ok = r && *r == "folds at -O2" && !eco_test::levelDependentReason("-- CHECK: x\n") &&
                        throws("-- LEVEL-DEPENDENT:\n") && throws("-- LEVEL-DEPENDENT: a\n-- LEVEL-DEPENDENT: b\n");
        expect("1-level-directive", ok ? std::string() : std::string("parser"), "");
    }
    {
        auto native = [](std::initializer_list<const char*> f, const char* env = "") {
            return eco_run_at_native_level(std::vector<std::string>(f.begin(), f.end()), env);
        };
        const bool ok = native({}) && native({"-O2"}) && native({"-O2", "--tier=on"}) &&
                        native({"--optimize", "--tier=off"}) && native({"--optimize"}, "off") &&
                        native({"--optimize", "-O2"}) && !native({"--optimize"}) &&
                        !native({"--optimize", "--tier=on"}) && !native({"--optimize", "--tier=on"}, "off") &&
                        !native({"-O0", "--tier=on"}) && !native({"-O0"}) && !native({"-O1"}) &&
                        !native({"-O3"}) && !native({"-O2", "--optimize"});
        expect("2-level", ok ? std::string() : std::string("level"), "");
    }
    {
        const std::string head = "# eco-run unit log tier=on tier_hot_ms=0 tier_level=2 tier_threads=2 tier_eligible=3\n"
                                 "unit,trigger,spec\n";
        const std::string hot = "4,tier,,1.0,1.1,1.2,,,2,,none,hot\n";
        auto row = [](const char* kv) { return std::string("-5,tier-check,,1.5,,,,,,,none,") + kv + "\n"; };
        auto got = [](const std::string& events, bool sync) {
            const HotCheck c = require_hot_check(events, sync);
            return c.kind == HotCheck::Kind::Pass ? std::string("pass")
                 : c.kind == HotCheck::Kind::Exempt ? "exempt: " + c.reason : c.reason;
        };
        expect("3a-sync-ran", got(head + hot + row("entries=2 first_calls_tier0=0 published=1"), true), "pass");
        expect("3b-sync-no-entry", got(head + hot + row("entries=0 first_calls_tier0=0 published=1"), true),
               "tier leg: tier-1 code did not run (0 entries, 0 first calls at tier 0)");
        expect("3c-sync-tier0-call", got(head + hot + row("entries=5 first_calls_tier0=1 published=2"), true),
               "tier leg: tier-1 code did not run (5 entries, 1 first calls at tier 0)");
        expect("3d-hot-rows-are-not-evidence", got(head + hot + hot, true),
               "tier leg: no tier-check row (tiering did not run)");
        expect("3e-drain-published", got(head + row("entries=0 first_calls_tier0=0 published=1"), false), "pass");
        expect("3f-drain-none", got(head + row("entries=0 first_calls_tier0=0 published=0"), false),
               "tier leg: no Hot unit");
        const std::string none = "# eco-run unit log tier=on tier_hot_ms=0 tier_level=2 tier_threads=2 tier_eligible=0\n";
        expect("3g-no-eligible-unit", got(none + row("entries=0 first_calls_tier0=0 published=0"), true),
               "exempt: tier leg: no eligible unit");
        expect("3h-ten-eligible-is-not-zero",
               got("# eco-run unit log tier=on tier_eligible=10\n" + row("entries=0 first_calls_tier0=0 published=0"), true),
               "tier leg: tier-1 code did not run (0 entries, 0 first calls at tier 0)");
        expect("3i-empty-log", got("", true), "tier leg: no tier-check row (tiering did not run)");
    }
    std::cout << (failures == 0 ? "self-test: all cases pass\n" : "self-test: FAILED\n");
    return failures == 0 ? 0 : 1;
}

/// Returns the line of the results file for `r`, without a newline. Tabs and line ends in `reason` become blanks.
std::string results_line(const TestResult& r, const char* verdict, const std::string& reason) {
    std::string why = reason;
    for (char& c : why)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return r.display_name + "\t" + verdict + "\t" + r.native_status + "\t" + r.eco_run_status + "\t" + why;
}

}  // namespace

/// Runs the tests that the options select and returns the exit status that the file comment describes.
///
/// The first argument `--exec-wrapped` or `--self-test` selects one of the runner's other two uses.
int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--exec-wrapped") return exec_wrapped(argc, argv);
    if (argc >= 2 && std::string(argv[1]) == "--self-test") return self_test();
    Args args = parse_args(argc, argv);
    if (args.help) { print_help(argv[0]); return args.bad ? 2 : 0; }
    if (args.bad) return 2;

    std::vector<TestCase> cases = discover_all(args);
    std::vector<TestResult> missing_listed;   // Names in the list file that are no test.
    if (!args.listFile.empty()) {
        std::ifstream lf(args.listFile);
        if (!lf) {
            std::cerr << "[eco-run-e2e] cannot read --list-file " << args.listFile << "\n";
            return 2;
        }
        std::set<std::string> listed;
        std::string line;
        while (std::getline(lf, line)) {
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line.erase(hash);
            const size_t b = line.find_first_not_of(" \t\r");
            if (b == std::string::npos) continue;
            const size_t e = line.find_last_not_of(" \t\r");
            listed.insert(line.substr(b, e - b + 1));
        }
        std::set<std::string> found;
        std::vector<TestCase> kept;
        for (auto& c : cases) {
            if (!listed.count(c.display_name)) continue;
            found.insert(c.display_name);
            kept.push_back(std::move(c));
        }
        cases = std::move(kept);
        for (const auto& name : listed) {
            if (found.count(name)) continue;
            if (!args.filter.empty() && name.find(args.filter) == std::string::npos) continue;
            TestResult r;
            r.display_name = name;
            r.failure_reason = "listed test not found (" + args.listFile + ")";
            missing_listed.push_back(r);
        }
    }
    if (!args.filter.empty()) {
        std::vector<TestCase> filtered;
        for (auto& c : cases) {
            if (c.display_name.find(args.filter) != std::string::npos)
                filtered.push_back(std::move(c));
        }
        cases = std::move(filtered);
    }

    if (args.list) {
        for (auto& c : cases) {
            std::cout << c.display_name;
            if (!c.skip_reason.empty()) std::cout << "  (" << c.skip_reason << ")";
            std::cout << "\n";
        }
        std::cout << "\n" << cases.size() << " tests\n";
        return 0;
    }
    if (!preflight(args)) return 2;
    if (cases.empty() && missing_listed.empty()) {
        std::cerr << "no tests matched filter \"" << args.filter << "\"\n";
        return 1;
    }

    const bool eco_run_engine = args.engine != Engine::Aot;
    const std::string root = tree_root(args);
    // Two runs in one tree would overwrite each other's files. The descriptor is left open, so the lock is held until
    // the process ends. The aot engine takes no lock.
    if (eco_run_engine) {
        fs::create_directories(root);
        const std::string lock_path = root + ".runner.lock";
        const int fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0 || ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            std::cerr << "[eco-run-e2e] another run holds " << lock_path
                      << ": never run two test binaries from one build tree at once\n";
            return 2;
        }
        if (std::getenv("ECO_RUN_REPORT_LOWERING")) {
            std::cout << "[eco-run-e2e] ECO_RUN_REPORT_LOWERING ignored (the gate compares output)\n";
            ::unsetenv("ECO_RUN_REPORT_LOWERING");
        }
        // A crash report is output of eco-run and not of the program, and would be matched against the patterns.
        ::setenv("ECO_RUN_CRASH_REPORT", "0", 1);
    }

    // Before the split below, so that no skipped test is chosen as the first compile of its package.
    std::vector<TestCase> skipped;
    {
        std::vector<TestCase> runnable;
        for (auto& c : cases)
            (c.skip_reason.empty() ? runnable : skipped).push_back(std::move(c));
        cases = std::move(runnable);
    }

    prepare_http_server();

    // Deletes what earlier compiles left in the trees of the packages to be tested: every directory in eco-stuff but
    // that of the MLIR files. With --mlir-from=jit nothing is compiled, and nothing is deleted here.
    if (args.mlirFrom == MlirFrom::Compile) {
        std::unordered_set<std::string> seen;
        for (const auto& c : cases) {
            if (!seen.insert(c.aot_shadow).second) continue;
            fs::path eco_stuff = fs::path(c.aot_shadow) / "eco-stuff";
            std::error_code ec;
            if (fs::is_directory(eco_stuff, ec)) {
                for (auto& ent : fs::directory_iterator(eco_stuff, ec)) {
                    if (!ent.is_directory()) continue;
                    const std::string nm = ent.path().filename().string();
                    if (nm != "mlir") {
                        fs::remove_all(ent.path(), ec);
                    }
                }
            }
        }
    }

    // The first test of each package is run alone, one after the other, and the rest at once. The first compile fills
    // the package cache that all compiles share. Compiles that fill it at the same time can fail with "CORRUPT CACHE".
    // With --mlir-from=jit nothing is compiled, and all tests run at once.
    std::vector<TestCase> warmup;
    std::vector<TestCase> rest;
    {
        std::unordered_set<std::string> seen;
        for (auto& c : cases) {
            if (args.mlirFrom == MlirFrom::Compile && seen.insert(c.aot_shadow).second) {
                warmup.push_back(c);
            } else {
                rest.push_back(c);
            }
        }
    }

    std::vector<TestResult> results;
    results.reserve(cases.size() + missing_listed.size());
    std::mutex results_mu;

    const bool show_times = eco_test::showChildTimes();
    // The seconds of compile, lowering and run, such as ` [1.92 + 0.80 + 0.01 s]`, then those of eco-run if it is used.
    auto step_times = [&](const TestResult& r) {
        std::ostringstream t;
        t << std::fixed << std::setprecision(2) << " [" << std::max(r.compile_s, 0.0) << " + "
          << std::max(r.lower_s, 0.0) << " + " << std::max(r.run_s, 0.0);
        if (eco_run_engine) t << " + eco-run " << std::max(r.eco_run_s, 0.0);
        t << " s]";
        return t.str();
    };
    // Prints the result and keeps it for the summary. The worker threads call it too.
    auto emit = [&](const TestResult& r) {
        std::lock_guard<std::mutex> lk(results_mu);
        if (r.passed) {
            std::cout << g_color.green() << "PASS" << g_color.reset()
                      << "  " << r.display_name;
            if (show_times) std::cout << step_times(r);
            if (!r.xfail_note.empty()) {
                std::cout << g_color.dim() << "  (" << r.xfail_note << ")" << g_color.reset();
            }
            std::cout << "\n";
        } else if (r.skipped) {
            std::cout << g_color.dim() << "SKIP  " << r.display_name << "  ("
                      << r.failure_reason << ")" << g_color.reset() << "\n";
        } else {
            std::cout << g_color.red()   << "FAIL" << g_color.reset()
                      << "  " << r.display_name;
            if (show_times) std::cout << step_times(r);
            std::cout << g_color.dim() << "  (" << r.failure_reason << ")"
                      << g_color.reset() << "\n";
            if (!r.failure_detail.empty()) {
                std::cout << g_color.dim() << r.failure_detail
                          << g_color.reset() << "\n";
            }
        }
        std::cout.flush();
        results.push_back(r);
    };

    if (eco_run_engine) {
        std::ostringstream cmd;
        for (const auto& w : eco_run_command(args, "<tree>/<pkg>/aot-bin/<stem>",
                                             "<tree>/<pkg>/run-out/<stem>.eco-run.ready",
                                             "<mlir>"))
            cmd << (cmd.tellp() > 0 ? " " : "") << w;
        std::cout << g_color.bold() << "[eco-run-e2e] engine=" << engine_name(args.engine)
                  << " mlir-from=" << (args.mlirFrom == MlirFrom::Jit ? "jit" : "compile")
                  << " eco-run=" << args.ecoRun << (args.ecoRunFromEnv ? " (ECO_RUN)" : "")
                  << g_color.reset() << "\n"
                  << "[eco-run-e2e] command: " << cmd.str() << "\n";
    }
    std::cout << g_color.bold() << (eco_run_engine ? "[eco-run-e2e] running " : "[aot-e2e] running ")
              << cases.size() << " tests (jobs=" << args.jobs << ", " << skipped.size()
              << " skipped)\n" << g_color.reset();
    for (const auto& tc : skipped) {
        std::cout << g_color.dim() << "SKIP  " << tc.display_name << "  ("
                  << tc.skip_reason << ")" << g_color.reset() << "\n";
    }
    for (const auto& r : missing_listed) emit(r);

    for (const auto& tc : warmup) emit(run_one(tc, args));

    // Largest sources first, as a guess at which tests take longest. A slow test that started last would run on alone
    // while the other workers had nothing to do.
    {
        std::vector<std::pair<std::uintmax_t, std::size_t>> bySize;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            std::error_code ec;
            const auto size = fs::file_size(rest[i].elm_file, ec);
            bySize.push_back({ec ? 0 : size, i});
        }
        std::stable_sort(bySize.begin(), bySize.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<TestCase> ordered;
        ordered.reserve(rest.size());
        for (const auto& [size, i] : bySize) ordered.push_back(std::move(rest[i]));
        rest = std::move(ordered);
    }

    if (!rest.empty()) {
        std::vector<std::thread> workers;
        std::atomic<std::size_t> next{0};
        for (int t = 0; t < args.jobs; ++t) {
            workers.emplace_back([&]() {
                for (;;) {
                    std::size_t i = next.fetch_add(1);
                    if (i >= rest.size()) return;
                    emit(run_one(rest[i], args));
                }
            });
        }
        for (auto& w : workers) w.join();
    }

    std::size_t passed = 0, failed = 0, xfailed = 0, skipped_runs = 0,
                startup_failures = 0;
    long max_rss = -1;
    std::string max_rss_test;
    for (const auto& r : results) {
        if (r.skipped) skipped_runs++;
        else (r.passed ? passed : failed)++;
        if (!r.xfail_note.empty() && r.xfail_note.rfind("XFAIL:", 0) == 0) xfailed++;
        if (r.startup_failure) startup_failures++;
        if (r.eco_run_rss_kib > max_rss) {
            max_rss = r.eco_run_rss_kib;
            max_rss_test = r.display_name;
        }
    }

    {
        std::string name = engine_name(args.engine);
        if (e2eDevMode()) name += "-dev";
        if (!args.tag.empty()) name += "-" + args.tag;
        fs::create_directories(root);
        const std::string path = root + "results-" + name + ".tsv";
        std::ofstream out(path);
        for (const auto& tc : skipped)
            out << tc.display_name << "\tSKIP\t-\t-\t" << tc.skip_reason << "\n";
        for (const auto& r : results) {
            const char* verdict = r.skipped ? "SKIP"
                                : !r.passed ? "FAIL"
                                : r.xfail_note.rfind("XFAIL:", 0) == 0 ? "XFAIL" : "PASS";
            const std::string& why = r.passed ? r.xfail_note : r.failure_reason;
            out << results_line(r, verdict, why) << "\n";
        }
        out.close();
        if (args.filter.empty()) {
            std::error_code ec;
            fs::copy_file(path, root + "results-last.tsv", fs::copy_options::overwrite_existing, ec);
        }
        if (eco_run_engine) std::cout << "\n[eco-run-e2e] results: " << path << "\n";
    }

    std::cout << "\n"
              << g_color.bold() << (eco_run_engine ? "=== eco-run E2E Summary ===\n" : "=== AOT E2E Summary ===\n")
              << g_color.reset()
              << "Tests run:    " << results.size() - skipped_runs << "\n"
              << "Tests passed: " << g_color.green() << passed << g_color.reset() << "\n"
              << "Tests failed: " << (failed ? g_color.red() : g_color.dim())
              << failed << g_color.reset() << "\n"
              << "Tests skipped: " << skipped.size() + skipped_runs
              << (eco_run_engine ? " (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR, PORT-HOST, LEVEL-DEPENDENT, JIT-SUITE)\n"
                                 : " (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR)\n")
              << "Of the passes, expected failures: " << xfailed << " (XFAIL-NATIVE)\n";
    if (eco_run_engine) {
        std::cout << "eco-run start-up failures: " << startup_failures << "\n"
                  << "Largest eco-run peak RSS: "
                  << (max_rss < 0 ? std::string("-") : std::to_string(max_rss) + " KiB (" + max_rss_test + ")")
                  << "\n";
    }
    if (args.requireHot) {
        std::sort(g_hot_notes.begin(), g_hot_notes.end());
        std::cout << "Tier check (--require-hot): " << g_hot_notes.size()
                  << " programs exempt or not checked\n";
        for (const std::string& n : g_hot_notes) std::cout << "  " << n << "\n";
    }
    std::cout << "\nResult: " << (failed == 0 ? g_color.green() : g_color.red())
              << (failed == 0 ? "PASSED" : "FAILED") << g_color.reset() << "\n";

    return failed == 0 ? 0 : 1;
}
