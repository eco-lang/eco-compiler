// eco's compiler is an Elm program that exists both as JavaScript run by node and as a native executable, and the two
// must behave alike. This program compiles Elm test programs with both and compares the MLIR they write. If both were
// built from the same sources, a difference points to a fault in one of them, for example in the back end that built
// the native one, in the runtime, or in a C++ kernel function that differs from its JavaScript twin.
//
// The two compilers are named after the bootstrap stages that produce them. Stage 2 is `eco-boot.js`, run by node
// through `eco-boot-runner.js`. Stage 6 is `eco-compiler`, the native executable. All three files must exist, or the
// program exits with status 2.
//
// The sources are the files named `*Test.elm` or `*Stress.elm` directly inside the `src` directory of each package that
// `test_package_dirs` lists. For each source:
//   1. Stage 2 compiles it to MLIR, written in binary form.
//   2. Stage 6 does the same, unless step 1 failed.
//   3. The test passes if both compiles succeeded and the two files are equal byte for byte.
//
// The two compiles use separate project caches, but they share the compiled packages in the eco home, the directory
// where eco keeps packages for all projects. A package that Stage 2 has compiled is normally reused by Stage 6.
//
// Before compiling, the program deletes the project caches of each selected package, including those that other test
// runners left there. The exit status is 0 if every test passed, 1 if one failed or none was selected, and 2 if a
// compiler is missing.
//
// Among what is not tested: whether the MLIR is correct, since both compilers may be wrong in the same way; whether it
// can be lowered or run; the test packages that `test_package_dirs` leaves out; the text form of MLIR and the other
// output formats; and a difference in how the two compile a package, when either finds it already compiled in the eco
// home.
//
// Directives in a source, such as `-- CONFIG:` and `-- COMPILE-ERROR:`, are not read. A test fails if a compiler
// refuses its source, even where the source says that it should.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "NodeBigStack.hpp"
#include "SpawnedChildren.hpp"

namespace fs = std::filesystem;

/// The root of the source tree, which the build defines. The fallback is used only when it does not.
#ifndef REPO_ROOT
#define REPO_ROOT "/work"
#endif

/// The CMake build directory, which the build defines. The fallback is used only when it does not.
///
/// `<BUILD_DIR>/test/<package>` is a shadow of the package's directory in the source tree, made when CMake configures:
/// a copy of `elm.json` and a link to `src`. The compilers run in the shadow, so their caches stay out of the source
/// tree.
#ifndef BUILD_DIR
#define BUILD_DIR "/work/build"
#endif

namespace {

/// The terminal escape sequences for coloured output. Each function returns its sequence, or an empty string when
/// `enabled` is false. The returned strings are literals, valid for the whole run.
struct Color {
    bool enabled;
    /// Returns the sequence that starts red text.
    const char* red() const     { return enabled ? "\033[31m" : ""; }
    /// Returns the sequence that starts green text.
    const char* green() const   { return enabled ? "\033[32m" : ""; }
    /// Returns the sequence that starts yellow text.
    const char* yellow() const  { return enabled ? "\033[33m" : ""; }
    /// Returns the sequence that starts cyan text.
    const char* cyan() const    { return enabled ? "\033[36m" : ""; }
    /// Returns the sequence that starts grey text.
    const char* dim() const     { return enabled ? "\033[90m" : ""; }
    /// Returns the sequence that starts bold text.
    const char* bold() const    { return enabled ? "\033[1m"  : ""; }
    /// Returns the sequence that ends any colour or bold.
    const char* reset() const   { return enabled ? "\033[0m"  : ""; }
};

/// The colours of all output, enabled when standard output is a terminal. Messages on standard error follow it too.
Color g_color{ static_cast<bool>(isatty(fileno(stdout))) };

/// One Elm source to compile with both compilers.
struct TestCase {
    std::string package_dir;   ///< The package's shadow directory, in which the compilers run.
    std::string elm_file;      ///< Absolute path of the source.
    std::string display_name;  ///< `<package>/<file name without .elm>`. The filter matches against it.
};

/// Which of the two compilers a compile uses.
enum class Side { Stage2, Stage6 };
/// Returns the name of `s`, as a literal valid for the whole run.
const char* side_name(Side s) { return s == Side::Stage2 ? "Stage2" : "Stage6"; }

/// How a finished child process ended, and the end of what it printed.
struct ProcResult {
    int exit_code = -1;       ///< 128 plus the signal number if a signal ended it, 127 if it could not be started.
    int term_signal = 0;      ///< The signal that ended it, or 0.
    std::string stderr_tail;  ///< The end of its standard output and error together, or why it could not be started.
};

/// The outcome of one `TestCase`.
struct TestResult {
    std::string display_name;
    bool passed = false;
    std::string failure_reason;     ///< One line. Empty if the test passed.
    std::string failure_detail;     ///< The failed compiler's output, or where the files differ. May be empty.
    std::string stage2_bin_path;    ///< Where Stage 2 was told to write. The file may not exist after a failure.
    std::string stage6_bin_path;    ///< Where Stage 6 writes, if it is run. The file may not exist after a failure.
};

// ----------------------------------------------------------------------------
// Running a child process and capturing its output.
// ----------------------------------------------------------------------------

/// Runs the program `argv[0]` with the arguments that follow it, waits for it to end, and returns how it ended.
///
/// The child runs in `cwd`, with this process's environment plus the `KEY=VALUE` strings of `extra_env`. If its
/// standard output and standard error together exceed `stderr_cap` bytes, only the last `stderr_cap` bytes are
/// returned, after a line saying that the rest was cut. There is no time limit: a child that hangs blocks the caller
/// for good.
ProcResult spawn_capture(const std::vector<std::string>& argv,
                          const std::vector<std::string>& extra_env,
                          const std::string& cwd,
                          std::size_t stderr_cap = 8192) {
    eco_test::CapturedRun run = eco_test::runCaptured(argv, extra_env, cwd);
    ProcResult r;
    r.exit_code = run.exitCode;
    r.term_signal = run.termSignal;
    if (run.output.size() > stderr_cap) {
        r.stderr_tail = "... (truncated) ...\n" + run.output.substr(run.output.size() - stderr_cap);
    } else {
        r.stderr_tail = std::move(run.output);
    }
    return r;
}

// ----------------------------------------------------------------------------
// Test case discovery.
// ----------------------------------------------------------------------------

/// Returns the shadow directories of the packages whose tests are compiled. The reference is valid for the whole run.
///
/// The list is kept by hand, separately from `ELM_TEST_PACKAGES` in `test/CMakeLists.txt`, which names more packages.
const std::vector<std::string>& test_package_dirs() {
    static const std::vector<std::string> dirs = {
        BUILD_DIR "/test/elm",
        BUILD_DIR "/test/elm-core",
        BUILD_DIR "/test/elm-bytes",
        BUILD_DIR "/test/elm-http",
        BUILD_DIR "/test/elm-json",
        BUILD_DIR "/test/elm-parser",
        BUILD_DIR "/test/elm-random",
        BUILD_DIR "/test/elm-regex",
        BUILD_DIR "/test/elm-time",
        BUILD_DIR "/test/elm-url",
        BUILD_DIR "/test/eco-mlir",
        BUILD_DIR "/test/eco-elm",
        BUILD_DIR "/test/eco-elm-bytes",
        BUILD_DIR "/test/eco-elm-core",
        BUILD_DIR "/test/eco-elm-json",
        BUILD_DIR "/test/eco-elm-regex",
        BUILD_DIR "/test/elm-explorations",
        BUILD_DIR "/test/eco-kernel",
        BUILD_DIR "/test/stress-elm",
    };
    return dirs;
}

/// Returns the test sources of every package in `test_package_dirs`, sorted by display name.
///
/// Subdirectories of `src` are not searched, and a package without a `src` directory is skipped without a message.
std::vector<TestCase> discover_tests() {
    std::vector<TestCase> cases;
    for (const auto& pkg : test_package_dirs()) {
        fs::path src = fs::path(pkg) / "src";
        if (!fs::is_directory(src)) continue;
        for (const auto& ent : fs::directory_iterator(src)) {
            if (!ent.is_regular_file()) continue;
            const fs::path& p = ent.path();
            if (p.extension() != ".elm") continue;
            std::string stem = p.stem().string();
            if (stem.size() < 4) continue;
            const bool is_test   = stem.rfind("Test")   == stem.size() - 4;
            const bool is_stress = stem.size() >= 6 && stem.rfind("Stress") == stem.size() - 6;
            if (!is_test && !is_stress) continue;

            TestCase tc;
            tc.package_dir  = pkg;
            tc.elm_file     = fs::absolute(p).string();
            tc.display_name = fs::path(pkg).filename().string() + "/" + stem;
            cases.push_back(std::move(tc));
        }
    }
    std::sort(cases.begin(), cases.end(), [](const TestCase& a, const TestCase& b) {
        return a.display_name < b.display_name;
    });
    return cases;
}

// ----------------------------------------------------------------------------
// Per-test driver.
// ----------------------------------------------------------------------------

/// The Stage 2 compiler. The program checks that it exists, and `ECO_BOOT_RUNNER` loads it.
const char* ECO_BOOT_JS     = BUILD_DIR  "/compiler/build-kernel/bin/eco-boot.js";
/// The script node is given to run the Stage 2 compiler.
const char* ECO_BOOT_RUNNER = BUILD_DIR  "/compiler/build-kernel/bin/eco-boot-runner.js";
/// The Stage 6 compiler, a native executable.
const char* ECO_COMPILER    = BUILD_DIR  "/compiler/build-kernel/bin/eco-compiler";
/// The source of the `eco/kernel` package, which both compilers are told to use.
const char* ECO_KERNEL_DIR  = REPO_ROOT "/eco-kernel";

/// Returns whether the files of both compilers exist, naming each missing one on standard error. It does not check for
/// node, nor whether the files are up to date.
bool preflight() {
    bool ok = true;
    auto check = [&](const char* path) {
        if (!fs::is_regular_file(path)) {
            std::cerr << g_color.red() << "[mlir-equivalence] missing: " << path << g_color.reset() << "\n";
            ok = false;
        }
    };
    check(ECO_BOOT_JS);
    check(ECO_BOOT_RUNNER);
    check(ECO_COMPILER);
    if (!ok) {
        std::cerr << "Run guides/bootstrap.md stages 1..6 first.\n";
    }
    return ok;
}

/// Returns the `--builddir` name for compiling the test `test_stem` with the compiler `side`.
///
/// The compiler keeps its project caches in `<package_dir>/eco-stuff/<version>/<name>`. A name for each test and
/// compiler keeps concurrent compiles apart, and stops one compiler from reading what the other compiled from the
/// project. The compiler refuses a name that contains a slash.
std::string builddir_name(const std::string& test_stem, Side side) {
    return "mlir_eq_" + test_stem + (side == Side::Stage2 ? "_s2" : "_s6");
}

/// Compiles `tc` with the compiler `side` to binary MLIR in the file `mlir_out`, and returns how the compiler ended.
///
/// `builddir` is the name from `builddir_name`, and `mlir_out` must end in `.mlir`, which is what selects MLIR output.
ProcResult run_stage(Side side,
                     const TestCase& tc,
                     const std::string& builddir,
                     const std::string& mlir_out) {
    std::vector<std::string> argv;
    auto push_common = [&](std::vector<std::string>& a) {
        a.emplace_back("make");
        // Optimized mode refuses `Debug.*` unless `--debug` is given, and the test programs print through `Debug.log`.
        a.emplace_back("--optimize");
        a.emplace_back("--debug");
        a.emplace_back(std::string("--builddir=") + builddir);
        a.emplace_back("--kernel-package");
        a.emplace_back("eco/compiler");
        a.emplace_back(std::string("--local-package=eco/kernel=") + ECO_KERNEL_DIR);
        a.emplace_back(std::string("--output=") + mlir_out);
        a.emplace_back(tc.elm_file);
    };

    if (side == Side::Stage2) {
        // The compiler recurses deeply on very wide programs and can overflow node's default stack.
        argv = {"sh", "-c", kNodeBigStackScript, "sh", ECO_BOOT_RUNNER};
    } else {
        argv = {ECO_COMPILER};
    }
    push_common(argv);

    std::vector<std::string> env = {
        "NODE_OPTIONS=--max-old-space-size=12000",
    };
    return spawn_capture(argv, env, tc.package_dir);
}

/// Returns the contents of the file `path`, or nothing if it cannot be opened. A read error after that is not reported.
std::optional<std::string> slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

/// Returns a description of how `a`, the Stage 2 output, differs from `b`, the Stage 6 output: their sizes, and the
/// first differing byte, or that one is a prefix of the other.
std::string short_binary_diff(const std::string& a, const std::string& b) {
    std::ostringstream os;
    os << "stage2 bytes: " << a.size() << ", stage6 bytes: " << b.size() << "\n";
    std::size_t n = std::min(a.size(), b.size());
    std::size_t i = 0;
    for (; i < n; ++i) {
        if (a[i] != b[i]) break;
    }
    if (i < n) {
        os << "first differing byte at offset " << i
           << " (stage2=0x" << std::hex << (static_cast<unsigned>(a[i]) & 0xff)
           << " stage6=0x"   << (static_cast<unsigned>(b[i]) & 0xff) << std::dec << ")\n";
    } else if (a.size() != b.size()) {
        os << "files agree on first " << n << " bytes but differ in length\n";
    }
    return os.str();
}

/// Compiles `tc` with both compilers and compares the results.
///
/// The test fails if a compiler exits with a status other than 0 or writes no file, or if the files differ. After a
/// Stage 2 failure Stage 6 is not run. The outputs are left in `<out_root>/<package>/<test>` for inspection, and those
/// of an earlier run are removed first. Tests may run on several threads at once, provided that no two are the
/// same test.
TestResult run_one(const TestCase& tc, const std::string& out_root) {
    TestResult r;
    r.display_name = tc.display_name;

    fs::path pkg_name = fs::path(tc.package_dir).filename();
    fs::path stem     = fs::path(tc.elm_file).stem();
    fs::path test_root = fs::path(out_root) / pkg_name / stem.string();
    fs::create_directories(test_root);

    // The files hold binary MLIR, but the compiler writes MLIR only to a name that ends in `.mlir`.
    r.stage2_bin_path = (test_root / "stage2.bin.mlir").string();
    r.stage6_bin_path = (test_root / "stage6.bin.mlir").string();

    // A file left from an earlier run would hide a compiler that exits with 0 and writes nothing.
    std::error_code ignore;
    fs::remove(r.stage2_bin_path, ignore);
    fs::remove(r.stage6_bin_path, ignore);

    const std::string s2_bd = builddir_name(stem.string(), Side::Stage2);
    const std::string s6_bd = builddir_name(stem.string(), Side::Stage6);

    ProcResult p2 = run_stage(Side::Stage2, tc, s2_bd, r.stage2_bin_path);
    if (p2.exit_code != 0 || !fs::is_regular_file(r.stage2_bin_path)) {
        r.passed = false;
        r.failure_reason = std::string("Stage2 compile failed (exit ") + std::to_string(p2.exit_code) + ")";
        r.failure_detail = p2.stderr_tail;
        return r;
    }

    ProcResult p6 = run_stage(Side::Stage6, tc, s6_bd, r.stage6_bin_path);
    if (p6.exit_code != 0 || !fs::is_regular_file(r.stage6_bin_path)) {
        r.passed = false;
        r.failure_reason = std::string("Stage6 compile failed (exit ") + std::to_string(p6.exit_code) + ")";
        r.failure_detail = p6.stderr_tail;
        return r;
    }

    auto a = slurp(r.stage2_bin_path);
    auto b = slurp(r.stage6_bin_path);
    if (!a || !b) {
        r.passed = false;
        r.failure_reason = "Failed to read output MLIR";
        return r;
    }
    if (*a == *b) {
        r.passed = true;
        return r;
    }
    r.passed = false;
    r.failure_reason = "Binary MLIR mismatch (stage2 != stage6)";
    r.failure_detail = short_binary_diff(*a, *b);
    return r;
}

// ----------------------------------------------------------------------------
// Driver.
// ----------------------------------------------------------------------------

/// The command line, as `parse_args` reads it.
struct Args {
    std::string filter;  ///< A test runs if its display name contains this. Empty selects every test.
    int jobs = 4;        ///< Tests run at once after the warm-up.
    bool help = false;
    bool list = false;   ///< Print the selected tests instead of running them.
};

/// Returns the options given on the command line.
///
/// A positive `MLIR_EQUIV_JOBS` in the environment replaces the value of `--jobs`, and the result is brought into the
/// range 1 to 16. The argument after `--filter` or `--jobs` is its value, whatever it looks like. An unknown argument,
/// or either of these two with no argument after it, is reported on standard error and sets `help`.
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
    if (const char* env = std::getenv("MLIR_EQUIV_JOBS")) {
        int v = std::atoi(env);
        if (v > 0) a.jobs = v;
    }
    if (a.jobs < 1) a.jobs = 1;
    if (a.jobs > 16) a.jobs = 16;
    return a;
}

/// Prints the usage text to standard output, with `prog` as the program's name.
void print_help(const char* prog) {
    std::cout
        << "Usage: " << prog << " [--filter <pat>] [--jobs <N>] [--list]\n"
        << "\n"
        << "Compares Stage 2 (eco-boot.js) and Stage 6 (eco-compiler) MLIR\n"
        << "output for every Elm E2E test source. PASS if byte-identical.\n"
        << "\n"
        << "  --filter <pat>   Only run tests whose display name contains <pat>.\n"
        << "  --jobs <N>       Concurrent tests (default 4). Override via MLIR_EQUIV_JOBS.\n"
        << "  --list           List discovered tests and exit.\n"
        << "  --help           Show this message.\n";
}

}  // namespace

/// Runs the selected tests and returns the exit status that the file comment describes.
///
/// `--help`, and any argument that `parse_args` reports, print the usage text and return 0. `--list` returns 0 as well,
/// but it needs the compilers to exist.
int main(int argc, char** argv) {
    Args args = parse_args(argc, argv);
    if (args.help) { print_help(argv[0]); return 0; }

    if (!preflight()) return 2;

    std::vector<TestCase> cases = discover_tests();
    if (!args.filter.empty()) {
        std::vector<TestCase> filtered;
        for (auto& c : cases) {
            if (c.display_name.find(args.filter) != std::string::npos) {
                filtered.push_back(std::move(c));
            }
        }
        cases = std::move(filtered);
    }

    if (args.list) {
        for (auto& c : cases) std::cout << c.display_name << "\n";
        std::cout << "\n" << cases.size() << " tests\n";
        return 0;
    }

    if (cases.empty()) {
        std::cerr << "no tests matched filter \"" << args.filter << "\"\n";
        return 1;
    }

    fs::path out_root = fs::path(REPO_ROOT) / "build" / "test" / "mlir-equivalence-out";
    fs::create_directories(out_root);

    // Delete the project caches of the selected packages, which are the directories `eco-stuff/<version>`. Caches left
    // by other builds of the compilers, or only partly written, can make a compile fail with `CORRUPT CACHE`. The
    // directory `mlir` is no cache: the JIT end-to-end tests keep their compiled programs there.
    {
        std::unordered_set<std::string> seen;
        for (const auto& c : cases) {
            if (!seen.insert(c.package_dir).second) continue;
            fs::path eco_stuff = fs::path(c.package_dir) / "eco-stuff";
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

    // One test of each package runs first, on its own. It compiles those packages its project depends on that the
    // shared eco home does not hold compiled, so that the tests that then run in parallel normally find them there and
    // do not all build them.
    std::vector<std::size_t> warmup_indices;
    std::vector<std::size_t> rest_indices;
    {
        std::unordered_set<std::string> seen_packages;
        for (std::size_t i = 0; i < cases.size(); ++i) {
            if (seen_packages.insert(cases[i].package_dir).second) {
                warmup_indices.push_back(i);
            } else {
                rest_indices.push_back(i);
            }
        }
    }

    std::cout << "mlir-equivalence: " << cases.size() << " tests"
              << " (" << warmup_indices.size() << " warm-up, "
              << rest_indices.size() << " parallel @ " << args.jobs << ")\n"
              << std::flush;

    std::mutex mtx;
    std::vector<TestResult> results;
    results.reserve(cases.size());
    std::size_t completed = 0;
    const auto t0 = std::chrono::steady_clock::now();

    auto report = [&](const TestResult& done) {
        std::unique_lock lk(mtx);
        ++completed;
        std::cout << "[" << completed << "/" << cases.size() << "] "
                  << done.display_name << " "
                  << (done.passed
                          ? std::string(g_color.green()) + "ok" + g_color.reset()
                          : std::string(g_color.red())   + "FAIL" + g_color.reset());
        if (!done.passed) std::cout << " — " << done.failure_reason;
        std::cout << "\n" << std::flush;
    };

    for (std::size_t idx : warmup_indices) {
        TestResult r = run_one(cases[idx], out_root.string());
        report(r);
        results.push_back(std::move(r));
    }

    std::size_t next_idx = 0;
    auto worker = [&]() {
        while (true) {
            std::size_t which;
            {
                std::unique_lock lk(mtx);
                if (next_idx >= rest_indices.size()) return;
                which = rest_indices[next_idx++];
            }
            TestResult r = run_one(cases[which], out_root.string());
            report(r);
            {
                std::unique_lock lk(mtx);
                results.push_back(std::move(r));
            }
        }
    };

    int n_workers = std::min<int>(args.jobs, static_cast<int>(rest_indices.size()));
    std::vector<std::thread> ts;
    ts.reserve(n_workers);
    for (int i = 0; i < n_workers; ++i) ts.emplace_back(worker);
    for (auto& t : ts) t.join();

    std::sort(results.begin(), results.end(),
              [](const TestResult& a, const TestResult& b) {
                  return a.display_name < b.display_name;
              });

    std::size_t pass = 0, fail = 0;
    for (auto& r : results) (r.passed ? ++pass : ++fail);

    std::cout << "\n=== Summary ===\n"
              << "Tests run:    " << results.size() << "\n"
              << "Tests passed: " << g_color.green() << pass  << g_color.reset() << "\n"
              << "Tests failed: " << (fail ? g_color.red() : g_color.dim()) << fail << g_color.reset() << "\n";

    if (fail) {
        std::cout << "\nFailures:\n";
        for (auto& r : results) {
            if (r.passed) continue;
            std::cout << "  " << r.display_name << " — " << r.failure_reason << "\n";
            if (!r.failure_detail.empty()) {
                std::istringstream iss(r.failure_detail);
                std::string line;
                int n = 0;
                while (std::getline(iss, line) && n++ < 30) {
                    std::cout << "    " << g_color.dim() << line << g_color.reset() << "\n";
                }
                if (std::getline(iss, line)) std::cout << "    ...\n";
            }
            std::cout << "    stage2 bin: " << r.stage2_bin_path << "\n";
            std::cout << "    stage6 bin: " << r.stage6_bin_path << "\n";
        }
    }

    const auto t1 = std::chrono::steady_clock::now();
    std::cout << "\nElapsed: "
              << std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count()
              << " s\n"
              << "Result: " << (fail ? "FAILED" : "PASSED") << "\n";
    return fail ? 1 : 0;
}
