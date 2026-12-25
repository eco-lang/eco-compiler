// Tests of the step in which `eco run` gives its process over to `eco-run`. A mistake there can start the wrong
// `eco-run`, or start it with wrong arguments or a wrong signal state.
//
// Most tests call the functions that make the decisions, and start nothing. `locateEcoRun` is given a set of paths that
// stands for the executable files, so those files need not exist. `staleHandOffFiles` gets a temporary directory of
// files with chosen ages.
//
// `replaceProcess` changes the process it is called in, so each exec test starts this binary again as a child, which
// runs `runEcoRunExecChild` in one of its modes. The child calls `replaceProcess` from a second thread, because
// `eco run` may also call it from a thread other than the main one. The parent checks what the child printed.
//
// What the tests establish:
// - `locateEcoRun`: `ECO_RUN` is preferred to the `eco-run` beside `eco`, a value that is not executable is an error
//   even if there is one beside `eco`, and an empty value counts as not set. The `eco-run` beside `eco` is found. The
//   one in the build tree is found when `eco` is inside that tree and refused when it is not. When nothing is found,
//   the error names the three places.
// - `isUnder`: whole path components are compared, and a trailing slash on the root changes nothing.
// - `ecoRunArgv`: the exact command line of a full request, of a nearly default one, and of one with `--optimize`;
//   `--no-cache` without a cache directory; and a level above 3 sent as `-O3`.
// - `ecoRunRequestLevel`: the request and the first option for six level codes.
// - `staleHandOffFiles`: of six files, only the one that has the right name, is old enough and is not the current
//   run's own. A missing directory gives an empty result.
// - `runUnsupportedReason` for its four inputs, and `runUnsupportedHere` for this build.
// - A successful exec: the new program has no blocked signal and does not ignore SIGPIPE. A reserved signal is ignored
//   there.
// - A failed exec: the result is -3. Without a reserved signal, the error has the path and the reason, SIGUSR1 is still
//   blocked and SIGPIPE still ignored. With one, its handler is installed again and runs.
//
// On Windows only the refusal tests and the exec tests are registered. The exec tests check something only on Linux,
// where two of them read /proc. On every other system all four print that they are skipped, and pass.
//
// Among what is not tested: which `eco-run` is taken when there is one beside `eco` and one in the build tree; a
// reserved signal that arrives during the exec, since none is sent; the signal mask and SIGPIPE after a failed exec
// with a reserved signal; and `replaceProcess` on macOS and Windows.

#include "EcoRunLaunchTest.hpp"
#include "../../runtime/src/platform/EcoRunLaunch.hpp"
#include "../../runtime/src/platform/PlatformPaths.hpp"
#include "../../runtime/src/platform/SignalReserve.hpp"
#include "../../runtime/src/platform/Spawn.hpp"
#include "../SpawnedChildren.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#endif

using namespace eco::platform;

namespace {

namespace fs = std::filesystem;

/// Returns whether `needle` occurs in `haystack`. An empty `needle` always does.
bool contains(const std::string &haystack, const std::string &needle) {
    return haystack.find(needle) != std::string::npos;
}

#if !defined(_WIN32)

// ---- locateEcoRun ----

/// Returns an `isExecutable` for `locateEcoRun` that accepts exactly the paths in `paths`.
std::function<bool(const std::string &)> executables(std::set<std::string> paths) {
    return [paths = std::move(paths)](const std::string &p) { return paths.count(p) != 0; };
}

/// `ECO_RUN` is taken although the `eco-run` beside `eco` is executable too.
void testEnvWins() {
    EcoRunPlaces places{"/x/eco-run", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/x/eco-run", "/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/x/eco-run");
    TEST_ASSERT(f.error.empty());
}

/// An `ECO_RUN` that is not executable gives an error with the variable and its value, and no path, although the
/// `eco-run` beside `eco` is executable.
void testEnvInvalidIsAnError() {
    EcoRunPlaces places{"/nope", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "ECO_RUN"));
    TEST_ASSERT(contains(f.error, "/nope"));
}

/// With `ECO_RUN` set to "", the `eco-run` beside `eco` is found.
void testEmptyEnvIsUnset() {
    EcoRunPlaces places{"", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/opt/eco/bin/eco-run");
}

/// With `ECO_RUN` not set, the `eco-run` in the directory of `eco` is found.
void testBeside() {
    EcoRunPlaces places{nullptr, "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/opt/eco/bin/eco-run");
}

/// An `eco` inside the build tree, with no `eco-run` beside it, finds the one of the build tree.
void testBuildTreeEcoInside() {
    EcoRunPlaces places{nullptr, "/b/compiler/build-kernel/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path == "/b/runtime/src/codegen/eco-run");
}

/// An `eco` outside the build tree does not take the executable `eco-run` of that tree, and the error says why.
void testBuildTreeEcoOutside() {
    EcoRunPlaces places{nullptr, "/opt/eco/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "not used, this eco is not in it"));
}

/// `/b2` does not count as inside `/b`, either for `isUnder` or for `locateEcoRun`. `/b/eco` is inside `/b` and `/b/`.
void testPrefixIsPerComponent() {
    TEST_ASSERT(!isUnder("/b2/eco", "/b"));
    TEST_ASSERT(isUnder("/b/eco", "/b"));
    TEST_ASSERT(isUnder("/b/eco", "/b/"));
    EcoRunPlaces places{nullptr, "/b2/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "not used, this eco is not in it"));
}

/// With no executable file at all, the error lists `ECO_RUN`, the path beside `eco` and the build tree.
void testNoneFound() {
    EcoRunPlaces places{nullptr, "/b/compiler/build-kernel/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "$ECO_RUN  (not set)"));
    TEST_ASSERT(contains(f.error, "/b/compiler/build-kernel/bin/eco-run  (beside eco: not there)"));
    TEST_ASSERT(contains(f.error, "the build tree: not there"));
}

// ---- ecoRunArgv ----

/// A request with a level, a program name, a cache directory and guest arguments gives exactly the expected command
/// line. The guest arguments follow the `--` unchanged, even `--`, `-O3` and "".
///
/// The loop then looks before the first `--` for options that are left to `eco-run`. The comparison has already ruled
/// them out, so the loop only names them.
void testArgvFull() {
    EcoRunRequest r;
    r.mlirPath = "/p/eco-stuff/0.3.0/build/eco-run-Main-12.mlir";
    r.programName = "src/Main.elm";
    r.cacheDir = "/c";
    r.optLevel = 0;
    r.guestArgs = {"--", "-O3", ""};
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    const std::vector<std::string> want{"/e/eco-run", "-O0", "--program-name=src/Main.elm", "--cache-dir=/c",
                                        "--delete-input", r.mlirPath, "--", "--", "-O3", ""};
    TEST_ASSERT(a == want);
    for (const auto &arg : a) {
        if (arg == "--")
            break;
        for (const char *banned : {"--split", "--parallel-opt", "--jit-threads", "--eager", "--speculate"})
            TEST_ASSERT(arg.rfind(banned, 0) != 0);
    }
}

/// Without a cache directory the command line has `--no-cache` and no `--cache-dir=`.
void testArgvNoCache() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.programName = "src/Main.elm";
    r.optLevel = 2;
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    bool noCache = false, cacheDir = false;
    for (const auto &arg : a) {
        noCache = noCache || arg == "--no-cache";
        cacheDir = cacheDir || arg.rfind("--cache-dir=", 0) == 0;
    }
    TEST_ASSERT(noCache);
    TEST_ASSERT(!cacheDir);
}

/// A request with only a path, and with `deleteInput` turned off, sends no level, program name or `--delete-input`.
void testArgvDefaults() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.deleteInput = false;
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    const std::vector<std::string> want{"/e/eco-run", "--no-cache", "/m.mlir", "--"};
    TEST_ASSERT(a == want);
}

/// Level 7 is sent as `-O3`.
void testArgvClamps() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.optLevel = 7;
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    TEST_ASSERT(a.size() >= 2 && a[1] == "-O3");
}

/// `--optimize` is sent in place of a level, and exactly the expected command line results. A level that is also in
/// the request changes nothing.
///
/// `--optimize` is not another spelling of `-O2`: `eco::run::chooseRunLevel` decides what it means.
void testArgvOptimize() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.programName = "src/Main.elm";
    r.cacheDir = "/c";
    r.optimize = true;
    const std::vector<std::string> want{"/e/eco-run", "--optimize", "--program-name=src/Main.elm",
                                        "--cache-dir=/c", "--delete-input", "/m.mlir", "--"};
    TEST_ASSERT(ecoRunArgv("/e/eco-run", r) == want);
    r.optLevel = 2;
    TEST_ASSERT(ecoRunArgv("/e/eco-run", r) == want);
}

/// Six level codes give the expected `optimize`, `optLevel` and first option: -2 is `--optimize`, -1 and -3 send no
/// level, and 0, 2 and 9 send `-O0`, `-O2` and `-O3`.
///
/// `kEcoRunOptimizeLevel` must be -2 because the compiler has that number as a literal of its own.
void testRequestLevel() {
    // One level code and what must come of it.
    struct Row {
        int code;
        bool optimize;
        int level;
        const char *second;   // The expected `argv[1]`. `--no-cache` means that no level was sent.
    };
    const Row rows[] = {{-2, true, -1, "--optimize"}, {-1, false, -1, "--no-cache"},
                        {-3, false, -3, "--no-cache"}, {0, false, 0, "-O0"},
                        {2, false, 2, "-O2"},         {9, false, 9, "-O3"}};
    TEST_ASSERT(kEcoRunOptimizeLevel == -2);
    for (const Row &row : rows) {
        EcoRunRequest r;
        r.mlirPath = "/m.mlir";
        r.optimize = !row.optimize;   // Wrong on purpose, so that the call has to set it.
        ecoRunRequestLevel(row.code, r);
        TEST_ASSERT(r.optimize == row.optimize);
        TEST_ASSERT(r.optLevel == row.level);
        const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
        TEST_ASSERT(a.size() >= 2 && a[1] == row.second);
    }
}

// ---- staleHandOffFiles ----

/// Creates the file `name` in `dir`, last modified `age` before now.
void touchAged(const fs::path &dir, const std::string &name, std::chrono::seconds age) {
    std::ofstream(dir / name) << "x";
    fs::last_write_time(dir / name, fs::file_time_type::clock::now() - age);
}

/// Of six files, only `eco-run-Main-1.mlir` is stale: it is 48 hours old where the limit is 24. The others are too
/// new, the current run's own, of another root module, without a number, or with another extension.
void testStaleFiles() {
    const fs::path dir = fs::temp_directory_path() / ("eco-run-launch-test-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    using std::chrono::hours;
    touchAged(dir, "eco-run-Main-1.mlir", hours(48));
    touchAged(dir, "eco-run-Main-2.mlir", hours(1));
    touchAged(dir, "eco-run-Main-3.mlir", hours(48)); // The current run's own file.
    touchAged(dir, "eco-run-MainX-4.mlir", hours(48));
    touchAged(dir, "eco-run-Main-x.mlir", hours(48));
    touchAged(dir, "eco-run-Main-5.mlirx", hours(48));
    const auto stale = staleHandOffFiles(dir / "eco-run-Main-3.mlir", fs::file_time_type::clock::now(), hours(24));
    fs::remove_all(dir);
    TEST_ASSERT(stale.size() == 1);
    TEST_ASSERT(stale[0].filename() == "eco-run-Main-1.mlir");
}

/// A directory that does not exist gives an empty result. The test assumes that nobody has created it.
void testStaleFilesMissingDir() {
    const fs::path dir = fs::temp_directory_path() / "eco-run-launch-test-no-such-dir" / "deeper";
    const auto stale = staleHandOffFiles(dir / "eco-run-Main-3.mlir", fs::file_time_type::clock::now(),
                                         std::chrono::hours(24));
    TEST_ASSERT(stale.empty());
}

#endif // !_WIN32

// ---- the Windows refusal ----

/// The reason is given only for Windows with the switch off, with its exact text. The other three inputs give null.
void testRefusalDecision() {
    const char *off = runUnsupportedReason(true, false);
    TEST_ASSERT(off != nullptr);
    TEST_ASSERT(std::string(off) == "eco run is not supported on Windows yet");
    TEST_ASSERT(runUnsupportedReason(true, true) == nullptr);
    TEST_ASSERT(runUnsupportedReason(false, false) == nullptr);
    TEST_ASSERT(runUnsupportedReason(false, true) == nullptr);
}

/// This build refuses `eco run` if it is for Windows with `ECO_RUN_WINDOWS` 0, and otherwise does not.
void testRefusalHere() {
#if defined(_WIN32)
    TEST_ASSERT((runUnsupportedHere() == nullptr) == (ECO_RUN_WINDOWS != 0));
#else
    TEST_ASSERT(runUnsupportedHere() == nullptr);
#endif
}

// ---- the exec, in a spawned child ----

#if defined(__linux__)

/// Returns the contents of the file at `path`, or "" if it cannot be opened.
std::string slurp(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Returns the hexadecimal number that follows the first `field`, such as "SigBlk:", in `text`, or -1 if `field` is
/// absent. Throws if no number follows or it does not fit. In these masks bit `n - 1` stands for signal `n`.
long long statusMask(const std::string &text, const std::string &field) {
    const auto at = text.find(field);
    if (at == std::string::npos)
        return -1;
    return std::stoll(text.substr(at + field.size()), nullptr, 16);
}

/// Runs `runEcoRunExecChild(mode)` in a new process of this binary, and returns the exit code and everything the
/// process wrote to stdout and stderr, before and after the exec.
///
/// Throws if the child cannot be started or checked, is ended by a signal, or has not ended after about 30 seconds, in
/// which case it is killed. The output goes through a temporary file, which is removed once the child has ended.
std::pair<int, std::string> runExecChild(const std::string &mode) {
    namespace ep = Elm::platform;
    ep::SpawnSpec spec;
    spec.program = currentExecutablePath();
    spec.args = {eco_test::kChildFlag, "-", "eco-run-exec", mode};
    spec.shellKind = ep::kShellNone;
    spec.outputPath = (fs::temp_directory_path() /
                       ("eco-run-launch-exec-" + std::to_string(::getpid()) + "-" + mode + ".txt"))
                          .string();
    ep::SpawnedChild child = ep::spawnChild(spec, ep::StdioMode::ToFile, false);
    TEST_ASSERT(child.err == 0);
    ep::ChildExit end;
    bool ended = false;
    for (int i = 0; i < 3000 && !ended; ++i) {
        const ep::ChildState st = ep::pollChild(child, end);
        TEST_ASSERT(st != ep::ChildState::Error);
        ended = st == ep::ChildState::Ended;
        if (!ended)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!ended) {
        ep::killChild(child);
        ep::waitChild(child);
    }
    ep::releaseChild(child);
    const std::string out = slurp(spec.outputPath);
    fs::remove(spec.outputPath);
    if (!ended)
        throw std::runtime_error("eco-run-exec " + mode + " did not end within 30 s; output: " + out);
    if (!end.exited)
        throw std::runtime_error("eco-run-exec " + mode + " did not exit normally; output: " + out);
    return {end.code, out};
}

/// After a successful exec the new program has an empty signal mask and does not ignore SIGPIPE, though the child had
/// SIGUSR1 blocked and SIGPIPE ignored.
void testExecResetsSignals() {
    const auto [code, out] = runExecChild("ok");
    if (code != 0)
        throw std::runtime_error("exit " + std::to_string(code) + ": " + out);
    TEST_ASSERT(statusMask(out, "SigBlk:") == 0);
    const long long ign = statusMask(out, "SigIgn:");
    TEST_ASSERT(ign >= 0);
    TEST_ASSERT((ign & (1LL << (SIGPIPE - 1))) == 0);
}

/// After a failed exec `replaceProcess` returns -3 with the path and the reason, SIGUSR1 is still blocked and SIGPIPE
/// is still ignored.
void testExecFailureRestores() {
    const auto [code, out] = runExecChild("fail");
    if (code != 0)
        throw std::runtime_error("exit " + std::to_string(code) + ": " + out);
    TEST_ASSERT(contains(out, "rc=-3\n"));
    TEST_ASSERT(contains(out, "/nonexistent/eco-run-probe"));
    TEST_ASSERT(contains(out, "No such file"));
    TEST_ASSERT(contains(out, "mask-usr1=1\n"));
    TEST_ASSERT(contains(out, "sigpipe-ign=1\n"));
}

/// After a successful exec the reserved signal is ignored in the new program, no signal is blocked and SIGPIPE is not
/// ignored.
///
/// The old program's handler does not survive the exec, and the default action of a real-time signal ends the process,
/// so a signal sent during the exec must find the signal ignored. None is sent here, so the checks that it is not
/// pending, for the thread (SigPnd) or the process (ShdPnd), do not test that a pending one is discarded.
void testExecIgnoresReservedSignals() {
    const auto [code, out] = runExecChild("reserved");
    if (code != 0)
        throw std::runtime_error("exit " + std::to_string(code) + ": " + out);
    const long long bit = 1LL << (eco::platform::kSampleSignal - 1);
    const long long ign = statusMask(out, "SigIgn:");
    const long long pnd = statusMask(out, "SigPnd:");
    const long long shd = statusMask(out, "ShdPnd:");
    if (ign < 0 || pnd < 0 || shd < 0)
        throw std::runtime_error("no signal lines: " + out);
    TEST_ASSERT(statusMask(out, "SigBlk:") == 0);
    if ((ign & bit) == 0)
        throw std::runtime_error("the reserved signal is not ignored after the exec: " + out);
    TEST_ASSERT((pnd & bit) == 0);
    TEST_ASSERT((shd & bit) == 0);
    TEST_ASSERT((ign & (1LL << (SIGPIPE - 1))) == 0);
}

/// After a failed exec `replaceProcess` returns -3, and the reserved signal has its handler back, which runs when the
/// signal is raised.
void testExecFailureRestoresReserved() {
    const auto [code, out] = runExecChild("reserved-fail");
    if (code != 0)
        throw std::runtime_error("exit " + std::to_string(code) + ": " + out);
    TEST_ASSERT(contains(out, "rc=-3\n"));
    if (!contains(out, "reserved-handler=1\n"))
        throw std::runtime_error("the handler was not restored: " + out);
    TEST_ASSERT(contains(out, "reserved-delivered=1\n"));
}

#else

/// Prints that the test is skipped, and passes.
void testExecIgnoresReservedSignals() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

/// Prints that the test is skipped, and passes.
void testExecFailureRestoresReserved() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

/// Prints that the test is skipped, and passes.
void testExecResetsSignals() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

/// Prints that the test is skipped, and passes.
void testExecFailureRestores() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

#endif // __linux__

#if !defined(_WIN32)

/// The work of the thread that `runEcoRunExecChild` starts: the mode to run, and the result that function returns.
struct ExecChildJob {
    std::string mode;
    int status = 2;
};

/// How often `reservedSignalHandler` has run in this process.
std::atomic<int> g_reservedHits{0};

/// Counts a delivery of the reserved signal in `g_reservedHits`.
void reservedSignalHandler(int, siginfo_t *, void *) { g_reservedHits.fetch_add(1); }

/// Calls `replaceProcess` as the mode of the `ExecChildJob` at `arg` says, and prints what `runEcoRunExecChild`
/// promises. Any mode but the other three is run as `fail`.
///
/// `arg` must not be null, and the job must stay valid until the thread ends. If the process is replaced the function
/// does not return. Otherwise it writes the job's `status` and returns null.
void *execChildThread(void *arg) {
    auto *job = static_cast<ExecChildJob *>(arg);
    std::string err;
    // `exec`, because a shell blocks signals for a moment while it starts a child, and the child could read that mask.
    if (job->mode == "reserved") {
        replaceProcess({"/bin/sh", "-c", "exec grep -E '^(Sig(Blk|Ign|Pnd)|ShdPnd):' /proc/$$/status"}, err);
        std::cout << "exec failed: " << err << std::endl;
        job->status = 3;
        return nullptr;
    }
    if (job->mode == "reserved-fail") {
        const int rc = replaceProcess({"/nonexistent/eco-run-probe"}, err);
        struct sigaction now {};
        sigaction(eco::platform::kSampleSignal, nullptr, &now);
        const bool back = (now.sa_flags & SA_SIGINFO) && now.sa_sigaction == &reservedSignalHandler;
        // `raise` returns only after the handler has run, provided this thread does not block the signal.
        const int before = g_reservedHits.load();
        if (back) ::raise(eco::platform::kSampleSignal);
        std::cout << "rc=" << rc << "\n"
                  << "reserved-handler=" << (back ? 1 : 0) << "\n"
                  << "reserved-delivered=" << (g_reservedHits.load() == before + 1 ? 1 : 0) << "\n"
                  << std::flush;
        job->status = 0;
        return nullptr;
    }
    if (job->mode == "ok") {
        replaceProcess({"/bin/sh", "-c", "exec grep -E '^Sig(Blk|Ign):' /proc/$$/status"}, err);
        std::cout << "exec failed: " << err << std::endl;
        job->status = 3;
        return nullptr;
    }
    const int rc = replaceProcess({"/nonexistent/eco-run-probe"}, err);
    sigset_t cur;
    sigemptyset(&cur);
    pthread_sigmask(SIG_BLOCK, nullptr, &cur);
    struct sigaction pipeNow {};
    sigaction(SIGPIPE, nullptr, &pipeNow);
    std::cout << "rc=" << rc << "\n"
              << "err=" << err << "\n"
              << "mask-usr1=" << (sigismember(&cur, SIGUSR1) == 1 ? 1 : 0) << "\n"
              << "sigpipe-ign=" << (pipeNow.sa_handler == SIG_IGN ? 1 : 0) << "\n"
              << std::flush;
    job->status = 0;
    return nullptr;
}

#endif

} // namespace

int runEcoRunExecChild(const std::string &mode) {
#if defined(_WIN32)
    (void)mode;
    std::cerr << "eco-run-exec: POSIX only\n";
    return 2;
#else
    if (mode != "ok" && mode != "fail" && mode != "reserved" && mode != "reserved-fail") {
        std::cerr << "eco-run-exec: unknown mode '" << mode << "'\n";
        return 2;
    }
    if (mode == "reserved" || mode == "reserved-fail") {
        // The state of a process that samples its Elm thread: the signal is reserved and has a handler.
        if (eco_signal_reserve(eco::platform::kSampleSignal) != 0) {
            std::cerr << "eco-run-exec: cannot reserve the signal\n";
            return 2;
        }
        struct sigaction sa {};
        sa.sa_sigaction = &reservedSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = eco::platform::kSampleSignalFlags;
        sigaction(eco::platform::kSampleSignal, &sa, nullptr);
    }
    // `eco` ignores SIGPIPE when it calls `replaceProcess`. The blocked SIGUSR1 stands for any mask the calling
    // thread might have. The thread created below inherits the mask.
    sigset_t usr1;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &usr1, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    ExecChildJob job{mode};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1 << 20);
    pthread_t thread;
    if (pthread_create(&thread, &attr, execChildThread, &job) != 0) {
        std::cerr << "eco-run-exec: pthread_create failed\n";
        return 2;
    }
    pthread_attr_destroy(&attr);
    pthread_join(thread, nullptr);
    return job.status;
#endif
}

void registerEcoRunLaunchTests(Testing::TestSuite &suite) {
#if !defined(_WIN32)
    suite.add(Testing::UnitTest("EcoRunLaunch: env wins", testEnvWins));
    suite.add(Testing::UnitTest("EcoRunLaunch: env invalid is an error", testEnvInvalidIsAnError));
    suite.add(Testing::UnitTest("EcoRunLaunch: empty env is unset", testEmptyEnvIsUnset));
    suite.add(Testing::UnitTest("EcoRunLaunch: beside", testBeside));
    suite.add(Testing::UnitTest("EcoRunLaunch: build tree, eco inside", testBuildTreeEcoInside));
    suite.add(Testing::UnitTest("EcoRunLaunch: build tree, eco outside", testBuildTreeEcoOutside));
    suite.add(Testing::UnitTest("EcoRunLaunch: prefix is per component", testPrefixIsPerComponent));
    suite.add(Testing::UnitTest("EcoRunLaunch: none", testNoneFound));
    suite.add(Testing::UnitTest("EcoRunLaunch: argv full", testArgvFull));
    suite.add(Testing::UnitTest("EcoRunLaunch: argv no cache", testArgvNoCache));
    suite.add(Testing::UnitTest("EcoRunLaunch: argv defaults", testArgvDefaults));
    suite.add(Testing::UnitTest("EcoRunLaunch: argv clamps", testArgvClamps));
    suite.add(Testing::UnitTest("EcoRunLaunch: argv optimize", testArgvOptimize));
    suite.add(Testing::UnitTest("EcoRunLaunch: request level code", testRequestLevel));
    suite.add(Testing::UnitTest("EcoRunLaunch: stale files", testStaleFiles));
    suite.add(Testing::UnitTest("EcoRunLaunch: stale files, missing dir", testStaleFilesMissingDir));
#endif
    suite.add(Testing::UnitTest("EcoRunLaunch: refusal decision", testRefusalDecision));
    suite.add(Testing::UnitTest("EcoRunLaunch: refusal here", testRefusalHere));
    suite.add(Testing::UnitTest("EcoRunLaunch: launch-exec-resets-signals", testExecResetsSignals));
    suite.add(Testing::UnitTest("EcoRunLaunch: launch-exec-failure-restores", testExecFailureRestores));
    suite.add(Testing::UnitTest("EcoRunLaunch: launch-exec-ignores-reserved-signals", testExecIgnoresReservedSignals));
    suite.add(Testing::UnitTest("EcoRunLaunch: launch-exec-failure-restores-reserved", testExecFailureRestoresReserved));
}
