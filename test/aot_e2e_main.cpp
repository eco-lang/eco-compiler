// aot_e2e_main.cpp — AOT E2E test runner, and the eco-run parity gate.
//
// For each Elm test source of the AOT corpus the runner obtains the program's MLIR, then runs it
// with one of three engines (--engine=):
//
//   aot      (default) lower the MLIR to a native ELF with eco-boot-native, run it, and verify its
//            output against the test's `-- CHECK:` / `-- CHECK-NOT:` patterns and `-- EXIT:`.
//            run-aot-e2e uses it.
//   eco-run  run `eco-run <opt> --program-name=<P> --ready-file=<R> [forwarded] <mlir>` instead of
//            lowering and linking (plans/eco-run-jit-10-parity-gate.md); the same oracle. The ready
//            file tells eco-run's own failures (exit 125, before or after the guest's main) from a
//            program that exits 125 (Design 3).
//   parity   build and run the native ELF and run eco-run on the same MLIR; judge each run with
//            the oracle, then compare the two runs (ParityCompare.hpp; `-- PARITY:`,
//            `-- PARITY-MASK:`, CheckPatterns.hpp). run-jit-run-e2e uses it.
//
// The MLIR comes from (--mlir-from=):
//   compile  (default) Stage 3's eco-boot-2-runner.js (the kernel-IO, fixed-point-verified JS
//            compiler) compiles the test into the engine's tree.
//   jit      the file the JIT E2E suite (build/test/test) wrote with Stage 1,
//            ${BUILD_DIR}/test/<pkg>/eco-stuff/mlir/<stem>.mlir; eco-run and parity only. No
//            Stage 3 is needed. run-jit-run-e2e-quick uses it.
//
// A test that declares ports `echoOut` and `echoIn` talks to the harness through
// them, which a standalone executable cannot: it is lowered to a shared library
// (`<name>.so`) instead and run by aot-port-host (aot_port_host.cpp), which gives it
// the JIT harness's port echo through the embedding API. eco-run has no port host:
// the eco-run engine skips such a test, the parity engine runs it natively only.
//
// A test with a `-- SKIP-AOT: <reason>` line is listed as skipped and not run
// (see skip_aot_reason), as is a `-- LINUX-ONLY: <reason>` test on another host
// (eco_test::hostSkipReason).
//
// Output trees, separate from the JIT E2E suite's ${BUILD_DIR}/test/<pkg>/:
//   aot                ${BUILD_DIR}/test/aot-e2e/<pkg>/{eco-stuff,aot-bin,run-out}
//   eco-run, parity    ${BUILD_DIR}/test/eco-run-e2e/<pkg>/{eco-stuff,aot-bin,run-out}
//   --mlir-from=jit    ${BUILD_DIR}/test/eco-run-quick/<pkg>/{aot-bin,run-out}
// Each tree gets results-<engine>[-dev][-<tag>].tsv, and results-last.tsv when no --filter was
// given: one line per test, `<pkg>/<stem> TAB <verdict> TAB <native> TAB <eco-run> TAB <reason>`.
//
// Environment:
//   AOT_E2E_JOBS                   concurrent tests (default: cores, capped at 16; eco-run and
//                                  parity: at most 8)
//   ECO_E2E_DEV_MODE               dev mode: compile without --optimize, lower and run at -O0
//   ECO_AOT_EXTRA_FLAGS            extra eco-boot-native flags (blank-split)
//   ECO_AOT_PACKAGES               replaces the package list (blank-split)
//   ECO_RUN                        the eco-run binary (replaces --eco-run=)
//   ECO_RUN_EXTRA_FLAGS            flags appended to every eco-run command (blank-split, no quoting)
//   ECO_RUN_E2E_TAG                names the results file (as --tag=)
//   ECO_RUN_E2E_REQUIRE_HOT=1      as --require-hot: each eco-run child writes a unit log and a
//                                  program that ran no tier-1 code fails (the tier parity legs)
//   ECO_RUN_E2E_TIMEOUT_SECONDS    timeout of each eco-run run (default 600)
//   ECO_TEST_TIMEOUT_SECONDS       timeout of each native run of the parity engine (default 120)
//   ECO_TEST_TIMES=1               each result line shows the step times
// ECO_RUN_REPORT_LOWERING is removed in the eco-run and parity engines: the gate compares output;
// ECO_RUN_CRASH_REPORT is set to 0 there (sub-plan 15). Every other variable, ECO_JIT_*,
// ECO_RUN_*, heap and GC settings, reaches each child unchanged.
//
// Prerequisites (CMake handles via DEPENDS):
//   - test/aot-e2e/<pkg>/ and test/eco-run-e2e/<pkg>/ shadow trees (configure-time scaffold)
//   - build/compiler/build-kernel/bin/eco-boot-2.js + runner (Stage 3; --mlir-from=compile)
//   - build/runtime/src/codegen/eco-boot-native (aot, parity), eco-run (eco-run, parity)

#include "CheckPatterns.hpp"
#include "ChildStdin.hpp"
#include "ParityCompare.hpp"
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

#ifndef REPO_ROOT
#define REPO_ROOT "/work"
#endif

#ifndef BUILD_DIR
#define BUILD_DIR "/work/build"
#endif

namespace {

// ----------------------------------------------------------------------------
// Tiny terminal colour helper.
// ----------------------------------------------------------------------------

struct Color {
    bool enabled;
    const char* red()    const { return enabled ? "\033[31m" : ""; }
    const char* green()  const { return enabled ? "\033[32m" : ""; }
    const char* yellow() const { return enabled ? "\033[33m" : ""; }
    const char* cyan()   const { return enabled ? "\033[36m" : ""; }
    const char* dim()    const { return enabled ? "\033[90m" : ""; }
    const char* bold()   const { return enabled ? "\033[1m"  : ""; }
    const char* reset()  const { return enabled ? "\033[0m"  : ""; }
};

Color g_color{ static_cast<bool>(isatty(fileno(stdout))) };

// ----------------------------------------------------------------------------
// Toolchain paths.
// ----------------------------------------------------------------------------

const char* ECO_BOOT_2_RUNNER = BUILD_DIR "/compiler/build-kernel/bin/eco-boot-2-runner.js";
const char* ECO_BOOT_NATIVE   = BUILD_DIR "/runtime/src/codegen/eco-boot-native";
const char* ECO_KERNEL_DIR    = REPO_ROOT "/eco-kernel";
const char* ECO_SYSTEM_DIR    = REPO_ROOT "/system-kernel";
const char* ECO_EXPERIMENTAL_DIR = REPO_ROOT "/experimental-kernel";
const char* ECO_TEST_PACKAGE_DIR = REPO_ROOT "/eco-test/package";
const char* ECO_AOT_PORT_HOST = AOT_PORT_HOST;

// ----------------------------------------------------------------------------
// Engines, MLIR sources and the command line (plans/eco-run-jit-10-parity-gate.md, Design 1-2a).
// ----------------------------------------------------------------------------

enum class Engine { Aot, EcoRun, Parity };
enum class MlirFrom { Compile, Jit };

struct Args {
    std::string filter;
    int jobs = 0;  // 0 = not set; resolved in parse_args
    bool help = false;
    bool list = false;
    bool bad = false;              // a usage error: exit 2
    Engine engine = Engine::Aot;
    MlirFrom mlirFrom = MlirFrom::Compile;
    std::string ecoRunFlag;        // --eco-run=<path>
    std::string ecoRun;            // the eco-run in use: ECO_RUN, else --eco-run (absolute)
    bool ecoRunFromEnv = false;    // ECO_RUN chose it
    std::vector<std::string> ecoRunFlags;   // --eco-run-flag values, then ECO_RUN_EXTRA_FLAGS words
    std::string listFile;
    bool paritySelf = false;
    bool keepBinaries = false;
    bool checksParityOnly = false;
    bool requireHot = false;       // --require-hot / ECO_RUN_E2E_REQUIRE_HOT=1
    std::string tag;
};

const char* engine_name(Engine e) {
    switch (e) {
        case Engine::Aot: return "aot";
        case Engine::EcoRun: return "eco-run";
        case Engine::Parity: return "parity";
    }
    return "?";
}

// The tree the engine writes into (Design 1): test/aot-e2e/ for aot (unchanged),
// test/eco-run-quick/ with JIT-suite MLIR, else test/eco-run-e2e/.
std::string tree_root(const Args& a) {
    if (a.engine == Engine::Aot) return BUILD_DIR "/test/aot-e2e/";
    if (a.mlirFrom == MlirFrom::Jit) return BUILD_DIR "/test/eco-run-quick/";
    return BUILD_DIR "/test/eco-run-e2e/";
}

bool is_executable_file(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

bool preflight(const Args& a) {
    bool ok = true;
    auto check = [&](const char* path) {
        if (!fs::exists(path)) {
            std::cerr << g_color.red() << "[aot-e2e] missing: " << path
                      << g_color.reset() << "\n";
            ok = false;
        }
    };
    if (a.engine == Engine::Aot || a.mlirFrom == MlirFrom::Compile) {
        check(ECO_BOOT_2_RUNNER);
        check(ECO_BOOT_NATIVE);
        check(ECO_AOT_PORT_HOST);
    } else if (a.engine == Engine::Parity) {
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

// ----------------------------------------------------------------------------
// In-process HTTP server for the elm-http, eco-kernel/HttpGetArchive and
// eco-system Http.Stream tests.
//
// Mirrors the JIT runner: start the singleton TestHttpServer in this process
// and publish its URLs in the environment (TestServerConfig.hpp). Every AOT
// executable is spawned with this environment, and each package's checked-in
// `TestServerConfig` module reads the URLs at run time, so nothing is
// regenerated or recompiled per run.
//
// Without this step, every HTTP test in Gate B would surface as
// `err: "NetworkError"` from libcurl failing to connect.
// ----------------------------------------------------------------------------
void prepare_http_server() {
    TestServerConfig::prepare();
}

// ----------------------------------------------------------------------------
// Per-test descriptor.
// ----------------------------------------------------------------------------

struct TestCase {
    std::string package_name;  // e.g. "elm"
    std::string stem;          // e.g. "AddTest"
    std::string elm_file;      // absolute path to source .elm
    std::string aot_shadow;    // absolute path to the engine's shadow dir (cwd for compile and run)
    std::string display_name;  // "<pkg>/<stem>"
    std::string skip_reason;   // non-empty: "SKIP-AOT: <why>" / "LINUX-ONLY: <why>", not run
    std::optional<std::string> xfail_reason;  // `-- XFAIL-NATIVE: <why>` (CheckPatterns.hpp)
    bool port_host = false;    // needs aot-port-host (needs_port_host)
    eco_test::ParitySpec parity;      // `-- PARITY:` / `-- PARITY-MASK:`
    std::string directive_error;      // a malformed parity directive: a FAIL that never XFAILs
};

// Packages contributing E2E test sources. Matches the JIT runner's
// ELM_TEST_PACKAGES minus `stress-elm` (those are large, long-running, and
// covered by the separate `stress-test` binary) and `elm-compile-errors` (compile-only
// tests, run by the JIT harness). ECO_AOT_PACKAGES, a space-separated list,
// replaces it (e.g. ECO_AOT_PACKAGES=stress-elm runs the stress programs AOT).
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
            "elm-json", "elm-parser", "elm-regex", "elm-time", "elm-url", "elm-conformance", "eco-divergence",
            "eco-mlir", "eco-elm", "eco-elm-bytes", "eco-elm-core", "eco-elm-json", "eco-elm-regex", "eco-elm-conformance",
            "elm-explorations", "eco-elm-explorations",
        };
    }();
    return pkgs;
}

// A runnable test file declares a top-level `main`. Library/helper modules
// imported by tests have no `main` and must be skipped — otherwise the Elm
// compiler reports "NO MAIN" as a spurious test failure. Mirrors
// ElmE2ETestBase::hasTopLevelMain.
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

// A `-- SKIP-AOT: <reason>` line in a test's source excludes it from this
// suite only (the JIT E2E suite still runs it). Used for tests that need a
// host the standalone AOT executable does not have: `-- FLAGS:` JSON and the
// echo port bounce are installed in-process by the JIT harness
// (ElmE2ETestBase.hpp), and eco_entry.cpp offers neither. Returns the reason,
// or "" when the directive is absent. The marker must start a line so prose
// mentioning it is not picked up.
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


// Whether the test declares both ports of the harness's echo, `echoOut` and
// `echoIn`, or the emit harness's `emitOut` and `emitIn`, so that it needs a port
// host (aot-port-host) to run.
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

// Whether the test is a stress program (`Program StressFlags ...`, test/stress-elm),
// which needs its flags and so a port host to pass them.
bool uses_stress_flags(const std::string& src) {
    return src.find("Program StressFlags ") != std::string::npos;
}

// Whether the test is lowered to a shared library and run by aot-port-host.
bool needs_port_host(const std::string& src) {
    return uses_port_echo(src) || uses_stress_flags(src);
}

// The flags a stress program gets: stress-test's defaults (test/stress-elm/main.cpp),
// with startMs now, as ElmE2EParallelTestSuite refreshes it per run.
std::string stress_flags_json() {
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return "{\"maxSize\":100,\"numLoops\":100,\"seed\":0,\"startMs\":" + std::to_string(now) +
           ",\"timeoutMs\":0,\"verbose\":false}";
}

// Whether an eco-run started with `flags` after the runner's own `-O2` compiles every unit at
// the native level: the last of `-O<n>` and `--optimize` decides the level (as eco-run reads
// them), `-O2` never tiers, and `--optimize` is `-O2` for every unit only with tiering off
// (`--tier=off`, or `tierEnv` = ECO_RUN_TIER's value "off" when no `--tier` flag is given). A
// `-- PARITY: level` test runs only then.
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
            // Accept only *Test.elm sources (matches the JIT E2E convention), except in
            // stress-elm, whose programs the stress harness takes by `main` alone.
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
                // A compile-error test is a check of the front end, which the JIT suite runs.
                if (eco_test::compileErrorDirective(src)) tc.skip_reason = "COMPILE-ERROR: JIT suite only";
                tc.xfail_reason = eco_test::xfailNativeReason(src);
                tc.port_host = needs_port_host(src);
                try {
                    tc.parity = eco_test::parityDirectives(src);
                } catch (const std::exception& e) {
                    tc.directive_error = e.what();
                }
                if (tc.skip_reason.empty() && tc.port_host && args.engine == Engine::EcoRun)
                    tc.skip_reason = "PORT-HOST: eco-run runs standalone programs only";
                if (tc.skip_reason.empty() && tc.directive_error.empty() &&
                    tc.parity.mode == eco_test::ParitySpec::Mode::Level && args.engine != Engine::Aot) {
                    const char* tierEnv = std::getenv("ECO_RUN_TIER");
                    if (!eco_run_at_native_level(args.ecoRunFlags, tierEnv ? tierEnv : ""))
                        tc.skip_reason = "PARITY-LEVEL: " + tc.parity.reason;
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

// ----------------------------------------------------------------------------
// Subprocess spawn with combined stdout/stderr capture.
//
// Returns exit code, terminating signal (if any), and the whole captured output:
// CHECK patterns are matched against all of it (a test may write far more than a
// pipe buffer before its last line), and only failure reports are cut, by
// `truncated_tail`. The child's stdin is /dev/null,
// or a pipe holding `stdin_text` when given (`-- STDIN:`, plans/eco-system-
// library.md Phase 1 step 8c), so no child reads the runner's stdin.
// `timeout_seconds` > 0 kills a child that runs longer (`timed_out`).
// ----------------------------------------------------------------------------

struct ProcResult {
    int exit_code = -1;
    int term_signal = 0;
    bool timed_out = false;
    long max_rss_kib = -1;     // the child's peak RSS (wait4), -1 when not known
    int port = 0;              // the ECO_TEST_PORT the run had, 0 for none
    std::string output;        // stdout + stderr merged
};

ProcResult spawn_capture(const std::vector<std::string>& argv,
                          const std::vector<std::string>& extra_env,
                          const std::string& cwd,
                          const std::optional<std::string>& stdin_text = std::nullopt,
                          int timeout_seconds = 0) {
    // plans/spawn-not-fork.md: spawned (posix_spawn / CreateProcessW), never forked.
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

// ----------------------------------------------------------------------------
// Per-test driver.
// ----------------------------------------------------------------------------

struct TestResult {
    std::string display_name;
    bool passed = false;
    bool skipped = false;      // not run, counted with the skipped tests (`JIT-SUITE:`)
    bool both_fail = false;    // --checks=parity-only: the CHECKs failed in both runs alike
    bool startup_failure = false;   // eco-run failed before the guest started
    std::string failure_reason;
    std::string failure_detail;
    std::string xfail_note;    // non-empty: an expected failure reported as a pass
    std::string native_status = "-", eco_run_status = "-";   // exit:N, signal:N, timeout, -
    long eco_run_rss_kib = -1;
    // Wall seconds of each step that ran (-1: did not run), shown with ECO_TEST_TIMES=1.
    double compile_s = -1, lower_s = -1, run_s = -1, eco_run_s = -1;
};

// Seconds since `start`, for TestResult's step times.
double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

std::optional<std::string> slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string truncated_tail(const std::string& s, std::size_t cap = 4096) {
    if (s.size() <= cap) return s;
    return "... (truncated) ...\n" + s.substr(s.size() - cap);
}

// Returns whether `ECO_E2E_DEV_MODE` asks for dev mode (set, not empty and not `0`): the
// programs are compiled without `--optimize` and lowered at `-O0`, as `eco make` builds them in
// dev mode (plans/dev-and-optimized-modes.md, phase 3). The MLIR caches under build/test do not
// record the mode: wipe them when switching.
bool e2eDevMode() {
    const char* e = std::getenv("ECO_E2E_DEV_MODE");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

ProcResult compile_to_mlir(const TestCase& tc, const std::string& mlir_out) {
    // Per-test builddir name (under <pkg>/eco-stuff/<version>/<name>/, which
    // holds that test's d.dat/i.dat AND its per-module .eci/.ecot) so
    // concurrent compiles don't share caches.
    const std::string builddir = "aot_e2e_" + tc.stem;

    // Local package per test package: the eco-system and eco-elm-explorations tests import
    // eco/system (and not eco/kernel), and eco/experimental (Dynamic, Json.Auto); every other
    // package gets eco/kernel as before, and eco-divergence also gets eco/system (its elm.json
    // lists it, for Html.Dom's HTML serialisation).
    static const std::set<std::string> kEcoSystemPackages = {"eco-system", "eco-elm-explorations"};
    const bool ecoSystem = kEcoSystemPackages.count(tc.package_name) != 0;
    const std::string local_package =
        ecoSystem
            ? std::string("--local-package=eco/system=") + ECO_SYSTEM_DIR
            : std::string("--local-package=eco/kernel=") + ECO_KERNEL_DIR;

    // Big stack (NodeBigStack.hpp) so the widest pins (arity 2047) compile completely.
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
    // eco-elm-explorations also depends on eco/test (the eco-test worker, EcoTestWorkerTest).
    if (tc.package_name == "eco-elm-explorations")
        argv.push_back(std::string("--local-package=eco/test=") + ECO_TEST_PACKAGE_DIR);
    // Optimized mode, with Debug allowed (the test programs print through Debug.log), unless
    // ECO_E2E_DEV_MODE asks for dev mode, which allows Debug without a flag
    // (plans/dev-and-optimized-modes.md).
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

ProcResult lower_to_elf(const std::string& mlir_in, const std::string& elf_out,
                        const std::string& cwd) {
    std::vector<std::string> argv = {
        ECO_BOOT_NATIVE,
        mlir_in,
        "-o", elf_out,
    };
    if (e2eDevMode())
        argv.push_back("-O=0");
    // Test hook: inject extra eco-boot-native flags (e.g.
    // ECO_AOT_EXTRA_FLAGS="--parallel-opt=dev") to validate the AOT backend
    // under different codegen configurations without touching the harness.
    if (const char* extra = std::getenv("ECO_AOT_EXTRA_FLAGS")) {
        std::istringstream iss(extra);
        std::string tok;
        while (iss >> tok)
            argv.push_back(tok);
    }
    return spawn_capture(argv, {}, cwd);
}

// `<self> --exec-wrapped <fsize|-> <delay-ms|-> [UNSET...] -- <prog> [args...]`:
// the AOT side of `-- UNSETENV:`, `-- RLIMIT-FSIZE:` and `-- STDIN-DELAY-MS:`
// (CheckPatterns.hpp). It removes the UNSET variables, sets RLIMIT_FSIZE with
// SIGXFSZ ignored (both survive exec), and for a delay makes stdin a pipe fed by
// a detached `sh` that waits, then copies our stdin (the `-- STDIN:` text file
// runCaptured made, or the null device) into it; then it execs <prog>, so the
// runner sees the program's own exit status or signal. The feeder is started
// through an intermediate `sh` that exits at once, so the program never has it
// as a child.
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

// One program run: the command and its timeout (0: none).
struct RunSpec {
    std::vector<std::string> cmd;   // program and its arguments
    int timeoutSeconds = 0;
    std::vector<std::string> extraEnv;   // NAME=value entries of this child only
};

// Runs `spec.cmd` with the test's child-environment directives (CheckPatterns.hpp):
// `-- ENV:` in its environment (after the ECO_TEST_PORT entry), the rest through
// exec_wrapped, which ends in execv, so the result is the program's own status.
// Throws std::runtime_error on a malformed directive.
ProcResult run_program(const RunSpec& spec, const std::string& cwd, const std::string& src,
                       const std::optional<std::string>& stdin_text) {
    // A free port per run, as ECO_TEST_PORT (TestPort.hpp,
    // plans/eco-system-library.md Phase 7 step 7.4).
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
    // `-- BOXES:` and `-- XFAIL-BOXES:` are the JIT harness's box census checks: parsed here so that a malformed
    // line fails the test, then ignored (an AOT binary allocates its boxes inline, out of the census's sight).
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

// Runs the lowered test: the ELF itself, or for a port-echo or stress test
// aot-port-host with the test's shared library.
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

// A run's status for the results file and the parity report.
std::string status_of(const ProcResult& p) {
    if (p.timed_out) return "timeout";
    if (p.term_signal != 0) return "signal:" + std::to_string(p.term_signal);
    return "exit:" + std::to_string(p.exit_code);
}

// A whole number of seconds from the environment variable `name`, or `fallback`.
int env_seconds(const char* name, int fallback) {
    const char* e = std::getenv(name);
    if (!e || !*e) return fallback;
    const int v = std::atoi(e);
    return v > 0 ? v : fallback;
}

// The CHECK oracle's verdict on one run.
struct CheckVerdict {
    bool ran = false;          // the program ran (false: never XFAIL)
    bool passed = false;
    std::string who;           // "ELF" or "eco-run"
    std::string reason, detail, xfail_note;
};

// The oracle on a run that happened: a signal is a failure, then `-- EXIT:` when present, then the
// CHECK patterns, unordered. `who` names the run in the messages ("ELF" keeps the aot engine's
// messages as they were).
//
// Exit code is NOT used as a pass/fail oracle unless the test has an
// `-- EXIT: <n>` directive (plans/eco-system-library.md Phase 1 step 8c).
// Many Elm test programs return UI values (e.g. `Html.text "hello"`) from
// main and have no meaningful exit-status semantics — they "succeed" by
// producing the expected stdout. Only signal termination (SIGSEGV,
// SIGABRT, etc.) is an unconditional fail; everything else defers to the
// CHECK-pattern oracle below.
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
        // No directives — treat the run as informational pass (matches the
        // mlir-equivalence policy of "compile succeeds = pass" when there's
        // no further oracle).
        v.passed = true;
        return v;
    }
    // Order-insensitive like the JIT E2E host (ElmE2ETestBase.hpp).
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

// Applies `-- XFAIL-NATIVE:` to a verdict on a run that happened: a failure passes with a note, a
// pass fails (XPASS), so a stale mark cannot linger. Never applied to a parity difference, a
// directive error or an eco-run failure of its own.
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

// The eco-run run of a test and its classification by the ready file (Design 3).
struct EcoRunOutcome {
    ProcResult p;
    CheckVerdict verdict;      // ran = false for eco-run's own failures
    bool startup_failure = false;
};

// --require-hot (plans/eco-run-tiering-10-switch-on.md, Design 5; JIT_PARITY_001): what the unit
// log of one eco-run child says about tiering. `events` is the text of <prefix>.events.csv.
// In sync mode (the child ran with ECO_RUN_TIER_TEST_SYNC=1) the program must have run tier-1
// code with no first call at tier 0: the `tier-check` row's `entries >= 1` and
// `first_calls_tier0 == 0`. Otherwise (a drain leg) it must have published a tier-1 unit:
// `published >= 1`. A `tier` row with outcome `hot` is not evidence: a unit can be published
// while no tier-1 code ever ran. A program whose log's first line says `tier_eligible=0` has
// nothing to tier and is exempt.
struct HotCheck {
    enum class Kind { Pass, Exempt, Fail } kind = Kind::Fail;
    std::string reason;   // for Fail and Exempt
};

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
        // `entries=` must not match inside another name: it follows a comma or a blank.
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

// The programs --require-hot exempted (no eligible unit) or could not check (ended by a signal,
// so no exit row was written), for the summary.
std::mutex g_hot_notes_mutex;
std::vector<std::string> g_hot_notes;

// The eco-run command line (Design 2): `-O<n> --program-name=<P> --ready-file=<R>`, then the
// forwarded flags (the last occurrence of an option wins in eco-run), then the MLIR.
std::vector<std::string> eco_run_command(const Args& args, const std::string& program_path,
                                         const std::string& ready, const std::string& mlir) {
    std::vector<std::string> cmd = { args.ecoRun, e2eDevMode() ? "-O0" : "-O2",
                                     "--program-name=" + program_path, "--ready-file=" + ready };
    cmd.insert(cmd.end(), args.ecoRunFlags.begin(), args.ecoRunFlags.end());
    cmd.push_back(mlir);
    return cmd;
}

EcoRunOutcome run_eco_run(const Args& args, const TestCase& tc, const std::string& src,
                          const std::optional<std::string>& stdin_text, const fs::path& mlir,
                          const fs::path& bin_dir, const fs::path& run_dir) {
    EcoRunOutcome o;
    const std::string program_path = (bin_dir / tc.stem).string();   // what the ELF is or would be
    const std::string ready = (run_dir / (tc.stem + ".eco-run.ready")).string();
    std::error_code ignore;
    fs::remove(ready, ignore);
    RunSpec spec;
    spec.cmd = eco_run_command(args, program_path, ready, mlir.string());
    spec.timeoutSeconds = env_seconds("ECO_RUN_E2E_TIMEOUT_SECONDS", 600);
    // --require-hot: this child's own unit log (silent on success, never in the compared output).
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
            // A run a signal ended wrote no exit rows: nothing to read, and the parity
            // comparison judges it as always.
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

// The MLIR of the JIT E2E suite for --mlir-from=jit: "" with `r` filled in (a FAIL, or a SKIP
// under --filter) when it is missing or older than the source.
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

// Copies a verdict's failure into the result, prefixed with the run's name in the parity engine.
void take_failure(TestResult& r, const CheckVerdict& v, const char* prefix) {
    r.failure_reason = std::string(prefix) + v.reason;
    if (r.failure_detail.empty()) r.failure_detail = v.detail;
    else if (!v.detail.empty()) r.failure_detail += "\n" + v.detail;
}

TestResult run_one_unmarked(const TestCase& tc, const Args& args) {
    TestResult r;
    r.display_name = tc.display_name;

    if (!tc.directive_error.empty()) {
        r.failure_reason = "bad test directive: " + tc.directive_error;
        return r;
    }

    // Per-test output paths inside the engine's shadow.
    const bool from_jit = args.mlirFrom == MlirFrom::Jit;
    fs::path mlir_dir = fs::path(tc.aot_shadow) / "eco-stuff" / "mlir";
    fs::path bin_dir  = fs::path(tc.aot_shadow) / "aot-bin";
    fs::path run_dir  = fs::path(tc.aot_shadow) / "run-out";
    if (!from_jit) fs::create_directories(mlir_dir);
    fs::create_directories(bin_dir);
    fs::create_directories(run_dir);

    // Read first: a port-echo or stress test is lowered to a shared library (needs_port_host).
    auto src = slurp(tc.elm_file);
    if (!src) {
        r.failure_reason = "Failed to read source file " + tc.elm_file;
        return r;
    }
    const std::string elf_out  = (bin_dir / (tc.port_host ? tc.stem + ".so" : tc.stem)).string();
    const std::string out_log  = (run_dir / (tc.stem + ".out")).string();

    // Directives read before the runs: `-- STDIN:` feeds the program's stdin
    // (default /dev/null), `-- EXIT:` is checked by judge_run when present.
    try {
        (void)eco_test::extractExitDirective(*src);
    } catch (const std::exception& e) {
        r.failure_reason = e.what();
        return r;
    }
    const std::optional<std::string> stdin_text = eco_test::extractStdinDirective(*src);

    // Wipe any prior outputs.
    std::error_code ignore;
    fs::remove(elf_out, ignore);
    fs::remove(out_log, ignore);

    // 1. The MLIR: Elm -> MLIR via eco-boot-2-runner.js, or the JIT suite's file.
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

    // The eco-run engine: eco-run on the MLIR, judged like the ELF.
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

    // 2. MLIR -> ELF via eco-boot-native.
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

    // 3. Run the ELF and capture stdout/stderr. The parity engine has a timeout, the aot engine
    // none.
    const int native_timeout =
        args.engine == Engine::Parity ? env_seconds("ECO_TEST_TIMEOUT_SECONDS", 120) : 0;
    ProcResult native;
    {
        const auto t0 = std::chrono::steady_clock::now();
        try {
            native = run_elf(elf_out, tc.aot_shadow, *src, stdin_text, native_timeout);
            r.run_s = seconds_since(t0);
        } catch (const std::exception& e) {
            r.failure_reason = std::string("bad test directive: ") + e.what();
            return r;
        }
        std::ofstream(out_log) << native.output;
    }
    r.native_status = status_of(native);
    CheckVerdict nv;
    if (native.timed_out) {
        nv.who = "ELF";
        nv.reason = "ELF timed out after " + std::to_string(native_timeout) + " s";
        nv.detail = truncated_tail(native.output);
    } else {
        nv = judge_run(*src, native, "ELF");
    }
    apply_xfail(tc, nv);

    if (args.engine == Engine::Aot) {
        if (!nv.passed) {
            take_failure(r, nv, "");
            return r;
        }
        r.xfail_note = nv.xfail_note;
        r.passed = true;
        return r;
    }

    // The parity engine. A port-host test runs natively only (eco-run has no port host).
    auto drop_binary = [&]() {
        if (!args.keepBinaries) fs::remove(elf_out, ignore);
    };
    if (tc.port_host) {
        if (!nv.passed) {
            take_failure(r, nv, "native: ");
            return r;
        }
        r.xfail_note = nv.xfail_note.empty() ? "eco-run: n/a (port host)"
                                             : nv.xfail_note + "; eco-run: n/a (port host)";
        r.passed = true;
        drop_binary();
        return r;
    }

    // The second run: eco-run, or with --parity-self the ELF again.
    ProcResult second;
    CheckVerdict sv;
    const char* second_name = args.paritySelf ? "ELF (2nd)" : "eco-run";
    {
        const auto t0 = std::chrono::steady_clock::now();
        try {
            if (args.paritySelf) {
                second = run_elf(elf_out, tc.aot_shadow, *src, stdin_text, native_timeout);
                if (second.timed_out) {
                    sv.who = second_name;
                    sv.reason = std::string(second_name) + " timed out after " +
                                std::to_string(native_timeout) + " s";
                    sv.detail = truncated_tail(second.output);
                } else {
                    sv = judge_run(*src, second, second_name);
                }
            } else {
                EcoRunOutcome o = run_eco_run(args, tc, *src, stdin_text, mlir, bin_dir, run_dir);
                second = o.p;
                sv = o.verdict;
                r.startup_failure = o.startup_failure;
                r.eco_run_rss_kib = o.p.max_rss_kib;
            }
        } catch (const std::exception& e) {
            r.failure_reason = std::string("bad test directive: ") + e.what();
            return r;
        }
        r.eco_run_s = seconds_since(t0);
    }
    r.eco_run_status = status_of(second);
    apply_xfail(tc, sv);

    // An eco-run failure of its own (start-up, late failure, timeout) always fails.
    if (!sv.ran) {
        take_failure(r, sv, "eco-run: ");
        return r;
    }
    if (native.timed_out) {
        take_failure(r, nv, "native: ");
        return r;
    }
    bool both_fail = false;
    if (args.checksParityOnly) {
        if (!nv.passed && !sv.passed) {
            both_fail = true;
        } else if (!nv.passed) {
            take_failure(r, nv, "native: ");
            return r;
        } else if (!sv.passed) {
            take_failure(r, sv, "eco-run: ");
            return r;
        }
    } else {
        if (!nv.passed) {
            take_failure(r, nv, "native: ");
            return r;
        }
        if (!sv.passed) {
            take_failure(r, sv, "eco-run: ");
            return r;
        }
    }

    eco_test::ParityRun a, b;
    a.output = native.output; a.exitCode = native.exit_code; a.termSignal = native.term_signal;
    a.port = native.port;
    b.output = second.output; b.exitCode = second.exit_code; b.termSignal = second.term_signal;
    b.port = second.port;
    // The statistics settings are equal when the second run is the ELF again or the eco-run built
    // in this tree (--eco-run=), not one ECO_RUN names (a Release bundle's, Design 5).
    const bool stats_config_equal = args.paritySelf || !args.ecoRunFromEnv;
    const std::string diff = eco_test::compareParity(
        a, "native", b, second_name, tc.parity, stats_config_equal,
        (run_dir / (tc.stem + ".native.norm")).string(),
        (run_dir / (tc.stem + (args.paritySelf ? ".self.norm" : ".eco-run.norm"))).string());
    if (!diff.empty()) {
        const size_t nl = diff.find('\n');
        r.failure_reason = diff.substr(0, nl);
        r.failure_detail = nl == std::string::npos ? "" : diff.substr(nl + 1);
        return r;
    }
    if (both_fail) {
        r.both_fail = true;
        r.failure_reason = "BOTH-FAIL: native: " + nv.reason + "; " + second_name + ": " + sv.reason;
        drop_binary();
        return r;
    }
    r.xfail_note = nv.xfail_note.empty() ? sv.xfail_note : nv.xfail_note;
    r.passed = true;
    drop_binary();
    return r;
}

TestResult run_one(const TestCase& tc, const Args& args) {
    return run_one_unmarked(tc, args);
}

// ----------------------------------------------------------------------------
// Driver: arg parsing, parallel execution, summary print.
// ----------------------------------------------------------------------------

// Default parallelism: system cores when known, else 4. Mirrors
// ElmE2ETestBase::getMaxParallelCompilations so both E2E suites scale
// identically out of the box. The eco-run and parity engines take at most 8, as
// the JIT suite's children (SpawnedChildren.hpp): each eco-run has its own compile
// threads and keeps its program's LLVM-dialect module for the whole run.
int default_jobs(Engine engine) {
    unsigned int cores = std::thread::hardware_concurrency();
    int jobs = cores > 0 ? static_cast<int>(cores) : 4;
    if (engine != Engine::Aot) jobs = std::min(jobs, 8);
    return jobs;
}

// Whether a word may be forwarded to eco-run (Design 2a item 1): an option, and not one the runner
// sets itself (the program name, the ready file, the MLIR) or `--delete-input` (the gate keeps its
// MLIR).
bool forwarded_flag_allowed(const std::string& w) {
    if (w.empty() || w[0] != '-' || w == "--") return false;
    if (w.rfind("--ready-file=", 0) == 0 || w.rfind("--program-name=", 0) == 0) return false;
    return w != "--delete-input";
}

Args parse_args(int argc, char** argv) {
    Args a;
    std::string engine = "aot", mlir_from = "compile", checks = "all";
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
        } else if (s == "--parity-self") {
            a.paritySelf = true;
        } else if (s == "--keep-binaries") {
            a.keepBinaries = true;
        } else if (s.rfind("--checks=", 0) == 0) {
            checks = s.substr(9);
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
    else if (engine == "parity") a.engine = Engine::Parity;
    else {
        std::cerr << "[eco-run-e2e] --engine=" << engine << ": expected aot, eco-run or parity\n";
        a.bad = true;
    }
    if (mlir_from == "compile") a.mlirFrom = MlirFrom::Compile;
    else if (mlir_from == "jit") a.mlirFrom = MlirFrom::Jit;
    else {
        std::cerr << "[eco-run-e2e] --mlir-from=" << mlir_from << ": expected compile or jit\n";
        a.bad = true;
    }
    if (checks == "all") a.checksParityOnly = false;
    else if (checks == "parity-only") a.checksParityOnly = true;
    else {
        std::cerr << "[eco-run-e2e] --checks=" << checks << ": expected all or parity-only\n";
        a.bad = true;
    }
    if (a.mlirFrom == MlirFrom::Jit && a.engine == Engine::Aot) {
        std::cerr << "[eco-run-e2e] --mlir-from=jit needs --engine=eco-run or --engine=parity\n";
        a.bad = true;
    }
    if ((a.paritySelf || a.checksParityOnly) && a.engine != Engine::Parity) {
        std::cerr << "[eco-run-e2e] --parity-self and --checks=parity-only need --engine=parity\n";
        a.bad = true;
    }
    if (const char* e = std::getenv("ECO_RUN_E2E_REQUIRE_HOT"); e && std::string(e) == "1")
        a.requireHot = true;
    if (a.requireHot && a.engine == Engine::Aot) {
        std::cerr << "[eco-run-e2e] --require-hot needs --engine=eco-run or --engine=parity\n";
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

void print_help(const char* prog) {
    std::cout
        << "Usage: " << prog << " [--filter <pat>] [--jobs <N>] [--list] [--engine=aot|eco-run|parity]\n"
        << "       [--mlir-from=compile|jit] [--eco-run=<path>] [--eco-run-flag=<flag>]...\n"
        << "       [--list-file=<path>] [--parity-self] [--keep-binaries]\n"
        << "       [--checks=all|parity-only] [--tag=<name>] [--require-hot]\n"
        << "       " << prog << " --self-test\n"
        << "\n"
        << "Compiles each Elm E2E test via Stage 3's eco-boot-2.js, lowers to\n"
        << "native ELF via eco-boot-native, runs the binary, and verifies its\n"
        << "stdout against `-- CHECK:` / `-- CHECK-NOT:` patterns. The eco-run and\n"
        << "parity engines run eco-run on the MLIR instead, or as well and compare the\n"
        << "two runs (plans/eco-run-jit-10-parity-gate.md).\n"
        << "\n"
        << "  --filter <pat>  Only run tests whose display name contains <pat>.\n"
        << "  --jobs <N>      Concurrent tests (default: number of system cores; at most 8\n"
        << "                  for eco-run and parity). Override via AOT_E2E_JOBS or this flag.\n"
        << "  --list          List discovered tests and exit (needs no toolchain).\n"
        << "  --engine=<e>    aot (default): the native ELF; eco-run: eco-run on the MLIR;\n"
        << "                  parity: both, compared.\n"
        << "  --mlir-from=<s> compile (default): Stage 3 compiles each test; jit: the MLIR\n"
        << "                  the JIT E2E suite wrote (build/test/test), eco-run and parity only.\n"
        << "  --eco-run=<p>   The eco-run binary (ECO_RUN replaces it).\n"
        << "  --eco-run-flag=<f>  One more eco-run flag (repeatable; ECO_RUN_EXTRA_FLAGS adds\n"
        << "                  blank-separated ones after these).\n"
        << "  --list-file=<p> Only the tests named in <p> (<pkg>/<stem> per line, # comments).\n"
        << "  --parity-self   parity: the second run is the ELF again (calibration).\n"
        << "  --keep-binaries parity: keep the ELF of a passing test.\n"
        << "  --checks=<c>    all (default); parity-only: a CHECK failure in both runs alike is\n"
        << "                  BOTH-FAIL, not a failure (the GC leg).\n"
        << "  --tag=<name>    Results file results-<engine>[-dev]-<name>.tsv (ECO_RUN_E2E_TAG).\n"
        << "  --require-hot   eco-run, parity: each eco-run child writes a unit log, and a program\n"
        << "                  that ran fails unless tier-1 code ran in it (sync mode,\n"
        << "                  ECO_RUN_TIER_TEST_SYNC=1: at least one entry and no first call at\n"
        << "                  tier 0; else: at least one unit published). A program with no\n"
        << "                  eligible unit is exempt and listed (ECO_RUN_E2E_REQUIRE_HOT=1).\n"
        << "  --self-test     Run the parity comparison's own cases and exit.\n"
        << "  --help          Show this message.\n";
}

// ----------------------------------------------------------------------------
// --self-test: the canned cases of the parity comparison (plans/eco-run-jit-10-parity-gate.md,
// step 3). Needs no toolchain.
// ----------------------------------------------------------------------------

int self_test() {
    using eco_test::ParityRun;
    using eco_test::ParitySpec;
    const std::string norm_a = "", norm_b = "";
    int failures = 0;
    auto run = [](const std::string& out, int code = 0, int sig = 0, int port = 0) {
        ParityRun r;
        r.output = out; r.exitCode = code; r.termSignal = sig; r.port = port;
        return r;
    };
    auto cmp = [&](const ParityRun& a, const ParityRun& b, const ParitySpec& spec, bool stats_equal) {
        return eco_test::compareParity(a, "native", b, "eco-run", spec, stats_equal, norm_a, norm_b);
    };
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
    const ParitySpec full;
    const std::string stats_tail = "\n=== GC Statistics ===\n\nMinor GC cycles: 3\n[caf-permanent] x\n";
    const std::string header = "\n[gc-stats] normal exit \xE2\x80\x94 printing GC statistics\n";

    // 1. Equal outputs and status.
    expect("1-equal", cmp(run("hello\nworld\n"), run("hello\nworld\n"), full, true), "");
    // 2. Outputs that differ only after the same statistics header.
    {
        const std::string a = "out\n" + header + stats_tail;
        const std::string b = "out\n" + header + "\n=== GC Statistics ===\n\nMinor GC cycles: 9\n";
        expect("2-gc-stats-cut", cmp(run(a), run(b), full, true), "");
    }
    // 3. Different header reasons.
    {
        const std::string a = "out\n" + header + stats_tail;
        const std::string b = "out\n\n[gc-stats] SIGINT \xE2\x80\x94 printing GC statistics\n" + stats_tail;
        expect("3-gc-reason", cmp(run(a), run(b), full, true), "PARITY: gc-stats reason differs");
    }
    // 4. A block in one output only: a difference with equal settings, accepted otherwise.
    {
        const std::string a = "out\n" + header + stats_tail;
        expect("4a-gc-one-run", cmp(run(a), run("out\n"), full, true),
               "PARITY: gc-stats in one run only differs");
        expect("4b-gc-one-run-other-build", cmp(run(a), run("out\n"), full, false), "");
    }
    // 5. The run's own port, as a whole number; a longer number is left alone.
    {
        expect("5a-port", cmp(run("url http://127.0.0.1:40123/x\n", 0, 0, 40123),
                              run("url http://127.0.0.1:40991/x\n", 0, 0, 40991), full, true), "");
        const auto n = eco_test::normalizeForParity("a 140123 b 40123\n", 40123, {});
        expect("5b-port-whole-number",
               n.text == "a 140123 b <ECO_TEST_PORT>\n" ? std::string() : n.text, "");
    }
    // 6. A mask makes a timing line agree; without it line 1 differs.
    {
        ParitySpec masked;
        masked.masks.push_back("took [0-9]+ ms");
        expect("6a-mask", cmp(run("took 12 ms\n"), run("took 345 ms\n"), masked, true), "");
        const std::string d = cmp(run("took 12 ms\n"), run("took 345 ms\n"), full, true);
        expect("6b-no-mask", d.find("first difference at line 1") != std::string::npos ? d : std::string(),
               "PARITY: output differs");
    }
    // 7. Exit status; exit-only ignores the output.
    {
        expect("7a-exit-status", cmp(run("x\n", 0), run("x\n", 1), full, true), "PARITY: exit status differs");
        ParitySpec exit_only;
        exit_only.mode = ParitySpec::Mode::ExitOnly;
        exit_only.reason = "self-test";
        expect("7b-exit-only", cmp(run("x\n", 3), run("y\n", 3), exit_only, true), "");
    }
    // 8. A signal against an exit with the same shell status.
    expect("8-signal", cmp(run("x\n", 130, 2), run("x\n", 130, 0), full, true), "PARITY: signal differs");
    // 9. Unordered: the same lines in any order agree; a multiset difference does not.
    {
        ParitySpec unordered;
        unordered.mode = ParitySpec::Mode::Unordered;
        unordered.reason = "self-test";
        expect("9a-unordered", cmp(run("a\nb\nc\n"), run("c\na\nb\n"), unordered, true), "");
        expect("9b-unordered-count", cmp(run("a\nb\n"), run("a\nb\nb\n"), unordered, true),
               "PARITY: output lines differs");
    }
    // 10. No address rule.
    expect("10-no-address-rule", cmp(run("p 0x7f12ab34cd00\n"), run("p 0x55aa00112233\n"), full, true),
           "PARITY: output differs");
    // 11. The directive parser: modes, the reason, a bad mask, two lines.
    {
        auto throws = [](const std::string& src) {
            try {
                (void)eco_test::parityDirectives(src);
            } catch (const std::exception&) {
                return true;
            }
            return false;
        };
        const ParitySpec p = eco_test::parityDirectives(
            "-- PARITY: unordered two threads print\n-- PARITY-MASK: took [0-9]+ ms\n");
        const bool ok = p.mode == ParitySpec::Mode::Unordered && p.reason == "two threads print" &&
                        p.masks.size() == 1 && throws("-- PARITY: sometimes x\n") &&
                        throws("-- PARITY: skip\n") && throws("-- PARITY-MASK: (\n") &&
                        throws("-- PARITY: skip a\n-- PARITY: skip b\n") &&
                        throws("-- PARITY: level\n") &&
                        eco_test::parityDirectives("-- PARITY: level folds at -O2\n").mode == ParitySpec::Mode::Level &&
                        eco_test::parityDirectives("-- PARITY-MASK: x\n").mode == ParitySpec::Mode::Full;
        expect("11-directives", ok ? std::string() : std::string("parser"), "");
    }
    // 11b. `-- PARITY: level`: which eco-run flag sets leave every unit at the native level. The
    // comparison of a level test that runs is the full one (case 1).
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
        const ParitySpec level = eco_test::parityDirectives("-- PARITY: level folds at -O2\n");
        const std::string same = cmp(run("a\nb\n"), run("a\nb\n"), level, true);
        const std::string differs = cmp(run("a\nb\n"), run("b\na\n"), level, true);
        expect("11b-level", ok && same.empty() && differs.rfind("PARITY: output differs", 0) == 0
                                ? std::string() : std::string("level"), "");
    }
    // 12. --require-hot on hand-made unit logs (plans/eco-run-tiering-10-switch-on.md).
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
        expect("12a-sync-ran", got(head + hot + row("entries=2 first_calls_tier0=0 published=1"), true), "pass");
        expect("12b-sync-no-entry", got(head + hot + row("entries=0 first_calls_tier0=0 published=1"), true),
               "tier leg: tier-1 code did not run (0 entries, 0 first calls at tier 0)");
        expect("12c-sync-tier0-call", got(head + hot + row("entries=5 first_calls_tier0=1 published=2"), true),
               "tier leg: tier-1 code did not run (5 entries, 1 first calls at tier 0)");
        expect("12d-hot-rows-are-not-evidence", got(head + hot + hot, true),
               "tier leg: no tier-check row (tiering did not run)");
        expect("12e-drain-published", got(head + row("entries=0 first_calls_tier0=0 published=1"), false), "pass");
        expect("12f-drain-none", got(head + row("entries=0 first_calls_tier0=0 published=0"), false),
               "tier leg: no Hot unit");
        const std::string none = "# eco-run unit log tier=on tier_hot_ms=0 tier_level=2 tier_threads=2 tier_eligible=0\n";
        expect("12g-no-eligible-unit", got(none + row("entries=0 first_calls_tier0=0 published=0"), true),
               "exempt: tier leg: no eligible unit");
        expect("12h-ten-eligible-is-not-zero",
               got("# eco-run unit log tier=on tier_eligible=10\n" + row("entries=0 first_calls_tier0=0 published=0"), true),
               "tier leg: tier-1 code did not run (0 entries, 0 first calls at tier 0)");
        expect("12i-empty-log", got("", true), "tier leg: no tier-check row (tiering did not run)");
    }
    std::cout << (failures == 0 ? "self-test: all cases pass\n" : "self-test: FAILED\n");
    return failures == 0 ? 0 : 1;
}

// One line of a results file; tabs and newlines in the reason become blanks.
std::string results_line(const TestResult& r, const char* verdict, const std::string& reason) {
    std::string why = reason;
    for (char& c : why)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return r.display_name + "\t" + verdict + "\t" + r.native_status + "\t" + r.eco_run_status + "\t" + why;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--exec-wrapped") return exec_wrapped(argc, argv);
    if (argc >= 2 && std::string(argv[1]) == "--self-test") return self_test();
    Args args = parse_args(argc, argv);
    if (args.help) { print_help(argv[0]); return args.bad ? 2 : 0; }
    if (args.bad) return 2;

    std::vector<TestCase> cases = discover_all(args);
    std::vector<TestResult> missing_listed;   // --list-file names that discovery does not find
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
    // Never two runs of one runner tree at once (Design 11): the lock lives as long as the process.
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
        // eco-run's crash report is a declared difference from the native executable
        // (plans/eco-run-jit-15-tooling-and-release.md, Step 9; SYS_011): off, so a crash
        // compares equal.
        ::setenv("ECO_RUN_CRASH_REPORT", "0", 1);
    }

    // Set skipped tests aside before the warm-up split so a skipped
    // test is never picked as a package's warm-up compile.
    std::vector<TestCase> skipped;
    {
        std::vector<TestCase> runnable;
        for (auto& c : cases)
            (c.skip_reason.empty() ? runnable : skipped).push_back(std::move(c));
        cases = std::move(runnable);
    }

    // Start the in-process test HTTP server (singleton) and publish its URLs
    // in the environment the spawned executables inherit. Mirrors what
    // main.cpp does for the JIT suite.
    prepare_http_server();

    // Pre-clean every compiler-version dir (`<pkg>/eco-stuff/<version>/`, which
    // holds the per-test builddirs `<version>/aot_e2e_<stem>/`) in each touched
    // shadow, keeping only the harness's own `mlir/` output dir. A stale
    // builddir from a prior run used to survive here (the old check named
    // `1.0.0` and `eco-stuff/aot_e2e_*`, neither of which exists). Nothing is
    // compiled, and the JIT suite's tree is never touched, with --mlir-from=jit.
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

    // Two-phase execution mirroring mlir-equivalence: a serial warm-up of one
    // test per package primes the shared `~/.eco` package caches, then the
    // rest run in parallel. Without this, concurrent compiles
    // in the same package can race to populate the cache and surface
    // "CORRUPT CACHE" diagnostics. With --mlir-from=jit nothing is compiled.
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

    // ECO_TEST_TIMES=1 (as for the JIT suites, SpawnedChildren.hpp): each result line also shows
    // the wall seconds of the compile, lower and run steps, e.g. `[1.92 + 0.80 + 0.01 s]`, and
    // in the eco-run and parity engines the eco-run run's.
    const bool show_times = eco_test::showChildTimes();
    auto step_times = [&](const TestResult& r) {
        std::ostringstream t;
        t << std::fixed << std::setprecision(2) << " [" << std::max(r.compile_s, 0.0) << " + "
          << std::max(r.lower_s, 0.0) << " + " << std::max(r.run_s, 0.0);
        if (eco_run_engine) t << " + eco-run " << std::max(r.eco_run_s, 0.0);
        t << " s]";
        return t.str();
    };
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
        } else if (r.both_fail) {
            std::cout << g_color.yellow() << "BOTH-FAIL" << g_color.reset()
                      << "  " << r.display_name;
            if (show_times) std::cout << step_times(r);
            std::cout << g_color.dim() << "  (" << r.failure_reason << ")"
                      << g_color.reset() << "\n";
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
        // The engine, the MLIR source, the binary and the full eco-run option list (Design 2a item 5).
        std::ostringstream cmd;
        for (const auto& w : eco_run_command(args, "<tree>/<pkg>/aot-bin/<stem>",
                                             "<tree>/<pkg>/run-out/<stem>.eco-run.ready",
                                             "<mlir>"))
            cmd << (cmd.tellp() > 0 ? " " : "") << w;
        std::cout << g_color.bold() << "[eco-run-e2e] engine=" << engine_name(args.engine)
                  << " mlir-from=" << (args.mlirFrom == MlirFrom::Jit ? "jit" : "compile")
                  << " eco-run=" << args.ecoRun << (args.ecoRunFromEnv ? " (ECO_RUN)" : "")
                  << (args.paritySelf ? " parity-self" : "")
                  << (args.checksParityOnly ? " checks=parity-only" : "")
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

    // Largest sources first: the slowest tests are the huge generated ones (WideRecord1100Test,
    // WideClosureArity2047Test: 15-65 s of compile and lowering against a median of about 1 s), and
    // started last, in name order, they ran alone at the end with the other workers idle.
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

    std::size_t passed = 0, failed = 0, xfailed = 0, skipped_runs = 0, both_failed = 0,
                startup_failures = 0;
    long max_rss = -1;
    std::string max_rss_test;
    for (const auto& r : results) {
        if (r.skipped) skipped_runs++;
        else if (r.both_fail) both_failed++;
        else (r.passed ? passed : failed)++;
        if (!r.xfail_note.empty() && r.xfail_note.rfind("XFAIL:", 0) == 0) xfailed++;
        if (r.startup_failure) startup_failures++;
        if (r.eco_run_rss_kib > max_rss) {
            max_rss = r.eco_run_rss_kib;
            max_rss_test = r.display_name;
        }
    }

    // The results file (Design step 4 item 8), and results-last.tsv for a run without --filter.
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
                                : r.both_fail ? "BOTH-FAIL"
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
              << (eco_run_engine ? " (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR, PORT-HOST, PARITY-LEVEL, JIT-SUITE)\n"
                                 : " (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR)\n")
              << "Of the passes, expected failures: " << xfailed << " (XFAIL-NATIVE)\n";
    if (eco_run_engine) {
        std::cout << "Both runs failed their checks alike: " << both_failed << " (BOTH-FAIL)\n"
                  << "eco-run start-up failures: " << startup_failures << "\n"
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
