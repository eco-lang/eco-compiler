//===- SpawnTest.cpp - Tests of starting child processes without fork ------===//
//
// `spawnChild` (`Spawn.hpp`) starts a child without running the handlers registered with `pthread_atfork`,
// because the garbage collector's handlers would make every child costly to start. POSIX leaves it to the C
// library whether `posix_spawn` runs them, so S1 checks the library that the test runs with. Most of the other
// tests check what a child is given, such as its arguments, environment and streams, or how its end is reported.
//
// The children that `spawnChild` starts are real processes: `/bin/sh` on POSIX, and the default shell on
// Windows. A test that needs a child's output sends it to a file in the temporary directory and then removes the
// file, which stays behind if a check fails first. The cases are added to an isolated suite, which runs each in
// a process of its own. They need that because some change their process for good: S1 registers a
// `pthread_atfork` handler, S6 sets an environment variable, and S10 ignores two signals and reserves one.
//
// What each test establishes, by the label in its name (S1 to S9 are compiled on POSIX only):
//
// - S1: starting and reaping a child does not run a `pthread_atfork` prepare handler. `fork` runs it once,
//   which shows that the handler was registered.
// - S2: the exit codes 0, 1 and 255 are reported unchanged.
// - S3: starting a program that does not exist gives `ENOENT` and the pid -1.
// - S4: with `StdioMode::ToFile`, output and error go to one file, in the order written, and a read from
//   standard input fails.
// - S5: with `StdioMode::StdinPipe`, the child reads a line as long as the one written to `stdinFd`, and
//   `stdoutFd` is not set.
// - S6: `kEnvMerge` adds a variable and keeps one of the parent's. `kEnvReplace` gives the child the variable
//   in `env` and not that one of the parent's.
// - S7: a child given a `cwd` runs in that directory.
// - S8: six arguments that a shell or a quoting step could damage arrive unchanged.
// - S9: a running child is polled as running, and after `killChild` its outcome is `SIGKILL`.
// - S10 (Linux only): a reserved signal that the parent ignores is not ignored in the child, while `SIGUSR2`,
//   ignored in the same way but not reserved, is.
// - W1 (Windows only): `echo "a b"` run through the default shell prints the quotes as they were written.
//
// Among what is not tested here: on POSIX, the default and custom shells; on Windows, everything but W1; the modes
// `Inherit`, `Pipes` and `RunPipes`; an input file for `ToFile`; a new session; a merged variable that replaces
// one of the parent's; `pollChild` on a child that has ended; `ChildUsage`; and `killTreeOnRelease`.
//
//===----------------------------------------------------------------------===//

#include "SpawnTest.hpp"
#include "../../runtime/src/platform/SignalReserve.hpp"
#include "../../runtime/src/platform/Spawn.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <atomic>
#include <csignal>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace Elm::platform;

namespace {

#if !defined(_WIN32)

/// How many times `countPrepare` has run in this process.
std::atomic<int> g_prepareCalls{0};
/// Counts one call. S1 registers it as a `pthread_atfork` prepare handler.
void countPrepare() { g_prepareCalls.fetch_add(1); }

/// Returns a spec that runs `script` with `/bin/sh -c`. The shell is given as `program`, with `shellKind` set
/// to `kShellNone`.
SpawnSpec shell(const std::string& script) {
    SpawnSpec spec;
    spec.program = "/bin/sh";
    spec.args = {"-c", script};
    spec.shellKind = kShellNone;
    return spec;
}

/// Returns a path in the temporary directory that contains this process's pid and `name`. Creates no file.
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() /
            ("eco-spawn-test-" + std::to_string(::getpid()) + "-" + name)).string();
}

/// Returns the contents of the file at `path`, or an empty string if it cannot be opened.
std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Starts the child that `spec` describes, waits for it to end, and returns its exit code. Throws if the child
/// cannot be started or does not end by exiting. Closes no pipe, so `mode` should be one that makes none.
int exitOf(const SpawnSpec& spec, StdioMode mode = StdioMode::Null) {
    SpawnedChild c = spawnChild(spec, mode, false);
    TEST_ASSERT(c.err == 0 && c.pid > 0);
    ChildExit e = waitChild(c);
    TEST_ASSERT(e.exited);
    return e.code;
}

/// S1: checks that `spawnChild` does not run a `pthread_atfork` prepare handler, and that `fork` runs it once.
/// Parent and child handlers are not checked. The result holds for the C library the test runs with.
void test_spawn_runs_no_atfork_handler() {
    TEST_ASSERT(pthread_atfork(countPrepare, nullptr, nullptr) == 0);
    const int before = g_prepareCalls.load();
    TEST_ASSERT(exitOf(shell("exit 0")) == 0);
    TEST_ASSERT(g_prepareCalls.load() == before);
    const pid_t pid = ::fork();   // Not `spawnChild`: this shows that the handler was registered.
    if (pid == 0) ::_exit(0);
    TEST_ASSERT(pid > 0);
    int st = 0;
    ::waitpid(pid, &st, 0);
    TEST_ASSERT(g_prepareCalls.load() == before + 1);
}

/// S2: checks that the exit codes 0, 1 and 255 come back unchanged.
void test_spawn_exit_codes() {
    TEST_ASSERT(exitOf(shell("exit 0")) == 0);
    TEST_ASSERT(exitOf(shell("exit 1")) == 1);
    TEST_ASSERT(exitOf(shell("exit 255")) == 255);
}

/// S3: checks that a program found nowhere on `PATH` makes `spawnChild` itself fail, with `ENOENT` and the pid
/// -1, instead of starting a child that then exits.
void test_spawn_missing_program_fails() {
    SpawnSpec spec;
    spec.program = "eco-spawn-test-no-such-program";
    spec.shellKind = kShellNone;
    SpawnedChild c = spawnChild(spec, StdioMode::Null, false);
    TEST_ASSERT(c.err == ENOENT);
    TEST_ASSERT(c.pid == -1);
}

/// S4: checks that `StdioMode::ToFile` sends output and error to one file, neither overwriting the other. With
/// no `inputPath`, the child's `read` must fail, as it does at the end of the null device. It would fail too if
/// the child inherited the test's own input, which in the isolated suite is the null device.
void test_spawn_to_file_captures_both_streams() {
    SpawnSpec spec = shell("echo out; echo err 1>&2; read x || echo eof");
    spec.outputPath = tempPath("tofile");
    TEST_ASSERT(exitOf(spec, StdioMode::ToFile) == 0);
    const std::string text = slurp(spec.outputPath);
    std::filesystem::remove(spec.outputPath);
    TEST_ASSERT(text == "out\nerr\neof\n");
}

/// S5: checks that `StdioMode::StdinPipe` gives the parent the write end of the child's input and no `stdoutFd`.
/// The child exits with the length of the line it reads, which must be that of "hello".
void test_spawn_stdin_pipe() {
    SpawnSpec spec = shell("read x; exit ${#x}");
    SpawnedChild c = spawnChild(spec, StdioMode::StdinPipe, false);
    TEST_ASSERT(c.err == 0 && c.stdinFd >= 0 && c.stdoutFd < 0);
    TEST_ASSERT(::write(c.stdinFd, "hello\n", 6) == 6);
    ::close(c.stdinFd);
    ChildExit e = waitChild(c);
    TEST_ASSERT(e.exited && e.code == 5);
}

/// S6: checks `kEnvMerge` and `kEnvReplace`. The child exits with the value of `ECO_SPAWN_T`, which comes from
/// `env`, or with 1 if the parent's `ECO_SPAWN_MARK` is missing after a merge or present after a replace.
void test_spawn_environment() {
    ::setenv("ECO_SPAWN_MARK", "1", 1);
    SpawnSpec merged = shell("[ -n \"$ECO_SPAWN_MARK\" ] || exit 1; exit $ECO_SPAWN_T");
    merged.envMode = kEnvMerge;
    merged.env = {{"ECO_SPAWN_T", "7"}};
    TEST_ASSERT(exitOf(merged) == 7);
    SpawnSpec replaced = shell("[ -z \"$ECO_SPAWN_MARK\" ] || exit 1; exit $ECO_SPAWN_T");
    replaced.envMode = kEnvReplace;
    replaced.env = {{"ECO_SPAWN_T", "9"}};
    TEST_ASSERT(exitOf(replaced) == 9);
}

/// S7: checks that a child given a `cwd` runs there, by its `pwd -P`. The directory is the temporary one, in
/// canonical form because `pwd -P` prints a path without symbolic links. If the test itself runs in that
/// directory, it cannot tell a `cwd` that was ignored.
void test_spawn_cwd() {
    const auto dir = std::filesystem::canonical(std::filesystem::temp_directory_path());
    SpawnSpec spec = shell("pwd -P");
    spec.inheritCwd = false;
    spec.cwd = dir.string();
    spec.outputPath = tempPath("cwd");
    TEST_ASSERT(exitOf(spec, StdioMode::ToFile) == 0);
    const std::string text = slurp(spec.outputPath);
    std::filesystem::remove(spec.outputPath);
    TEST_ASSERT(text == dir.string() + "\n");
}

/// S8: checks that arguments reach the child unchanged and are not split again: ones with a space, quotes,
/// backslashes and non-ASCII text, an empty one, and one that looks like an option. The child prints each of
/// its arguments in brackets.
void test_spawn_argv_round_trip() {
    const std::vector<std::string> hostile = {"a b", "\"q\"", "back\\slash\\", "", "ünï ✓", "-c"};
    SpawnSpec spec;
    spec.program = "/bin/sh";
    spec.shellKind = kShellNone;
    spec.args = {"-c", "for a in \"$@\"; do printf '[%s]' \"$a\"; done", "sh"};  // "sh" is the script's `$0`.
    spec.args.insert(spec.args.end(), hostile.begin(), hostile.end());
    spec.outputPath = tempPath("argv");
    TEST_ASSERT(exitOf(spec, StdioMode::ToFile) == 0);
    std::string expected;
    for (const auto& a : hostile) expected += "[" + a + "]";
    const std::string text = slurp(spec.outputPath);
    std::filesystem::remove(spec.outputPath);
    TEST_ASSERT(text == expected);
}

/// S9: checks that `pollChild` reports a child that has just been started as running, and that after `killChild`
/// `waitChild` reports that `SIGKILL` ended it. The script uses `exec` so that `sleep` replaces the shell instead
/// of being its child, and the kill leaves no `sleep` running.
void test_spawn_poll_and_kill() {
    SpawnedChild c = spawnChild(shell("exec sleep 30"), StdioMode::Null, false);
    TEST_ASSERT(c.err == 0);
    ChildExit e;
    TEST_ASSERT(pollChild(c, e) == ChildState::Running);
    killChild(c);
    e = waitChild(c);
    TEST_ASSERT(e.signaled && e.signal == SIGKILL);
    releaseChild(c);
}

#if defined(__linux__)
/// S10: checks that a reserved signal the parent ignores is not ignored in the child.
///
/// An ignored signal stays ignored across an `exec`, and a program started through `replaceProcess` begins with
/// the reserved signals ignored, so without the reset in `spawnChild` its children could ignore them too. The
/// child's shell runs `grep`, which prints its own `SigIgn` mask from `/proc/self/status`, where bit `n - 1`
/// stands for signal `n`. `SIGUSR2` is the control: it is ignored in the same way but not reserved, and must
/// still be set in that mask, which shows that ignored signals do reach the process that is examined.
void test_spawn_resets_reserved_signals() {
    const int sig = eco::platform::kSampleSignal;
    TEST_ASSERT(eco_signal_reserve(sig) == 0);
    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    TEST_ASSERT(::sigaction(sig, &ign, nullptr) == 0);
    TEST_ASSERT(::sigaction(SIGUSR2, &ign, nullptr) == 0);
    SpawnSpec spec = shell("grep '^SigIgn:' /proc/self/status");
    spec.outputPath = tempPath("s10.txt");
    TEST_ASSERT(exitOf(spec, StdioMode::ToFile) == 0);
    const std::string out = slurp(spec.outputPath);
    std::remove(spec.outputPath.c_str());
    const auto at = out.find("SigIgn:");
    if (at == std::string::npos) TEST_FAIL("no SigIgn line: " + out);
    const unsigned long long ignored = std::stoull(out.substr(at + 7), nullptr, 16);
    if ((ignored & (1ULL << (SIGUSR2 - 1))) == 0) TEST_FAIL("control: SIGUSR2 is not ignored in the child: " + out);
    if ((ignored & (1ULL << (sig - 1))) != 0) TEST_FAIL("the reserved signal is ignored in the child: " + out);
}
#endif

#endif  // !_WIN32

#if defined(_WIN32)
/// W1: checks that the default shell runs a command line as written, so that `echo "a b"` prints `"a b"`.
///
/// It guards against escaping the line by the rules for a program's arguments, which `cmd` does not
/// understand: the quotes would then be printed as `\"`.
void test_spawn_shell_line_quotes() {
    SpawnSpec spec;
    spec.program = "echo \"a b\"";
    spec.shellKind = kShellDefault;
    spec.outputPath = (std::filesystem::temp_directory_path() /
                       ("eco-spawn-test-w1-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))
                          .string();
    SpawnedChild c = spawnChild(spec, StdioMode::ToFile, false);
    TEST_ASSERT(c.err == 0 && c.pid > 0);
    ChildExit e = waitChild(c);
    releaseChild(c);
    TEST_ASSERT(e.exited && e.code == 0);
    std::ifstream in(spec.outputPath, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    in.close();
    std::filesystem::remove(spec.outputPath);
    TEST_ASSERT(ss.str() == "\"a b\"\r\n");
}
#endif  // _WIN32

}  // namespace

// S10 is for Linux alone because it reads `/proc` and needs a real-time signal, which macOS does not have.
void registerSpawnTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("spawn/S1 posix_spawn runs no atfork handler; fork does", test_spawn_runs_no_atfork_handler));
    suite.add(Testing::TestCase("spawn/S2 exit codes", test_spawn_exit_codes));
    suite.add(Testing::TestCase("spawn/S3 a missing program fails the spawn", test_spawn_missing_program_fails));
    suite.add(Testing::TestCase("spawn/S4 ToFile captures stdout and stderr", test_spawn_to_file_captures_both_streams));
    suite.add(Testing::TestCase("spawn/S5 stdin pipe", test_spawn_stdin_pipe));
    suite.add(Testing::TestCase("spawn/S6 environment merge and replace", test_spawn_environment));
    suite.add(Testing::TestCase("spawn/S7 working directory", test_spawn_cwd));
    suite.add(Testing::TestCase("spawn/S8 argv round trip", test_spawn_argv_round_trip));
    suite.add(Testing::TestCase("spawn/S9 poll and kill", test_spawn_poll_and_kill));
#if defined(__linux__)
    suite.add(Testing::TestCase("spawn/S10 a child does not inherit an ignored reserved signal",
                                test_spawn_resets_reserved_signals));
#endif
#else
    suite.add(Testing::TestCase("spawn/W1 the default shell runs a quoted line as written", test_spawn_shell_line_quotes));
#endif
}
