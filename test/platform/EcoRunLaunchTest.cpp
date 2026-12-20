//===- EcoRunLaunchTest.cpp - the `eco run` launcher (plans/eco-run-jit-09-cli.md) ===//
//
// The pure helpers of runtime/src/platform/EcoRunLaunch.hpp are checked against tables:
// `locateEcoRun` with a set of paths standing for the executable files, `ecoRunArgv`,
// `staleHandOffFiles` on a temporary directory, and the Windows refusal decision.
//
// The exec (`replaceProcess`) changes the process it runs in, so each exec test spawns a copy of
// this binary (`--isolated-child - eco-run-exec <mode>`, test/main.cpp). The child blocks SIGUSR1
// and ignores SIGPIPE, as eco ignores SIGPIPE, then calls `replaceProcess` from a second thread,
// as eco calls it from its mutator thread:
//   - `ok` execs /bin/sh, which prints the SigBlk and SigIgn lines of its own /proc status: the
//     new image must start with an empty mask and SIGPIPE not ignored (invariant ExecHandOver);
//   - `fail` execs a program that does not exist: `replaceProcess` must return -3 with the path
//     and the reason, and leave the mask and the SIGPIPE disposition as they were;
//   - `reserved` and `reserved-fail` do the same after reserving the sampler's signal and
//     installing a handler for it (SYS_013): the new image must start with that signal ignored
//     and not pending, and a failed exec must leave the handler installed.
// The exec tests run on Linux only (they read /proc); elsewhere they say so and pass.
//
//===----------------------------------------------------------------------===//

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

bool contains(const std::string &haystack, const std::string &needle) {
    return haystack.find(needle) != std::string::npos;
}

#if !defined(_WIN32)

// ---- locateEcoRun ----

// An `isExecutable` that accepts exactly the paths in `paths`.
std::function<bool(const std::string &)> executables(std::set<std::string> paths) {
    return [paths = std::move(paths)](const std::string &p) { return paths.count(p) != 0; };
}

void testEnvWins() {
    EcoRunPlaces places{"/x/eco-run", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/x/eco-run", "/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/x/eco-run");
    TEST_ASSERT(f.error.empty());
}

void testEnvInvalidIsAnError() {
    EcoRunPlaces places{"/nope", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "ECO_RUN"));
    TEST_ASSERT(contains(f.error, "/nope"));
}

void testEmptyEnvIsUnset() {
    EcoRunPlaces places{"", "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/opt/eco/bin/eco-run");
}

void testBeside() {
    EcoRunPlaces places{nullptr, "/opt/eco/bin/eco", "", ""};
    EcoRunFound f = locateEcoRun(places, executables({"/opt/eco/bin/eco-run"}));
    TEST_ASSERT(f.path == "/opt/eco/bin/eco-run");
}

void testBuildTreeEcoInside() {
    EcoRunPlaces places{nullptr, "/b/compiler/build-kernel/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path == "/b/runtime/src/codegen/eco-run");
}

void testBuildTreeEcoOutside() {
    EcoRunPlaces places{nullptr, "/opt/eco/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "not used, this eco is not in it"));
}

void testPrefixIsPerComponent() {
    TEST_ASSERT(!isUnder("/b2/eco", "/b"));
    TEST_ASSERT(isUnder("/b/eco", "/b"));
    TEST_ASSERT(isUnder("/b/eco", "/b/"));
    EcoRunPlaces places{nullptr, "/b2/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({"/b/runtime/src/codegen/eco-run"}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "not used, this eco is not in it"));
}

void testNoneFound() {
    EcoRunPlaces places{nullptr, "/b/compiler/build-kernel/bin/eco", "/b/runtime/src/codegen/eco-run", "/b"};
    EcoRunFound f = locateEcoRun(places, executables({}));
    TEST_ASSERT(f.path.empty());
    TEST_ASSERT(contains(f.error, "$ECO_RUN  (not set)"));
    TEST_ASSERT(contains(f.error, "/b/compiler/build-kernel/bin/eco-run  (beside eco: not there)"));
    TEST_ASSERT(contains(f.error, "the build tree: not there"));
}

// ---- ecoRunArgv ----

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

void testArgvDefaults() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.deleteInput = false;
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    const std::vector<std::string> want{"/e/eco-run", "--no-cache", "/m.mlir", "--"};
    TEST_ASSERT(a == want);
}

void testArgvClamps() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.optLevel = 7;
    const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
    TEST_ASSERT(a.size() >= 2 && a[1] == "-O3");
}

// `eco run --optimize` asks eco-run for --optimize, not for -O2: eco-run then starts at -O0 and
// tiers, or lowers every unit at -O2 when tiering is off (SYS_010).
void testArgvOptimize() {
    EcoRunRequest r;
    r.mlirPath = "/m.mlir";
    r.programName = "src/Main.elm";
    r.cacheDir = "/c";
    r.optimize = true;
    const std::vector<std::string> want{"/e/eco-run", "--optimize", "--program-name=src/Main.elm",
                                        "--cache-dir=/c", "--delete-input", "/m.mlir", "--"};
    TEST_ASSERT(ecoRunArgv("/e/eco-run", r) == want);
    // A level left in the request is not sent beside it.
    r.optLevel = 2;
    TEST_ASSERT(ecoRunArgv("/e/eco-run", r) == want);
}

// The level code of the hand-over: -2 is --optimize, other negative values send no level (-1 is
// what a dev-mode `eco run` sends: eco-run's own default, which tiers from -O0), and 0 and above
// is -O<n>.
void testRequestLevel() {
    struct Row {
        int code;
        bool optimize;
        int level;
        const char *second;   // argv[1]
    };
    const Row rows[] = {{-2, true, -1, "--optimize"}, {-1, false, -1, "--no-cache"},
                        {-3, false, -3, "--no-cache"}, {0, false, 0, "-O0"},
                        {2, false, 2, "-O2"},         {9, false, 9, "-O3"}};
    TEST_ASSERT(kEcoRunOptimizeLevel == -2);
    for (const Row &row : rows) {
        EcoRunRequest r;
        r.mlirPath = "/m.mlir";
        r.optimize = !row.optimize;   // the helper sets both fields
        ecoRunRequestLevel(row.code, r);
        TEST_ASSERT(r.optimize == row.optimize);
        TEST_ASSERT(r.optLevel == row.level);
        const std::vector<std::string> a = ecoRunArgv("/e/eco-run", r);
        TEST_ASSERT(a.size() >= 2 && a[1] == row.second);
    }
}

// ---- staleHandOffFiles ----

// Creates `dir/name`, last modified `age` before now.
void touchAged(const fs::path &dir, const std::string &name, std::chrono::seconds age) {
    std::ofstream(dir / name) << "x";
    fs::last_write_time(dir / name, fs::file_time_type::clock::now() - age);
}

void testStaleFiles() {
    const fs::path dir = fs::temp_directory_path() / ("eco-run-launch-test-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    using std::chrono::hours;
    touchAged(dir, "eco-run-Main-1.mlir", hours(48));
    touchAged(dir, "eco-run-Main-2.mlir", hours(1));
    touchAged(dir, "eco-run-Main-3.mlir", hours(48)); // the current run's own file
    touchAged(dir, "eco-run-MainX-4.mlir", hours(48));
    touchAged(dir, "eco-run-Main-x.mlir", hours(48));
    touchAged(dir, "eco-run-Main-5.mlirx", hours(48));
    const auto stale = staleHandOffFiles(dir / "eco-run-Main-3.mlir", fs::file_time_type::clock::now(), hours(24));
    fs::remove_all(dir);
    TEST_ASSERT(stale.size() == 1);
    TEST_ASSERT(stale[0].filename() == "eco-run-Main-1.mlir");
}

void testStaleFilesMissingDir() {
    const fs::path dir = fs::temp_directory_path() / "eco-run-launch-test-no-such-dir" / "deeper";
    const auto stale = staleHandOffFiles(dir / "eco-run-Main-3.mlir", fs::file_time_type::clock::now(),
                                         std::chrono::hours(24));
    TEST_ASSERT(stale.empty());
}

#endif // !_WIN32

// ---- the Windows refusal ----

void testRefusalDecision() {
    const char *off = runUnsupportedReason(true, false);
    TEST_ASSERT(off != nullptr);
    TEST_ASSERT(std::string(off) == "eco run is not supported on Windows yet");
    TEST_ASSERT(runUnsupportedReason(true, true) == nullptr);
    TEST_ASSERT(runUnsupportedReason(false, false) == nullptr);
    TEST_ASSERT(runUnsupportedReason(false, true) == nullptr);
}

void testRefusalHere() {
#if defined(_WIN32)
    TEST_ASSERT((runUnsupportedHere() == nullptr) == (ECO_RUN_WINDOWS != 0));
#else
    TEST_ASSERT(runUnsupportedHere() == nullptr);
#endif
}

// ---- the exec, in a spawned child ----

#if defined(__linux__)

std::string slurp(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// The hexadecimal value after `field` ("SigBlk:") on its line of `text`, or -1 when absent.
long long statusMask(const std::string &text, const std::string &field) {
    const auto at = text.find(field);
    if (at == std::string::npos)
        return -1;
    return std::stoll(text.substr(at + field.size()), nullptr, 16);
}

// Runs `<self> --isolated-child - eco-run-exec <mode>` with its output in a temporary file,
// waiting at most 30 s, and returns its exit code and output.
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

void testExecResetsSignals() {
    const auto [code, out] = runExecChild("ok");
    if (code != 0)
        throw std::runtime_error("exit " + std::to_string(code) + ": " + out);
    TEST_ASSERT(statusMask(out, "SigBlk:") == 0);
    const long long ign = statusMask(out, "SigIgn:");
    TEST_ASSERT(ign >= 0);
    TEST_ASSERT((ign & (1LL << (SIGPIPE - 1))) == 0);
}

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

// The exec leaves a reserved signal ignored and not pending (SYS_013): the handler the old image
// had is gone after an exec, and the default action of a real-time signal ends the process, so an
// instance generated during the exec must find the signal ignored.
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

// A failed exec puts the reserved signal's handler back.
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

void testExecIgnoresReservedSignals() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

void testExecFailureRestoresReserved() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

void testExecResetsSignals() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

void testExecFailureRestores() {
    std::cout << "  (skipped: the exec tests read /proc and run on Linux only)" << std::endl;
}

#endif // __linux__

#if !defined(_WIN32)

// What the exec thread of `runEcoRunExecChild` does, and its exit status for the process.
struct ExecChildJob {
    std::string mode;
    int status = 2;
};

// How often the handler of the reserved signal ran in this process.
std::atomic<int> g_reservedHits{0};
void reservedSignalHandler(int, siginfo_t *, void *) { g_reservedHits.fetch_add(1); }

void *execChildThread(void *arg) {
    auto *job = static_cast<ExecChildJob *>(arg);
    std::string err;
    if (job->mode == "reserved") {
        replaceProcess({"/bin/sh", "-c", "grep -E '^(Sig(Blk|Ign|Pnd)|ShdPnd):' /proc/$$/status"}, err);
        std::cout << "exec failed: " << err << std::endl;
        job->status = 3;
        return nullptr;
    }
    if (job->mode == "reserved-fail") {
        const int rc = replaceProcess({"/nonexistent/eco-run-probe"}, err);
        struct sigaction now {};
        sigaction(eco::platform::kSampleSignal, nullptr, &now);
        const bool back = (now.sa_flags & SA_SIGINFO) && now.sa_sigaction == &reservedSignalHandler;
        // Delivered to this thread before raise returns when the handler is back and unblocked.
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
        replaceProcess({"/bin/sh", "-c", "grep -E '^Sig(Blk|Ign):' /proc/$$/status"}, err);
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
        // What a tiering eco has: the sampler's signal reserved, with a handler.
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
    // The signal state eco has when it execs: SIGPIPE ignored; SIGUSR1 blocked stands for any mask
    // the calling thread might carry. The thread created below inherits the mask.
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
