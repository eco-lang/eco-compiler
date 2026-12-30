#pragma once

// The fixtures of `test/codegen/` are small MLIR programs. Most state in their own comments how to run the compiler
// driver `ecoc` on them and what the output must contain. LLVM projects run such files with the tools lit and
// FileCheck, which this repository does not use. Without this harness, a fixture whose output had gone wrong would go
// unnoticed.
//
// A fixture is a `.mlir` file. A line of it that starts with `// RUN:`, after any spaces or tabs, asks for one run, and
// a fixture can have several. A RUN line has this form, written on one line:
//
//   // RUN: [not [--crash | --status=N]] [env NAME=VALUE...] %ecoc %s [-emit=MODE] [ARGS...] [2>&1]
//   //        | %FileCheck %s [--check-prefix=P | --check-prefixes=P,Q]
//
// `parseRunLines` rejects most lines that start with `// RUN:` and do not have this form, so that such a line does not
// silently check less than it says. It does not look for shell syntax such as `;` or `&&` among the arguments. For each
// run, two things are checked:
//
// - How ecoc ended. Without `not` it must exit with status 0. With `not` it must exit with another status, and a crash
//   does not count. With `not --crash` it must crash, that is, end by a signal, such as the SIGABRT of LLVM's
//   `report_fatal_error`. With `not --status=N` it must exit with status N. For example, status 125 is how the lazy JIT
//   normally ends a program for which it cannot lower a function that is needed.
// - What was printed. The directives of the line's prefixes, by default `CHECK`, must hold. `test/CheckPatterns.hpp`
//   matches them, in FileCheck's order, not FileCheck itself. A line none of whose prefixes has a directive in the
//   fixture fails.
//
// Two more markers apply to a whole fixture: `// UNSETENV:`, which `unsetEnvNames` describes, and `// XFAIL:`, for
// which see `runFixture`.
//
// A plain `-emit=jit` run, as `runsInProcess` defines it, uses `eco::EcoRunner` in the calling process, unless
// `runFixture` is judging the fixture as an expected failure. Any other run starts ecoc as a subprocess, and its stdout
// and stderr together are the output. The output of an in-process run is only what `main` sent to the runtime's print
// functions, and the run must succeed as `eco::RunResult` defines it.
//
// The suite runs each fixture in a spawned process of its own, so a crash or a hang fails that fixture alone.
// `IsolatedTestRunner` sets the time limit of a fixture, and `eco_test::kMaxParallelChildren` is the largest number
// that run at once. The span-codegen suite, `test/span-codegen/SpanCodegenTest.hpp`, runs its fixtures with
// `runFixture` too.
//
// Among what is not tested:
//
// - The output of a fixture without a RUN line. Such a fixture passes if `%ecoc %s` exits with status 0. The
//   `llvm_statepoint_struct_return_*` fixtures are of this kind. What they are for is checked by a script of their own,
//   `test/codegen/run_llvm_statepoint_probes.sh`, which nothing here runs.
// - The exit code that a program run by the JIT records with the runtime. ecoc exits with status 0 whatever it is, and
//   the in-process path ignores it.
// - A prefix that has no directive in the fixture, when another prefix of the same RUN line has one.
// - The fixtures on Windows or macOS, where `test/main.cpp` leaves them out.
//
// The self-test of `test/scripts/run-jvm-fixtures.js` copies the parsing code out of this file, to compare it with a
// port in JavaScript. It finds the code by the first words of the comments on `RunLine`, the `using` declarations,
// `unsetEnvNames`, `checkRunOutput`, `runsInProcess` and `runJITTest`, delimiters included. Those words must not
// change.

#include "../CheckPatterns.hpp"
#include "../IsolatedTestRunner.hpp"
#include "../TestSuite.hpp"
#include "../../runtime/src/codegen/EcoRunner.hpp"
#include "../RegionNurseryGuard.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace CodegenIsolatedTest {

// ============================================================================
// Helper Functions
// ============================================================================

/// How a subprocess ended, and what it printed.
struct CommandResult {
    int exitCode = 0;   ///< The exit status; 0 if `signal` is set, and -1 if the status could not be determined.
    int signal = 0;     ///< The signal that ended the process, or 0 if none did. Always 0 on Windows.
    std::string output; ///< Stdout and stderr together.
};

/// Runs `cmd` in a shell, waits for it to end, and returns how it ended and what it printed.
///
/// `cmd` is given to the shell as it is, so quoting is up to the caller. It should be a single command: in a list or
/// pipeline of several, only the last has its stderr captured. Except on Windows, an exit status from 129 to 159 is
/// taken as death by the signal numbered 128 less, because that is how a shell reports the fatal signal of a command. A
/// command that itself exits with such a status is therefore reported as killed.
///
/// Throws `std::runtime_error` if `popen` fails. A command that the shell cannot find is not such an error: the result
/// then has the shell's own exit status.
inline CommandResult executeCommand(const std::string& cmd) {
    std::array<char, 4096> buffer;
    std::string result;

    // The names that this platform has for `popen` and `pclose`.
#if defined(_WIN32)
#  define _eco_popen  ::_popen
#  define _eco_pclose ::_pclose
#else
#  define _eco_popen  ::popen
#  define _eco_pclose ::pclose
#endif

    std::string fullCmd = cmd + " 2>&1";
    std::unique_ptr<FILE, decltype(&_eco_pclose)> pipe(_eco_popen(fullCmd.c_str(), "r"), _eco_pclose);

    if (!pipe) {
        throw std::runtime_error("popen() failed for command: " + cmd);
    }

    while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr) {
        result += buffer.data();
    }

    int status = _eco_pclose(pipe.release());
#undef _eco_popen
#undef _eco_pclose
    CommandResult r;
    r.output = std::move(result);
#if defined(_WIN32)
    // `_pclose` returns the exit code itself, or -1 on failure, not a status to be decoded.
    r.exitCode = status;
#else
    if (WIFSIGNALED(status)) {
        r.signal = WTERMSIG(status);
    } else if (WIFEXITED(status)) {
        r.exitCode = WEXITSTATUS(status);
        // Only a shell that replaced itself with the command passes the signal on. Any other shell waits for the
        // command and exits with 128 + signal.
        if (r.exitCode > 128 && r.exitCode < 128 + 32) {
            r.signal = r.exitCode - 128;
            r.exitCode = 0;
        }
    } else {
        r.exitCode = -1;
    }
#endif
    return r;
}

/// Returns the contents of the file at `path`. Throws `std::runtime_error` if it cannot be opened.
inline std::string readFile(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + path);
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

/// One `// RUN:` line, taken apart. The file comment gives its form.
///
/// `parseRunLines` sets `expectCrash` or `expectStatus` only together with `expectFail`, and never both.
struct RunLine {
    std::string text;                   ///< For messages: the line without leading blanks, or a note if there is none.
    bool expectFail = false;            ///< Whether the line has `not`, in any of its forms.
    bool expectCrash = false;           ///< Whether the line has `not --crash`.
    int expectStatus = -1;              ///< The N of `not --status=N`, from 1 to 255, or -1.
    std::vector<std::string> env;       ///< The `NAME=VALUE` words after `env`.
    std::string emitMode;               ///< The value of `-emit=`, or `kEcocDefaultEmit` if the line has none.
    std::vector<std::string> ecocArgs;  ///< The other arguments for ecoc, in order.
    std::vector<std::string> prefixes;  ///< The check prefixes. Empty only if the fixture has no RUN line.
};

/// The `-emit` mode that ecoc uses when its command line names none. It must agree with the default of the `-emit`
/// option in `runtime/src/codegen/ecoc.cpp`.
inline constexpr const char* kEcocDefaultEmit = "mlir-llvm";

/// Returns the RUN lines in `content`, the text of a fixture, in the order written.
///
/// If there are none, returns one element that stands for `%ecoc %s` with no check of the output. Its `prefixes` is
/// empty.
///
/// Throws `std::runtime_error` for most RUN lines that do not have the form given in the file comment, such as one with
/// no `| %FileCheck %s`, with a redirection such as `> out.txt`, or with another FileCheck option. An N that is too
/// large for an `int` gives `std::out_of_range` instead. Shell syntax such as `;` after `%ecoc` is taken as an argument
/// for ecoc, and a `--check-prefix=` without a name is ignored. A comment that only resembles a RUN line, such as
/// `//RUN:`, is not noticed.
///
/// Words are split at white space, and quotes have no meaning. If `-emit=` is repeated, the last one counts.
inline std::vector<RunLine> parseRunLines(const std::string& content) {
    std::vector<RunLine> runs;
    std::istringstream stream(content);
    std::string line;
    const std::string tag = "// RUN:";
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line.compare(start, tag.size(), tag) != 0)
            continue;
        RunLine run;
        run.text = line.substr(start);
        run.emitMode = kEcocDefaultEmit;
        auto fail = [&](const std::string& why) {
            throw std::runtime_error("unsupported RUN line (" + why + "): " + run.text);
        };
        std::string body = line.substr(start + tag.size());
        size_t bar = body.find('|');
        if (bar == std::string::npos) fail("no `| %FileCheck %s`");
        if (body.find('|', bar + 1) != std::string::npos) fail("more than one pipe");

        std::istringstream left(body.substr(0, bar));
        std::vector<std::string> toks;
        for (std::string t; left >> t;) toks.push_back(t);
        size_t i = 0;
        if (i < toks.size() && toks[i] == "not") {
            run.expectFail = true;
            ++i;
            if (i < toks.size() && toks[i] == "--crash") {
                run.expectCrash = true;
                ++i;
            } else if (i < toks.size() && toks[i].rfind("--status=", 0) == 0) {
                const std::string n = toks[i].substr(9);
                if (n.empty() || n.find_first_not_of("0123456789") != std::string::npos ||
                    std::stoi(n) == 0 || std::stoi(n) > 255)
                    fail("`not --status=N` needs N from 1 to 255");
                run.expectStatus = std::stoi(n);
                ++i;
            }
        }
        if (i < toks.size() && toks[i] == "env") {
            for (++i; i < toks.size() && toks[i].find('=') != std::string::npos &&
                      toks[i][0] != '-' && toks[i][0] != '%';
                 ++i)
                run.env.push_back(toks[i]);
        }
        if (i >= toks.size() || toks[i] != "%ecoc") fail("expected %ecoc");
        bool sawInput = false;
        for (++i; i < toks.size(); ++i) {
            const std::string& t = toks[i];
            if (t == "%s") sawInput = true;
            else if (t == "2>&1") continue;
            else if (t.rfind("-emit=", 0) == 0) run.emitMode = t.substr(6);
            else if (t[0] == '%' || t[0] == '<' || t[0] == '>' || t.find('>') != std::string::npos)
                fail("unknown token `" + t + "`");
            else run.ecocArgs.push_back(t);
        }
        if (!sawInput) fail("ecoc input is not %s");

        std::istringstream right(body.substr(bar + 1));
        std::vector<std::string> fc;
        for (std::string t; right >> t;) fc.push_back(t);
        if (fc.size() < 2 || fc[0] != "%FileCheck" || fc[1] != "%s")
            fail("expected `%FileCheck %s`");
        for (size_t j = 2; j < fc.size(); ++j) {
            const std::string& t = fc[j];
            std::string list;
            if (t.rfind("--check-prefix=", 0) == 0) list = t.substr(15);
            else if (t.rfind("--check-prefixes=", 0) == 0) list = t.substr(17);
            else fail("unsupported FileCheck option `" + t + "`");
            std::istringstream names(list);
            for (std::string n; std::getline(names, n, ',');) {
                if (n.empty()) fail("empty check prefix");
                run.prefixes.push_back(n);
            }
        }
        if (run.prefixes.empty()) run.prefixes.push_back("CHECK");
        runs.push_back(std::move(run));
    }
    if (runs.empty()) {
        RunLine run;
        run.text = "(no RUN line: %ecoc %s must exit 0)";
        run.emitMode = kEcocDefaultEmit;
        runs.push_back(std::move(run));
    }
    return runs;
}

/// Returns whether `content` has the text `// XFAIL:` anywhere, which marks a fixture that is expected to fail.
///
/// Such a fixture asserts the correct behaviour where the present behaviour is known to be wrong. `runFixture` says how
/// it is judged.
inline bool isExpectedFail(const std::string& content) {
    return content.find("// XFAIL:") != std::string::npos;
}

/// Returns whether the environment variable `ECO_TEST_XFAIL` is `strict`, which makes `runFixture` ignore `// XFAIL:`.
inline bool xfailStrict() {
    const char* e = std::getenv("ECO_TEST_XFAIL");
    return e != nullptr && std::string(e) == "strict";
}

// CheckPattern / extractCheckPatterns and the other names below belong to `test/CheckPatterns.hpp`. They are declared
// here so that they can also be used as names of this namespace.
using eco_test::CheckPattern;
using eco_test::trimCheckPattern;
using eco_test::extractCheckPatterns;
using eco_test::patternMatches;
using eco_test::verifyPatterns;

/// Returns the path of the ecoc binary to run.
///
/// That is the one in the build tree of this test binary, if `BUILD_DIR` was defined and the file exists, so that a
/// test binary built in another directory does not use the ecoc of `build/`. Otherwise it is the first one found in a
/// `build/` directory in the current directory, its parent or its grandparent. The path is then absolute. If there is
/// none, returns a relative path to a file that does not exist, and running it fails.
inline std::string getEcocPath() {
    std::vector<std::string> candidates = {
#ifdef BUILD_DIR
        std::string(BUILD_DIR) + "/runtime/src/codegen/ecoc",
#endif
        "./build/runtime/src/codegen/ecoc",
        "../build/runtime/src/codegen/ecoc",
        "../../build/runtime/src/codegen/ecoc",
    };

    for (const auto& path : candidates) {
        if (std::filesystem::exists(path)) {
            return std::filesystem::absolute(path).string();
        }
    }

    return "build/runtime/src/codegen/ecoc";
}

/// Returns the path of the directory `test/codegen`, looked for in the current directory, its parent and its
/// grandparent.
///
/// If none of them has it, returns `/work/test/codegen`, which may not exist.
inline std::string getCodegenTestDir() {
    std::vector<std::string> candidates = {
        "test/codegen",
        "../test/codegen",
        "../../test/codegen",
    };

    for (const auto& dir : candidates) {
        if (std::filesystem::exists(dir) && std::filesystem::is_directory(dir)) {
            return std::filesystem::absolute(dir).string();
        }
    }

    return "/work/test/codegen";
}

// ============================================================================
// EcoRunner-based Test Execution
// ============================================================================

/// Returns the calling thread's `eco::EcoRunner`, creating it with the default options on the first call.
///
/// The reference is valid until the thread ends. The heap under the runner belongs to the process, so runs on two
/// threads must still not overlap.
inline eco::EcoRunner& getRunner() {
    static thread_local eco::EcoRunner runner;
    return runner;
}

/// The `// UNSETENV: NAME...` names: returns the names of the environment variables that ecoc must run without, from
/// each line of `content` that has the marker anywhere in it.
///
/// They are for a fixture that must not inherit a setting made for a whole test run. For example, a fixture with a
/// forged cap-hoist plan would be rejected under `ECO_CAPHOIST_VALIDATE=1`.
///
/// All words after the marker are taken as names.
inline std::vector<std::string> unsetEnvNames(const std::string& content) {
    std::vector<std::string> out;
    std::istringstream lines(content);
    std::string line;
    const std::string tag = "// UNSETENV:";
    while (std::getline(lines, line)) {
        auto pos = line.find(tag);
        if (pos == std::string::npos)
            continue;
        std::istringstream names(line.substr(pos + tag.size()));
        for (std::string name; names >> name;)
            out.push_back(name);
    }
    return out;
}

/// Check `output` against the directives in `content` for the prefixes of `run`. Throws `std::runtime_error` if one
/// does not hold, if there is none, or if one is of a kind that `test/CheckPatterns.hpp` does not support.
///
/// Does nothing for the run that `parseRunLines` makes up for a fixture without RUN lines. `status` is text about how
/// the run ended, which is added to the message for a failed check; it may be empty.
inline void checkRunOutput(const RunLine& run, const std::string& content,
                           const std::string& output, const std::string& status) {
    if (run.prefixes.empty()) return;
    auto patterns = eco_test::extractCheckPatternsForPrefixes(content, run.prefixes);
    std::string error;
    if (patterns.empty()) {
        error = "no directive for check prefix(es) of this RUN line";
    } else {
        error = verifyPatterns(output, patterns);
    }
    if (!error.empty()) {
        std::ostringstream msg;
        msg << run.text << "\n" << error << "\n";
        if (!status.empty()) msg << status << "\n";
        msg << "Output was:\n" << output.substr(0, 500);
        if (output.length() > 500) {
            msg << "\n... (truncated)";
        }
        throw std::runtime_error(msg.str());
    }
}

/// Should this RUN line run in-process, with `EcoRunner`, and not as an ecoc subprocess?
///
/// Returns true if the line has `-emit=jit` and has no `not`, no `env` settings and no other arguments for ecoc, and if
/// `content`, the fixture, has neither an `// UNSETENV:` name nor the text `eco.crash`. The last condition is there
/// because a program that crashes on purpose ends the process that runs it.
inline bool runsInProcess(const RunLine& run, const std::string& content) {
    return run.emitMode == "jit" && !run.expectFail && run.env.empty() &&
           run.ecocArgs.empty() && unsetEnvNames(content).empty() &&
           content.find("eco.crash") == std::string::npos;
}

/**
 * Run a JIT RUN line in this process with `EcoRunner`, and check the output and then that the run succeeded.
 *
 * `run` must be a line for which `runsInProcess` holds. `content` is the text of the fixture at `testPath`. The heap is
 * reset first, for all threads of the process. The run must use the region nursery, the default kind, unless the
 * environment asks for the legacy one, as `eco_test::requireRegionNursery` checks.
 *
 * Throws `std::runtime_error` if a check fails. Because the output is checked first, a program that could not be loaded
 * is usually reported as a missing pattern, without the reason. A run that ends the process, as `EcoRunner::run` does
 * when a function that is needed cannot be lowered, ends the caller too.
 */
inline void runJITTest(const std::string& testPath, const std::string& content,
                       const RunLine& run) {
    auto& runner = getRunner();

    runner.reset();
    eco_test::requireRegionNursery();

    auto result = runner.runFile(testPath);

    checkRunOutput(run, content, result.output, "");

    if (!result.success) {
        std::ostringstream msg;
        msg << run.text << "\n";
        msg << "Test failed: " << result.errorMessage << "\n";
        msg << "Output:\n" << result.output.substr(0, 500);
        throw std::runtime_error(msg.str());
    }
}

/// Runs `run` as an ecoc subprocess and checks how ecoc ended, as the file comment sets out, and then its output.
///
/// `content` is the text of the fixture at `testPath`. The arguments and `env` settings of the line are put into a
/// shell command without quoting, the arguments after the file and `-emit`. A variable that the line sets with `env` is
/// set even if the fixture lists it under `// UNSETENV:`.
///
/// Throws `std::runtime_error` if a check fails. If ecoc cannot be found, the shell's non-zero exit status is taken for
/// that of ecoc, so a plain `not` is satisfied.
///
/// `executeCommand` decides what is a signal and what is a status, so except on Windows `not --status=N` cannot be met
/// for an N from 129 to 159. On Windows no crash is recognised, a line with `env` throws and `// UNSETENV:` has no
/// effect.
inline void runSubprocessTest(const std::string& testPath, const std::string& content,
                              const RunLine& run) {
    std::string cmd = getEcocPath() + " \"" + testPath + "\" -emit=" + run.emitMode;
    for (const auto& arg : run.ecocArgs)
        cmd += " " + arg;
#ifndef _WIN32
    if (!run.env.empty()) {
        std::string assigns;
        for (const auto& kv : run.env)
            assigns += " " + kv;
        cmd = "env" + assigns + " " + cmd;
    }
    for (const auto& name : unsetEnvNames(content))
        cmd = "env -u " + name + " " + cmd;
#else
    if (!run.env.empty())
        throw std::runtime_error("RUN-line env is not supported on Windows: " + run.text);
#endif

    CommandResult r = executeCommand(cmd);
    std::string status = r.signal ? "ecoc died from signal " + std::to_string(r.signal)
                                  : "ecoc exited with status " + std::to_string(r.exitCode);

    std::string exitError;
    if (run.expectCrash) {
        if (!r.signal) exitError = "`not --crash` expects ecoc to crash";
    } else if (run.expectStatus >= 0) {
        if (r.signal || r.exitCode != run.expectStatus)
            exitError = "`not --status=" + std::to_string(run.expectStatus) +
                        "` expects ecoc to exit with that status";
    } else if (r.signal) {
        exitError = run.expectFail
            ? "`not` expects a non-zero exit, not a crash (use `not --crash` if a crash is "
              "the designed failure mode)"
            : "ecoc crashed";
    } else if (run.expectFail && r.exitCode == 0) {
        exitError = "`not` expects a non-zero exit";
    } else if (!run.expectFail && r.exitCode != 0) {
        exitError = "ecoc failed (add `not` if the fixture expects an error)";
    }
    if (!exitError.empty()) {
        std::ostringstream msg;
        msg << run.text << "\n" << exitError << "; " << status << "\n";
        msg << "Output was:\n" << r.output.substr(0, 500);
        if (r.output.length() > 500) {
            msg << "\n... (truncated)";
        }
        throw std::runtime_error(msg.str());
    }

    checkRunOutput(run, content, r.output, status);
}

/// Runs the RUN lines of the fixture at `testPath`. If the fixture fails, throws an exception, usually a
/// `std::runtime_error` that says why, unless a run in this process has ended the process.
///
/// An ordinary fixture stops at its first line that fails.
///
/// A fixture with `// XFAIL:` is judged the other way round, unless `xfailStrict` returns true. It passes if at least
/// one RUN line fails, for whatever reason, and the reason is printed. It fails, as `XPASS`, if every line passes,
/// because the defect it records then seems to be fixed. All its lines are run, and each as a subprocess, so that a
/// defect that crashes the compiler does not end this process. A RUN line that cannot be parsed, or a file that cannot
/// be read, fails such a fixture too.
inline void runFixture(const std::string& testPath) {
    std::string content = readFile(testPath);
    const bool xfail = isExpectedFail(content) && !xfailStrict();

    std::string firstFailure;
    for (const RunLine& run : parseRunLines(content)) {
        if (!xfail && runsInProcess(run, content)) {
            runJITTest(testPath, content, run);
            continue;
        }
        if (!xfail) {
            runSubprocessTest(testPath, content, run);
            continue;
        }
        try {
            runSubprocessTest(testPath, content, run);
        } catch (const std::runtime_error& e) {
            if (firstFailure.empty()) firstFailure = e.what();
        }
    }
    if (xfail) {
        if (firstFailure.empty()) {
            throw std::runtime_error("XPASS: every RUN line passes; the defect looks fixed, so "
                                     "remove the fixture's // XFAIL: line");
        }
        // The message's first line is the RUN line; the reason follows it.
        std::string reason = firstFailure.substr(firstFailure.find('\n') + 1);
        for (char& c : reason) if (c == '\n') c = ' ';
        std::cout << "  (XFAIL: " << reason.substr(0, 200) << ")" << std::endl;
    }
}

/// Runs the codegen fixture at `testPath` in this process, as `runFixture` does.
inline void runCodegenTest(const std::string& testPath) {
    runFixture(testPath);
}


// ============================================================================
// Test Discovery
// ============================================================================

/// Returns the paths of the `.mlir` files directly in `testDir`, sorted. Returns none if it is not a directory.
inline std::vector<std::string> discoverTests(const std::string& testDir) {
    std::vector<std::string> tests;

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        return tests;
    }

    for (const auto& entry : std::filesystem::directory_iterator(testDir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".mlir") {
            tests.push_back(entry.path().string());
        }
    }

    // The order in which a directory is listed is unspecified.
    std::sort(tests.begin(), tests.end());
    return tests;
}

// ============================================================================
// Test Entry for Listing
// ============================================================================

/// The name and path of one fixture, as a `Testing::Test`, so that the framework can list and filter fixtures.
///
/// It does not run the fixture: `run` does nothing and `runWithResult` returns true. `CodegenParallelTestSuite` runs
/// it.
class CodegenTestEntry : public Testing::Test {
public:
    /// Creates the entry for the fixture at `path`, listed as `name`.
    CodegenTestEntry(std::string name, std::string path)
        : name_(std::move(name)), path_(std::move(path)) {}

    void run() const override {
    }

    bool runWithResult() const override {
        return true;
    }

    const std::string& getName() const override { return name_; }
    /// Returns the path of the fixture. The reference is valid while the entry exists.
    const std::string& getPath() const { return path_; }
    size_t countTests() const override { return 1; }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        if (pattern.empty() || name_.find(pattern) != std::string::npos) {
            out.push_back(this);
        }
    }

private:
    std::string name_;
    std::string path_;
};

// ============================================================================
// Parallel Test Suite
// ============================================================================

/// The fixtures of one directory as a single test, which runs several of them at once.
///
/// Each fixture is a test of its own in listings, filters and counts, named `codegen/<file>`. It runs in a spawned
/// process, as the file comment describes, and its result is printed when it ends, so the results are not in order.
/// Interrupting the run with SIGINT (Ctrl+C) kills the fixtures that are running, and counts these and the ones not
/// started as failed.
///
/// `run` and `runWithResult` take the filter from `Testing::CurrentFilter`.
class CodegenParallelTestSuite : public Testing::Test {
public:
    /// Creates a suite of the `.mlir` files directly in `testDir`. It is empty if that is not a directory.
    explicit CodegenParallelTestSuite(const std::string& testDir) : name_("Codegen") {
        auto testPaths = discoverTests(testDir);

        for (const auto& path : testPaths) {
            std::string filename = std::filesystem::path(path).filename().string();
            std::string testName = "codegen/" + filename;
            testEntries_.push_back(std::make_unique<CodegenTestEntry>(testName, path));
        }
    }

    void run() const override {
        runWithResult();
    }

    bool runWithResult() const override {
        return runFiltered(Testing::CurrentFilter::get());
    }

    const std::string& getName() const override {
        return name_;
    }

    size_t countTests() const override {
        return testEntries_.size();
    }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        for (const auto& entry : testEntries_) {
            entry->collectTests(out, pattern);
        }
    }

    /// Runs the fixtures whose names contain `filter`, or all if it is empty, and returns whether none failed.
    ///
    /// Blocks until they have ended. Returns true also if no name matches. The results that `getLastPassCount` and its
    /// neighbours return are replaced.
    bool runFiltered(const std::string& filter) const {
        std::vector<std::string> pathsToRun;
        std::vector<std::string> namesToRun;

        for (const auto& entry : testEntries_) {
            const std::string& name = entry->getName();
            if (filter.empty() || name.find(filter) != std::string::npos) {
                pathsToRun.push_back(
                    static_cast<const CodegenTestEntry*>(entry.get())->getPath());
                namesToRun.push_back(name);
            }
        }

        if (pathsToRun.empty()) {
            lastPassCount_ = 0;
            lastFailCount_ = 0;
            lastFailedTests_.clear();
            return true;
        }

        auto summary = IsolatedTestRunner::runTestsParallel(
            pathsToRun,
            namesToRun,
            "codegen"   // `runIsolatedChild` in test/main.cpp maps this word to `runCodegenTest`
        );

        lastPassCount_ = summary.passCount;
        lastFailCount_ = summary.failCount;
        lastFailedTests_ = summary.failedTests;

        return summary.failCount == 0;
    }

    /// Returns the entries of all fixtures, sorted by path. The reference is valid while the suite exists.
    const std::vector<std::unique_ptr<CodegenTestEntry>>& getEntries() const {
        return testEntries_;
    }

    bool hasDetailedResults() const override { return true; }
    size_t getLastPassCount() const override { return lastPassCount_; }
    size_t getLastFailCount() const override { return lastFailCount_; }
    const std::vector<std::string>& getLastFailedTests() const override { return lastFailedTests_; }

private:
    std::string name_;
    std::vector<std::unique_ptr<CodegenTestEntry>> testEntries_;

    // The results of the last run. They are mutable because the framework's functions that run a test are const.
    mutable size_t lastPassCount_ = 0;
    mutable size_t lastFailCount_ = 0;
    mutable std::vector<std::string> lastFailedTests_;
};

/// Creates the suite of the fixtures in `getCodegenTestDir()`.
///
/// If that directory does not exist, prints a warning on stderr and returns an empty suite, which passes.
inline std::unique_ptr<CodegenParallelTestSuite> buildCodegenTestSuite() {
    std::string testDir = getCodegenTestDir();

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        std::cerr << "Warning: Could not find codegen test directory: " << testDir << std::endl;
    }

    return std::make_unique<CodegenParallelTestSuite>(testDir);
}

}  // namespace CodegenIsolatedTest
