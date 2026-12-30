//===- EcoRunLaunch.hpp - How `eco run` hands a program to `eco-run` ------===//
//
// `eco run` compiles an Elm program to MLIR, the compiler's intermediate form, and leaves the rest to a second
// executable, `eco-run`, which turns the MLIR into machine code in memory and runs it. This component is the
// step between the two: it finds `eco-run`, builds its command line, and gives the process over to it.
//
// The program travels in a hand-off file. `eco run` writes the program's MLIR to
// `eco-run-<root module>-<process id>.mlir`, and `eco-run` can be told to delete the file once it has read it. A
// run that ends before then leaves its file behind, so this component also finds old ones.
//
// The arguments meant for the Elm program, called the guest here, travel on the same command line, after a
// `--` that keeps `eco-run` from reading them as its own.
//
// On POSIX `eco-run` replaces the program in this process and takes over its id and standard streams, so whatever
// started `eco run` sees one process from start to end. On Windows `eco-run` is a child instead, and this
// process waits for it and ends with its exit code. The CMake option `ECO_RUN_WINDOWS` can turn that off, and
// `eco run` is then refused on Windows.
//
// Only `replaceProcess` gives up the process. The decisions that lead to it are separate functions, which can be
// called without that effect. Everything is in this header, so using it does not require linking the library
// that holds `eco_native_run_jit`, the function that puts the steps together. Nothing here touches the Elm heap.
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

// The switch that lets `eco run` start `eco-run` on Windows: 1 if it may, 0 if it is refused. The CMake option of
// the same name, on by default, defines it as 1. Without a definition it is 0. It changes nothing on other systems.
#ifndef ECO_RUN_WINDOWS
#define ECO_RUN_WINDOWS 0
#endif

#if defined(_WIN32)
#if ECO_RUN_WINDOWS
#include "Spawn.hpp"
#include <windows.h>
// Defined in the runtime library. `RuntimeExports.h` has its contract.
extern "C" [[noreturn]] void eco_terminate_process(int code);
#endif
#else
#include "SignalReserve.hpp"
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <spawn.h>
// The environment of this process, which `replaceProcess` passes on.
extern char **environ;
#endif
#endif

namespace eco::platform {

// ---- the Windows refusal ----

/// The reason given when `eco run` is refused on Windows.
inline constexpr const char *kRunUnsupportedOnWindows = "eco run is not supported on Windows yet";

/// Returns why `eco run` cannot start `eco-run`, or null if it can. It is refused only when `windows` is true and
/// `windowsEnabled` is false. The text is a constant that is never freed.
constexpr const char *runUnsupportedReason(bool windows, bool windowsEnabled) {
    return (windows && !windowsEnabled) ? kRunUnsupportedOnWindows : nullptr;
}

/// Returns why this build of `eco run` cannot start `eco-run`, or null if it can, as `runUnsupportedReason` does
/// for the system it was built for and its `ECO_RUN_WINDOWS`.
inline const char *runUnsupportedHere() {
#if defined(_WIN32)
    return runUnsupportedReason(true, ECO_RUN_WINDOWS != 0);
#else
    return runUnsupportedReason(false, ECO_RUN_WINDOWS != 0);
#endif
}

// ---- finding eco-run ----

#if defined(_WIN32)
/// The file name of the `eco-run` executable.
inline constexpr const char *kEcoRunFileName = "eco-run.exe";
#else
/// The file name of the `eco-run` executable.
inline constexpr const char *kEcoRunFileName = "eco-run";
#endif

/// What `locateEcoRun` needs to know about its surroundings to find `eco-run`.
struct EcoRunPlaces {
    /// The value of the environment variable `ECO_RUN`. Null and "" both mean that it is not set. The string is
    /// not owned, and must stay valid until `locateEcoRun` returns.
    const char *ecoRunEnv;
    std::string ecoPath;   ///< The path of the running `eco`, or "" if it is not known.
    std::string buildPath; ///< The `eco-run` of the tree `eco` was built in, or "" if that build had none.
    std::string buildRoot; ///< The root directory of that build tree. If empty, the tree is not used.
};

/// The outcome of `locateEcoRun`: the `path` of the `eco-run` to start or, when `path` is empty, the reason in
/// `error`.
struct EcoRunFound {
    std::string path;
    std::string error;
};

/// Returns whether `path` is `root` or lies inside it. Neither may be empty.
///
/// Symbolic links are resolved in the part of each path that exists. Whole components are compared, so `/b2/x`
/// is not inside `/b`. The result is false if the file system reports an error for either path.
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
        r = r.parent_path(); // Drops a trailing '/', which would count as a component.
    auto mismatch = std::mismatch(r.begin(), r.end(), p.begin(), p.end());
    return mismatch.first == r.end();
}

/// Finds the `eco-run` to start. `isExecutable` decides whether the file at a path can be run.
///
/// If `ECO_RUN` is set, only that path is considered. When it cannot be run the result is an error and no other
/// place is tried, so that a wrong setting does not silently run another `eco-run`. Otherwise the `eco-run` in
/// the directory of `eco` is taken, or failing that the one in the build tree. The build tree counts only if
/// `eco` itself lies inside it, so that an installed `eco` never runs a path that was compiled into it on the
/// build machine.
///
/// The error can have several lines and does not end with a newline. When all places fail, it lists them with
/// the reason for each. Its "not there" also covers a file that exists but that `isExecutable` refused.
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

// ---- the eco-run command line ----

/// What `eco run` asks `eco-run` to do, as `ecoRunArgv` turns it into a command line.
struct EcoRunRequest {
    /// The program to run. It must not start with `-`, which `eco-run` would take for an option. An absolute
    /// path never does.
    std::string mlirPath;
    std::string programName; ///< The name the guest sees as its `argv[0]`. If empty, `eco-run` chooses one.
    std::string cacheDir;    ///< The directory of `eco-run`'s cache of compiled code. Empty means no cache.
    int optLevel = -1;       ///< The level for `-O<n>`; above 3 counts as 3. Negative means that none is sent.
    bool optimize = false;   ///< Sends `--optimize` instead of a level, and `optLevel` is then ignored.
    bool deleteInput = true; ///< Whether `eco-run` deletes the file at `mlirPath` once it has read it.
    std::vector<std::string> guestArgs;
};

/// The level code that asks for `eco-run`'s `--optimize` instead of a numbered level.
///
/// A level code is the one number in which the compiler passes on the optimization it wants, and
/// `ecoRunRequestLevel` says what each value means. The compiler, which is written in Elm, has this value as a
/// literal of its own, so the two must be changed together.
inline constexpr int kEcoRunOptimizeLevel = -2;

/// Sets `optimize` and `optLevel` of `r` from the level code `level`, and leaves the rest of `r` alone.
///
/// `kEcoRunOptimizeLevel` asks for `--optimize`. From 0 up the code is the level of `-O<n>`. Any other negative
/// code sends neither, which leaves `eco-run` in its development mode.
inline void ecoRunRequestLevel(int level, EcoRunRequest &r) {
    r.optimize = level == kEcoRunOptimizeLevel;
    r.optLevel = r.optimize ? -1 : level;
}

/// Returns the command line that makes the `eco-run` at `exe` carry out `r`, with `exe` as its first element:
///
///     exe [--optimize | -O<n>] [--program-name=<name>] (--cache-dir=<dir> | --no-cache) [--delete-input]
///         <mlir path> -- <guest arguments>
///
/// The `--` is there even without guest arguments. `eco-run` reads no options after it, so a guest argument such
/// as `-O3` reaches the guest. What the level options mean is decided by `eco::run::chooseRunLevel`: with neither
/// of them, and with `--optimize`, functions may start at a low level and be compiled again when they prove hot.
///
/// No other option is sent. The number of compile threads and the like are left to `eco-run`'s defaults and to
/// the environment variables it reads, such as `ECO_JIT_EAGER` and `ECO_RUN_SPECULATE`.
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

/// Returns the hand-off files that earlier runs of the same root module seem to have left beside `mlirPath`, sorted
/// by path. It deletes nothing.
///
/// Files are judged by name and age. The prefix is the file name of `mlirPath` up to and including its last `-`,
/// and a name matches if it is that prefix, one or more digits, and `.mlir`. The file must also be a regular file
/// last modified more than `maxAge` before `now`. `mlirPath` itself is never in the result, and need not exist. If
/// its file name has no `-`, or it has no directory part, the result is empty.
///
/// File system errors are not reported. A file that cannot be examined is left out, and if the directory cannot
/// be read, or not to its end, the result holds what was found until then.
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
/// Tells Windows that Ctrl-C and Ctrl-Break have been handled, so that they do not end this process while it waits
/// for `eco-run`. Any other event is left to the next handler.
///
/// `eco-run` shares the console, receives these events itself and decides what to do. A handler function is not
/// inherited by a child, whereas the setting made by `SetConsoleCtrlHandler(nullptr, TRUE)` is, and would make
/// `eco-run` ignore Ctrl-C as well.
inline BOOL WINAPI ignoreCtrl(DWORD type) {
    return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}
} // namespace detail
#endif

/// Gives this process over to the program at the path `argv[0]`, run with the arguments `argv`. Returns only on
/// failure, with the result -3 and the reason in `err`. An empty `argv` is a failure.
///
/// The C++ streams `std::cout` and `std::cerr` and all C output streams are flushed first, even if the call then
/// fails. On success no `atexit` handler or static destructor of this process runs.
///
/// On POSIX the new program replaces this one and keeps its process id, environment, working directory and
/// standard streams. All other threads of this process end. The new program starts with no signal blocked and
/// with the default action for SIGPIPE, which the runtime sets to be ignored when a program starts and which
/// would otherwise stay ignored. A signal that this process ignores for another reason, such as SIGINT in a
/// background job, stays ignored. The systems differ in two ways:
/// - On macOS every descriptor but 0 to 2 is closed. Elsewhere only those marked close-on-exec are.
/// - Except on macOS, the signals reserved with `eco_signal_reserve` are ignored during the change and in the new
///   program, for the reason `ignoreReservedSignalsForExec` gives.
///
/// After a failure on POSIX the calling thread's signal mask and the signal actions are as they were before the call,
/// but a reserved signal that was pending or arrived in between may be lost. Except on macOS, a signal that the
/// caller had blocked can be delivered during the call.
///
/// On Windows the new program is a child with the same standard streams, in a Job that is meant to end it if this
/// process ends first. This process waits for it, ignoring Ctrl-C and Ctrl-Break, and then ends with its exit
/// code. A build without `ECO_RUN_WINDOWS` fails with `kRunUnsupportedOnWindows`.
///
/// No unit test runs the macOS and Windows code.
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
    // Not `exit` or `std::_Exit`: both end in `ExitProcess`, which can hang while detached service threads run.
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
    // The mask is emptied before the reserved signals are ignored. Until the exec, an ignored signal is
    // discarded on arrival only if it is not blocked.
    sigset_t noMask, oldMask;
    sigemptyset(&noMask);
    pthread_sigmask(SIG_SETMASK, &noMask, &oldMask);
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
