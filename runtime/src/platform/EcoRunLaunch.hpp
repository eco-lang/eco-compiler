//===- EcoRunLaunch.hpp - how `eco run` hands a program to eco-run --------===//
//
// `eco run` compiles a program to MLIR in the `eco` process and then replaces that process with
// `eco-run`, which lowers the MLIR lazily and runs it in memory (plans/eco-run-jit-09-cli.md; the
// index plans/eco-run-jit.md, sections 3.1, 3.2 and 3.4; invariant ExecHandOver). This header holds
// every decision of that hand-over as pure helpers, plus the exec itself:
//
// - `locateEcoRun`: where `eco-run` is looked for, in order: `ECO_RUN`, beside `eco`, and the
//   build-tree path only when `eco` itself lies inside that build tree.
// - `ecoRunArgv`: the `eco-run` command line. Of the lowering options only `-O<n>` is passed;
//   `eco-run` lowers each unit on first call on its own automatic thread count.
// - `staleHandOffFiles`: hand-off files of the same root that a killed run left behind.
// - `replaceProcess`: the exec (POSIX), or spawn, wait and exit (Windows, with the CMake option
//   ECO_RUN_WINDOWS).
// - `runUnsupportedReason` / `runUnsupportedHere`: the refusal of a Windows build made with
//   ECO_RUN_WINDOWS=OFF.
//
// It is header-only so that the unit-test binary, which does not link the native driver, can run
// every helper and the exec in a spawned child. Nothing here touches the Elm heap.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_ECORUNLAUNCH_HPP
#define ECO_PLATFORM_ECORUNLAUNCH_HPP

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

// The CMake option ECO_RUN_WINDOWS (default ON) defines this to 1; a translation unit built
// without the definition sees `eco run` as not enabled on Windows. It has no effect elsewhere.
#ifndef ECO_RUN_WINDOWS
#define ECO_RUN_WINDOWS 0
#endif

#if defined(_WIN32)
#if ECO_RUN_WINDOWS
#include "Spawn.hpp"
#include <windows.h>
extern "C" [[noreturn]] void eco_terminate_process(int code); // RuntimeExports.cpp
#endif
#else
#include "SignalReserve.hpp"
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <spawn.h>
extern char **environ;
#endif
#endif

namespace eco::platform {

// ---- the Windows refusal (only a build with ECO_RUN_WINDOWS=OFF refuses) ----

// The message of the refusal, written to stderr before `eco run` exits 1.
inline constexpr const char *kRunUnsupportedOnWindows = "eco run is not supported on Windows yet";

// The reason `eco run` cannot start eco-run on a platform, or null when it can: refused on
// Windows unless the build enabled it with the CMake option ECO_RUN_WINDOWS (default ON).
constexpr const char *runUnsupportedReason(bool windows, bool windowsEnabled) {
    return (windows && !windowsEnabled) ? kRunUnsupportedOnWindows : nullptr;
}

// `runUnsupportedReason` for this build.
inline const char *runUnsupportedHere() {
#if defined(_WIN32)
    return runUnsupportedReason(true, ECO_RUN_WINDOWS != 0);
#else
    return runUnsupportedReason(false, ECO_RUN_WINDOWS != 0);
#endif
}

// ---- finding eco-run (index 3.4) ----

#if defined(_WIN32)
inline constexpr const char *kEcoRunFileName = "eco-run.exe";
#else
inline constexpr const char *kEcoRunFileName = "eco-run";
#endif

/** The places `locateEcoRun` looks in, as plain data so the tests can give any of them. */
struct EcoRunPlaces {
    const char *ecoRunEnv; // getenv("ECO_RUN"); null or "" when unset
    std::string ecoPath;   // the running eco's path (currentExecutablePath); "" when unknown
    std::string buildPath; // the build tree's eco-run (EcoBootConfig.h); "" when the build had none
    std::string buildRoot; // the build tree's root (EcoBootConfig.h)
};

/** The result of `locateEcoRun`: the path to start, or, when it is empty, why none was found. */
struct EcoRunFound {
    std::string path;
    std::string error;
};

// True when `path` lies under `root`: both made weakly canonical, then compared component by
// component, so /b2/x is not under /b. False when either cannot be made canonical.
inline bool isUnder(const std::string &path, const std::string &root) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(path), ec);
    if (ec)
        return false;
    fs::path r = fs::weakly_canonical(fs::path(root), ec);
    if (ec)
        return false;
    r = r.lexically_normal();
    if (!r.has_filename() && r.has_relative_path())
        r = r.parent_path(); // drop a trailing '/'
    auto mismatch = std::mismatch(r.begin(), r.end(), p.begin(), p.end());
    return mismatch.first == r.end();
}

// Finds the eco-run to start (index 3.4). A non-empty `ECO_RUN` is used if `isExecutable` accepts
// it and is otherwise an error naming it, with no fall-through: a wrong explicit setting must not
// silently run another eco-run. Then eco-run beside eco. Then the build tree's eco-run, only when
// eco itself lies inside that build tree, so an installed eco never execs a path baked in on the
// build machine. When nothing is found, the error lists the three places and why each was not used.
inline EcoRunFound locateEcoRun(const EcoRunPlaces &p,
                                const std::function<bool(const std::string &)> &isExecutable) {
    if (p.ecoRunEnv && *p.ecoRunEnv) {
        std::string v = p.ecoRunEnv;
        if (isExecutable(v))
            return {v, {}};
        return {{}, "ECO_RUN is set to '" + v + "', which is not an executable file"};
    }
    std::string dir = p.ecoPath.empty()
                          ? std::string()
                          : std::filesystem::path(p.ecoPath).parent_path().generic_string();
    std::string beside = dir.empty() ? std::string() : dir + "/" + kEcoRunFileName;
    if (!beside.empty() && isExecutable(beside))
        return {beside, {}};
    bool inTree = !p.ecoPath.empty() && !p.buildRoot.empty() && isUnder(p.ecoPath, p.buildRoot);
    if (inTree && !p.buildPath.empty() && isExecutable(p.buildPath))
        return {p.buildPath, {}};
    std::string msg = "cannot find eco-run, the program that runs a compiled Elm program. Looked for:\n"
                      "    $ECO_RUN  (not set)\n";
    msg += "    " + (beside.empty() ? std::string("<the directory of eco is unknown>") : beside) +
           "  (beside eco: not there)\n";
    if (p.buildPath.empty())
        msg += "    <none>  (the build tree: this eco was built without eco-run)";
    else if (!inTree)
        msg += "    " + p.buildPath + "  (the build tree: not used, this eco is not in it)";
    else
        msg += "    " + p.buildPath + "  (the build tree: not there)";
    return {{}, msg};
}

// ---- the eco-run command line (index 3.2) ----

/** What `eco run` asks eco-run to do: the input of `ecoRunArgv`. */
struct EcoRunRequest {
    std::string mlirPath;    // absolute, so it never starts with '-'
    std::string programName; // the guest's argv[0]; "" leaves eco-run's default
    std::string cacheDir;    // "" -> --no-cache
    int optLevel = -1;       // the level of every lazy unit, clamped to 3; negative: leave out
    bool optimize = false;   // send --optimize in the place of -O<n> (optLevel is then unused)
    bool deleteInput = true;
    std::vector<std::string> guestArgs;
};

// The level code by which `eco run` asks for `eco-run --optimize` (runtime/src/codegen/
// EcoNativeAPI.h; `Terminal.Make.runLevel` in the compiler sends it for an optimized-mode build
// at the mode's default level).
inline constexpr int kEcoRunOptimizeLevel = -2;

// Puts the level code `eco run` hands over into the request: `kEcoRunOptimizeLevel` asks for
// --optimize, any other negative value leaves the level out (`runLevel` sends -1 for a dev-mode
// build at the mode's default level: eco-run's own default is dev mode, which tiers from -O0),
// 0 and above is -O<n>.
inline void ecoRunRequestLevel(int level, EcoRunRequest &r) {
    r.optimize = level == kEcoRunOptimizeLevel;
    r.optLevel = r.optimize ? -1 : level;
}

// The argv that starts `exe` on the request:
//   exe [--optimize | -O<n>] --program-name=<p> (--cache-dir=<d> | --no-cache) --delete-input <mlir> -- <guest args>
// --optimize when the request says so (eco-run then starts every unit at -O0 and lowers hot units
// again at -O2, or lowers every unit at -O2 when tiering is off; SYS_010), else -O<n>, or no
// level option at all (dev mode: tiered from -O0, or every unit at -O0 when tiering is off).
// No --split, --parallel-opt, --jit-threads, --eager or --speculate: eco-run lowers lazily on its
// own automatic thread count, and ECO_JIT_EAGER, ECO_RUN_SPECULATE and ECO_JIT_UNIT_MAX_OPS reach
// it through the environment. `--` is always sent, so a guest's `-O3` never reaches eco-run's
// parser.
inline std::vector<std::string> ecoRunArgv(const std::string &exe, const EcoRunRequest &r) {
    std::vector<std::string> a{exe};
    if (r.optimize)
        a.push_back("--optimize");
    else if (r.optLevel >= 0)
        a.push_back("-O" + std::to_string(std::min(r.optLevel, 3)));
    if (!r.programName.empty())
        a.push_back("--program-name=" + r.programName);
    a.push_back(r.cacheDir.empty() ? std::string("--no-cache") : "--cache-dir=" + r.cacheDir);
    if (r.deleteInput)
        a.push_back("--delete-input");
    a.push_back(r.mlirPath);
    a.push_back("--");
    a.insert(a.end(), r.guestArgs.begin(), r.guestArgs.end());
    return a;
}

// ---- stale hand-off files ----

// The hand-off files of the same root as `mlirPath` in its directory, other than `mlirPath`
// itself, last modified more than `maxAge` before `now`. The prefix is the file name of
// `mlirPath` up to and including its last '-'; a candidate matches when its name is the prefix,
// one or more ASCII digits, then ".mlir", and it is a regular file. Such files are left only by a
// run killed between the write and eco-run's read, or by a run that could not start eco-run.
// Every filesystem error is swallowed; the result is sorted.
inline std::vector<std::filesystem::path> staleHandOffFiles(const std::filesystem::path &mlirPath,
                                                            std::filesystem::file_time_type now,
                                                            std::chrono::seconds maxAge) {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    const std::string own = mlirPath.filename().string();
    const auto dash = own.rfind('-');
    if (dash == std::string::npos)
        return out;
    const std::string prefix = own.substr(0, dash + 1);
    const std::string ext = ".mlir";
    std::error_code ec;
    fs::directory_iterator it(mlirPath.parent_path(), ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name == own || name.size() <= prefix.size() + ext.size())
            continue;
        if (name.compare(0, prefix.size(), prefix) != 0)
            continue;
        if (name.compare(name.size() - ext.size(), ext.size(), ext) != 0)
            continue;
        const std::string digits = name.substr(prefix.size(), name.size() - prefix.size() - ext.size());
        if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
            continue;
        std::error_code fe;
        if (!it->is_regular_file(fe) || fe)
            continue;
        const auto written = it->last_write_time(fe);
        if (fe)
            continue;
        if (now - written > maxAge)
            out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---- replacing the process ----

#if defined(_WIN32) && ECO_RUN_WINDOWS
namespace detail {
// Lets eco survive Ctrl-C and Ctrl-Break while the child decides; a handler routine, unlike
// SetConsoleCtrlHandler(nullptr, TRUE), is not inherited by the child.
inline BOOL WINAPI ignoreCtrl(DWORD type) {
    return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}
} // namespace detail
#endif

// Replaces this process with argv[0] run with `argv`. Returns only on failure: -3 and the reason in
// `err`, with the signal mask, the SIGPIPE disposition and the actions of the reserved signals as
// they were before the call.
//
// First the C++ and C streams are flushed (Elm's writes are already on their descriptors).
// - Linux and other POSIX but Apple: the calling thread's signal mask is emptied and SIGPIPE set to
//   SIG_DFL, the two pieces of signal state eco itself changes, and every signal reserved with
//   `eco_signal_reserve` is set to be ignored (SYS_013; SignalReserve.hpp says why), so the new
//   image starts with those ignored; then `execv`. Environment, working
//   directory, descriptors 0-2 and the pid carry over; threads, heap and every close-on-exec
//   descriptor go; no atexit handler runs. Inherited dispositions (an ignored SIGINT of a
//   background job) pass on, as to a native executable; eco-run's initProgramProcess ignores
//   SIGPIPE again.
// - macOS: posix_spawn with POSIX_SPAWN_SETEXEC (replaces the process like execve),
//   POSIX_SPAWN_CLOEXEC_DEFAULT (closes every descriptor but 0-2, whatever its flag), and the
//   empty mask and default SIGPIPE set for the new image only. Unverified: no macOS host was used.
// - Windows with ECO_RUN_WINDOWS: eco-run is spawned (spawnChild, SYS_007) with the standard
//   handles inherited in a kill-on-close Job, waited for, and this process ends with its exit code
//   through eco_terminate_process; it never returns after a successful start. Unverified.
// - Windows without it: returns -3 with kRunUnsupportedOnWindows at once.
inline int replaceProcess(const std::vector<std::string> &argv, std::string &err) {
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    if (argv.empty()) {
        err = "no program to start";
        return -3;
    }
#if defined(_WIN32)
#if ECO_RUN_WINDOWS
    namespace ep = Elm::platform;
    ep::SpawnSpec spec;
    spec.program = argv[0];
    spec.args.assign(argv.begin() + 1, argv.end());
    spec.shellKind = ep::kShellNone;
    spec.killTreeOnRelease = true;
    SetConsoleCtrlHandler(detail::ignoreCtrl, TRUE);
    ep::SpawnedChild child = ep::spawnChild(spec, ep::StdioMode::Inherit, false);
    if (child.err != 0) {
        SetConsoleCtrlHandler(detail::ignoreCtrl, FALSE);
        err = "cannot start " + argv[0] + ": " + std::strerror(child.err);
        return -3;
    }
    const ep::ChildExit end = ep::waitChild(child);
    ep::releaseChild(child);
    std::fflush(nullptr);
    // Not std::_Exit or exit: ExitProcess can hang on detached service threads (eco_entry.cpp).
    eco_terminate_process(end.exited ? end.code : end.signaled ? end.signal : 1);
#else
    err = kRunUnsupportedOnWindows;
    return -3;
#endif
#else
    std::vector<char *> cargv;
    for (const auto &a : argv)
        cargv.push_back(const_cast<char *>(a.c_str()));
    cargv.push_back(nullptr);
#if defined(__APPLE__)
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&fa);
    sigset_t noMask, defaults;
    sigemptyset(&noMask);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigmask(&attr, &noMask);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT |
                                        POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    for (int fd = 0; fd <= 2; ++fd)
        posix_spawn_file_actions_addinherit_np(&fa, fd);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, cargv[0], &fa, &attr, cargv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    err = "cannot start " + argv[0] + ": " + std::strerror(rc);
    return -3;
#else
    // The mask is emptied defensively (eco blocks nothing on this thread today); SIGPIPE is the
    // disposition eco changed itself.
    sigset_t noMask, oldMask;
    sigemptyset(&noMask);
    pthread_sigmask(SIG_SETMASK, &noMask, &oldMask);
    // After the mask is emptied, so no reserved signal is blocked: every reserved signal is ignored
    // from here on, which discards its pending instances and every instance generated until the
    // exec has replaced the image (SYS_013). The new image starts with them ignored.
    ReservedExecState reserved;
    ignoreReservedSignalsForExec(reserved);
    struct sigaction dfl {};
    struct sigaction oldPipe {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGPIPE, &dfl, &oldPipe);
    ::execv(cargv[0], cargv.data());
    const int e = errno;
    sigaction(SIGPIPE, &oldPipe, nullptr);
    restoreReservedSignalsAfterFailedExec(reserved);
    pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);
    err = "cannot start " + argv[0] + ": " + std::strerror(e);
    return -3;
#endif
#endif
}

} // namespace eco::platform

#endif // ECO_PLATFORM_ECORUNLAUNCH_HPP
