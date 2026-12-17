// aot_e2e_main.cpp — AOT E2E test runner.
//
// For each Elm test source in the starter set (Step A) or the full corpus
// (Step B):
//   1. Compile `.elm` -> `.mlir` via Stage 3's eco-boot-2-runner.js
//      (the kernel-IO, fixed-point-verified JS compiler — same compiler
//      Stage 5 uses to produce eco-compiler.mlir).
//   2. Lower `.mlir` -> native ELF via eco-boot-native.
//   3. Run the ELF, capture stdout/stderr, verify against `-- CHECK:` /
//      `-- CHECK-NOT:` patterns in the test source.
//
// A test that declares ports `echoOut` and `echoIn` talks to the harness through
// them, which a standalone executable cannot: it is lowered to a shared library
// (`<name>.so`) instead and run by aot-port-host (aot_port_host.cpp), which gives it
// the JIT harness's port echo through the embedding API.
//
// A test with a `-- SKIP-AOT: <reason>` line is listed as skipped and not run
// (see skip_aot_reason), as is a `-- LINUX-ONLY: <reason>` test on another host
// (eco_test::hostSkipReason).
//
// Outputs land under ${BUILD_DIR}/test/aot-e2e/<pkg>/ so they do not
// collide with the JIT E2E suite's outputs (which live at
// ${BUILD_DIR}/test/<pkg>/).
//
// Concurrency capped at 4 by default (override with AOT_E2E_JOBS=<N>).
//
// Prerequisites (CMake handles via DEPENDS):
//   - test/aot-e2e/<pkg>/ shadow tree (configure-time scaffold)
//   - build/compiler/build-kernel/bin/eco-boot-2.js + runner (Stage 3)
//   - build/runtime/src/codegen/eco-boot-native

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
#include <sys/resource.h>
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

bool preflight() {
    bool ok = true;
    auto check = [&](const char* path) {
        if (!fs::exists(path)) {
            std::cerr << g_color.red() << "[aot-e2e] missing: " << path
                      << g_color.reset() << "\n";
            ok = false;
        }
    };
    check(ECO_BOOT_2_RUNNER);
    check(ECO_BOOT_NATIVE);
    check(ECO_AOT_PORT_HOST);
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
    std::string aot_shadow;    // absolute path to AOT shadow dir (cwd for compile)
    std::string display_name;  // "<pkg>/<stem>"
    std::string skip_reason;   // non-empty: "SKIP-AOT: <why>" / "LINUX-ONLY: <why>", not run
    std::optional<std::string> xfail_reason;  // `-- XFAIL-NATIVE: <why>` (CheckPatterns.hpp)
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

std::vector<TestCase> discover_all() {
    std::vector<TestCase> cases;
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
            tc.aot_shadow   = std::string(BUILD_DIR "/test/aot-e2e/") + pkg;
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
// ----------------------------------------------------------------------------

struct ProcResult {
    int exit_code = -1;
    int term_signal = 0;
    std::string output;        // stdout + stderr merged
};

ProcResult spawn_capture(const std::vector<std::string>& argv,
                          const std::vector<std::string>& extra_env,
                          const std::string& cwd,
                          const std::optional<std::string>& stdin_text = std::nullopt) {
    // plans/spawn-not-fork.md: spawned (posix_spawn / CreateProcessW), never forked.
    eco_test::CapturedRun run = eco_test::runCaptured(argv, extra_env, cwd, stdin_text);
    ProcResult r;
    r.exit_code = run.exitCode;
    r.term_signal = run.termSignal;
    r.output = std::move(run.output);
    return r;
}

// ----------------------------------------------------------------------------
// Per-test driver.
// ----------------------------------------------------------------------------

struct TestResult {
    std::string display_name;
    bool passed = false;
    bool ran = false;          // the ELF was run (a compile/link failure never XFAILs)
    std::string failure_reason;
    std::string failure_detail;
    std::string xfail_note;    // non-empty: an expected failure reported as a pass
    // Wall seconds of each step that ran (-1: did not run), shown with ECO_TEST_TIMES=1.
    double compile_s = -1, lower_s = -1, run_s = -1;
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

// Runs the ELF with the test's child-environment directives (CheckPatterns.hpp):
// `-- ENV:` in its environment (after the ECO_TEST_PORT entry), the rest through
// exec_wrapped. Throws std::runtime_error on a malformed directive.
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

// Runs the lowered test: the ELF itself, or for a port-echo or stress test
// aot-port-host with the test's shared library.
ProcResult run_elf(const std::string& elf_path, const std::string& cwd,
                   const std::string& src,
                   const std::optional<std::string>& stdin_text) {
    std::vector<std::string> argv = { elf_path };
    if (needs_port_host(src)) argv = { ECO_AOT_PORT_HOST, elf_path };
    // A free port per test, as ECO_TEST_PORT (TestPort.hpp,
    // plans/eco-system-library.md Phase 7 step 7.4).
    std::vector<std::string> env;
    if (uses_stress_flags(src)) env.push_back("ECO_AOT_FLAGS_JSON=" + stress_flags_json());
    std::vector<std::pair<std::string, std::string>> known;
    if (int port = eco_test::pickFreeTcpPort(); port > 0) {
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
    if (!unset.empty() || fsize || delay) {
        argv = {eco_test::selfExePath(), "--exec-wrapped",
                fsize ? std::to_string(*fsize) : "-", delay ? std::to_string(*delay) : "-"};
        argv.insert(argv.end(), unset.begin(), unset.end());
        argv.push_back("--");
        if (needs_port_host(src)) argv.push_back(ECO_AOT_PORT_HOST);
        argv.push_back(elf_path);
    }
    return spawn_capture(argv, env, cwd, stdin_text);
}

TestResult run_one_unmarked(const TestCase& tc) {
    TestResult r;
    r.display_name = tc.display_name;

    // Per-test output paths inside the AOT shadow.
    fs::path mlir_dir = fs::path(tc.aot_shadow) / "eco-stuff" / "mlir";
    fs::path bin_dir  = fs::path(tc.aot_shadow) / "aot-bin";
    fs::path run_dir  = fs::path(tc.aot_shadow) / "run-out";
    fs::create_directories(mlir_dir);
    fs::create_directories(bin_dir);
    fs::create_directories(run_dir);

    // Read first: a port-echo or stress test is lowered to a shared library (needs_port_host).
    auto src = slurp(tc.elm_file);
    if (!src) {
        r.failure_reason = "Failed to read source file " + tc.elm_file;
        return r;
    }
    const std::string mlir_out = (mlir_dir / (tc.stem + ".mlir")).string();
    const std::string elf_out  = (bin_dir / (needs_port_host(*src) ? tc.stem + ".so" : tc.stem)).string();
    const std::string out_log  = (run_dir / (tc.stem + ".out")).string();

    // Wipe any prior outputs.
    std::error_code ignore;
    fs::remove(mlir_out, ignore);
    fs::remove(elf_out, ignore);
    fs::remove(out_log, ignore);

    // 1. Elm -> MLIR via eco-boot-2-runner.js.
    {
        const auto t0 = std::chrono::steady_clock::now();
        ProcResult p = compile_to_mlir(tc, mlir_out);
        r.compile_s = seconds_since(t0);
        if (p.exit_code != 0 || !fs::is_regular_file(mlir_out)) {
            r.failure_reason = "Elm->MLIR failed (exit " + std::to_string(p.exit_code) + ")";
            r.failure_detail = truncated_tail(p.output);
            return r;
        }
    }

    // 2. MLIR -> ELF via eco-boot-native.
    {
        const auto t0 = std::chrono::steady_clock::now();
        ProcResult p = lower_to_elf(mlir_out, elf_out, tc.aot_shadow);
        r.lower_s = seconds_since(t0);
        if (p.exit_code != 0 || !fs::is_regular_file(elf_out)) {
            r.failure_reason = "MLIR->ELF failed (exit " + std::to_string(p.exit_code) + ")";
            r.failure_detail = truncated_tail(p.output);
            return r;
        }
    }

    // Directives read before the run: `-- STDIN:` feeds the ELF's stdin
    // (default /dev/null), `-- EXIT:` is checked below when present.
    std::optional<int> expected_exit;
    try {
        expected_exit = eco_test::extractExitDirective(*src);
    } catch (const std::exception& e) {
        r.failure_reason = e.what();
        return r;
    }
    const std::optional<std::string> stdin_text = eco_test::extractStdinDirective(*src);

    // 3. Run the ELF and capture stdout/stderr.
    //
    // Exit code is NOT used as a pass/fail oracle unless the test has an
    // `-- EXIT: <n>` directive (plans/eco-system-library.md Phase 1 step 8c).
    // Many Elm test programs return UI values (e.g. `Html.text "hello"`) from
    // main and have no meaningful exit-status semantics — they "succeed" by
    // producing the expected stdout. Only signal termination (SIGSEGV,
    // SIGABRT, etc.) is an unconditional fail; everything else defers to the
    // CHECK-pattern oracle below.
    std::string elf_output;
    int elf_exit = 0;
    {
        r.ran = true;
        ProcResult p;
        const auto t0 = std::chrono::steady_clock::now();
        try {
            p = run_elf(elf_out, tc.aot_shadow, *src, stdin_text);
            r.run_s = seconds_since(t0);
        } catch (const std::exception& e) {
            r.ran = false;   // never an XFAIL
            r.failure_reason = std::string("bad test directive: ") + e.what();
            return r;
        }
        elf_output = p.output;
        elf_exit = p.exit_code;
        std::ofstream(out_log) << elf_output;
        if (p.term_signal != 0) {
            r.failure_reason = "ELF crashed (signal " +
                               std::to_string(p.term_signal) + ")";
            r.failure_detail = truncated_tail(elf_output);
            return r;
        }
    }

    if (expected_exit && elf_exit != *expected_exit) {
        r.failure_reason = "ELF exited with status " + std::to_string(elf_exit) +
                           ", expected " + std::to_string(*expected_exit) + " (-- EXIT:)";
        r.failure_detail = "Captured ELF output:\n" + truncated_tail(elf_output);
        return r;
    }

    // 4. Verify CHECK patterns against the captured output.
    auto patterns = eco_test::extractCheckPatterns(
        *src, "-- CHECK:", "-- CHECK-NOT:");
    if (patterns.empty()) {
        // No directives — treat the run as informational pass (matches the
        // mlir-equivalence policy of "compile succeeds = pass" when there's
        // no further oracle).
        r.passed = true;
        return r;
    }
    // Order-insensitive like the JIT E2E host (ElmE2ETestBase.hpp).
    std::string err = eco_test::verifyPatterns(elf_output, patterns,
                                               eco_test::CheckOrder::Unordered);
    if (!err.empty()) {
        r.failure_reason = err;
        std::ostringstream d;
        d << "ELF exited with status " << elf_exit << "\n"
          << "Captured ELF output:\n" << truncated_tail(elf_output);
        r.failure_detail = d.str();
        return r;
    }
    r.passed = true;
    return r;
}

// Applies `-- XFAIL-NATIVE:`: a run that fails its checks passes with a note,
// one that passes fails (XPASS), so a stale mark cannot linger.
TestResult run_one(const TestCase& tc) {
    TestResult r = run_one_unmarked(tc);
    if (!tc.xfail_reason || !r.ran) return r;
    if (!r.passed) {
        r.passed = true;
        r.xfail_note = "XFAIL: " + *tc.xfail_reason + " -- " + r.failure_reason;
        r.failure_reason.clear();
        r.failure_detail.clear();
    } else {
        r.passed = false;
        r.failure_reason = "XPASS: the test passes natively; remove its -- XFAIL-NATIVE line";
    }
    return r;
}

// ----------------------------------------------------------------------------
// Driver: arg parsing, parallel execution, summary print.
// ----------------------------------------------------------------------------

struct Args {
    std::string filter;
    int jobs = 0;  // 0 = not set; resolved to hardware_concurrency in parse_args
    bool help = false;
    bool list = false;
};

// Default parallelism: system cores when known, else 4. Mirrors
// ElmE2ETestBase::getMaxParallelCompilations so both E2E suites scale
// identically out of the box.
int default_jobs() {
    unsigned int cores = std::thread::hardware_concurrency();
    return cores > 0 ? static_cast<int>(cores) : 4;
}

Args parse_args(int argc, char** argv) {
    Args a;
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
        } else {
            std::cerr << "Unknown arg: " << s << "\n";
            a.help = true;
        }
    }
    if (const char* env = std::getenv("AOT_E2E_JOBS")) {
        int v = std::atoi(env);
        if (v > 0) a.jobs = v;
    }
    if (a.jobs <= 0) a.jobs = default_jobs();
    if (a.jobs < 1) a.jobs = 1;
    if (a.jobs > 16) a.jobs = 16;
    return a;
}

void print_help(const char* prog) {
    std::cout
        << "Usage: " << prog << " [--filter <pat>] [--jobs <N>] [--list]\n"
        << "\n"
        << "Compiles each Elm E2E test via Stage 3's eco-boot-2.js, lowers to\n"
        << "native ELF via eco-boot-native, runs the binary, and verifies its\n"
        << "stdout against `-- CHECK:` / `-- CHECK-NOT:` patterns.\n"
        << "\n"
        << "  --filter <pat>  Only run tests whose display name contains <pat>.\n"
        << "  --jobs <N>      Concurrent tests (default: number of system cores).\n"
        << "                  Override via AOT_E2E_JOBS or this flag.\n"
        << "  --list          List discovered tests and exit.\n"
        << "  --help          Show this message.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--exec-wrapped") return exec_wrapped(argc, argv);
    Args args = parse_args(argc, argv);
    if (args.help) { print_help(argv[0]); return 0; }
    if (!preflight()) return 2;

    std::vector<TestCase> cases = discover_all();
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
    if (cases.empty()) {
        std::cerr << "no tests matched filter \"" << args.filter << "\"\n";
        return 1;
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
    // AOT shadow, keeping only the harness's own `mlir/` output dir. A stale
    // builddir from a prior run used to survive here (the old check named
    // `1.0.0` and `eco-stuff/aot_e2e_*`, neither of which exists).
    {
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
    // "CORRUPT CACHE" diagnostics.
    std::vector<TestCase> warmup;
    std::vector<TestCase> rest;
    {
        std::unordered_set<std::string> seen;
        for (auto& c : cases) {
            if (seen.insert(c.aot_shadow).second) {
                warmup.push_back(c);
            } else {
                rest.push_back(c);
            }
        }
    }

    std::vector<TestResult> results;
    results.reserve(cases.size());
    std::mutex results_mu;

    // ECO_TEST_TIMES=1 (as for the JIT suites, SpawnedChildren.hpp): each result line also shows
    // the wall seconds of the compile, lower and run steps, e.g. `[1.92 + 0.80 + 0.01 s]`.
    const bool show_times = eco_test::showChildTimes();
    auto step_times = [](const TestResult& r) {
        std::ostringstream t;
        t << std::fixed << std::setprecision(2) << " [" << std::max(r.compile_s, 0.0) << " + "
          << std::max(r.lower_s, 0.0) << " + " << std::max(r.run_s, 0.0) << " s]";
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

    std::cout << g_color.bold() << "[aot-e2e] running " << cases.size()
              << " tests (jobs=" << args.jobs << ", " << skipped.size()
              << " skipped)\n" << g_color.reset();
    for (const auto& tc : skipped) {
        std::cout << g_color.dim() << "SKIP  " << tc.display_name << "  ("
                  << tc.skip_reason << ")" << g_color.reset() << "\n";
    }

    for (const auto& tc : warmup) emit(run_one(tc));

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
                    emit(run_one(rest[i]));
                }
            });
        }
        for (auto& w : workers) w.join();
    }

    std::size_t passed = 0, failed = 0, xfailed = 0;
    for (const auto& r : results) {
        (r.passed ? passed : failed)++;
        if (!r.xfail_note.empty()) xfailed++;
    }

    std::cout << "\n"
              << g_color.bold() << "=== AOT E2E Summary ===\n" << g_color.reset()
              << "Tests run:    " << results.size() << "\n"
              << "Tests passed: " << g_color.green() << passed << g_color.reset() << "\n"
              << "Tests failed: " << (failed ? g_color.red() : g_color.dim())
              << failed << g_color.reset() << "\n"
              << "Tests skipped: " << skipped.size() << " (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR)\n"
              << "Of the passes, expected failures: " << xfailed << " (XFAIL-NATIVE)\n"
              << "\nResult: " << (failed == 0 ? g_color.green() : g_color.red())
              << (failed == 0 ? "PASSED" : "FAILED") << g_color.reset() << "\n";

    return failed == 0 ? 0 : 1;
}
