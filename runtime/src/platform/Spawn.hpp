//===- Spawn.hpp - start a child process without fork ---------------------===//
//
// This component starts child processes without `fork`, because a fork is costly and hazardous in a process
// that runs the garbage collector. `fork` runs the handlers registered with `pthread_atfork`, and the
// collector's handlers stop its helper threads and take the runtime locks registered with them. The child also
// begins as a copy of the parent's memory and locks.
//
// It has one function to start a child, `spawnChild`, and four to follow it: `pollChild`, `waitChild`,
// `killChild` and `releaseChild`. On Windows it also keeps a registry of process handles, so that code that
// knows only a child's pid can get the handle to wait on. The inputs are plain data with no Elm values, and
// nothing here touches the Elm heap, so a caller copies its inputs out of the heap first.
//
// On POSIX a child is started with `posix_spawn` or `posix_spawnp`, and this component relies on those not
// running the `pthread_atfork` handlers, which POSIX leaves to the C library. On Windows it is started with
// `CreateProcessW`, which is given an explicit list of the handles to inherit: at most the three standard
// streams chosen for the child.
//
// A `SpawnSpec` says what to run, in three choices:
//
// - The shell. With `kShellNone`, `program` is run directly with `args` as its arguments. A name that is not
//   a path is searched for: on POSIX, one without a `/` on the parent's `PATH`, whatever environment the
//   child gets, except as the next choice says; on Windows, one without `\`, `/` or `:` as `SearchPathW`
//   does, trying `.exe` when it has no extension, and then by `CreateProcessW` itself if that finds nothing.
//   With a shell, `program` and `args` are joined by single spaces, with no quoting, into one line that the
//   shell interprets. On POSIX the command is then `/bin/sh -c <line>` or `<customShell> -c <line>`. On
//   Windows it is `%ComSpec%`, or `cmd.exe` if that is unset, empty or does not fit in `MAX_PATH`
//   characters, given `/d /s /c "<line>"`, and a custom shell is given the same.
// - The working directory: the parent's, or `cwd`. Where the build defines `ECO_SPAWN_HAVE_ADDCHDIR_NP`,
//   POSIX sets it with `posix_spawn_file_actions_addchdir_np`. Otherwise the command is wrapped as
//   `/bin/sh -c 'cd "$0" && exec "$@"' <cwd> <command...>`, and a search for the command is then made by that
//   shell, which runs in the child's environment and so uses the child's `PATH`.
//   On POSIX a relative path to the program, such as `./tool`, starts from `cwd`. On Windows it is left to
//   `CreateProcessW`, which is documented to start from the parent's directory.
// - The environment: the parent's, the parent's with the pairs in `env` added or replacing entries of the
//   same name, or the pairs alone. Names are compared case-sensitively on POSIX and case-insensitively on
//   Windows. When a name occurs twice in `env`, the later pair wins.
//
// A `StdioMode`, passed separately, says how the child's standard input, output and error are connected.
//
// On POSIX a child should receive no descriptor of the parent's beyond its standard streams, so every pipe
// and file opened here is close-on-exec. One that the child needs is duplicated onto a standard stream with
// `posix_spawn_file_actions_adddup2`, and the duplicate stays open. On Linux `pipe2` creates a pipe
// close-on-exec in one step. Elsewhere it takes two, `pipe` and `fcntl`, and a child that another thread
// starts between them can inherit the pipe. On macOS `POSIX_SPAWN_CLOEXEC_DEFAULT` is set as well, to close
// every descriptor not named for the child, so there only a child started by other means than `spawnChild`
// can inherit it. A descriptor that other code opened without close-on-exec is still inherited on systems
// other than macOS.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_SPAWN_HPP
#define ECO_PLATFORM_SPAWN_HPP

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Elm::platform {

/// The `SpawnSpec::shellKind` that runs `program` directly, with no shell.
///
/// The `kShell*` and `kEnv*` constants are plain `int`s, so the compiler accepts any integer where one is
/// expected. Elm code passes the same numbers, so they must not be changed on one side only.
constexpr int kShellNone = 0;
/// The `SpawnSpec::shellKind` that runs the command line through the platform's default shell.
constexpr int kShellDefault = 1;
/// The `SpawnSpec::shellKind` that runs the command line through `SpawnSpec::customShell`, or through the
/// default shell if that is empty.
constexpr int kShellCustom = 2;

/// The `SpawnSpec::envMode` that gives the child the parent's environment and ignores `SpawnSpec::env`.
constexpr int kEnvInherit = 0;
/// The `SpawnSpec::envMode` that gives the child the parent's environment, with the pairs in
/// `SpawnSpec::env` added or replacing entries of the same name.
constexpr int kEnvMerge = 1;
/// The `SpawnSpec::envMode` that gives the child only the pairs in `SpawnSpec::env`.
constexpr int kEnvReplace = 2;

/// A description of a child process to start: what to run, where, and with what environment.
///
/// Nothing checks `shellKind` and `envMode`: an unknown `shellKind` acts as `kShellDefault`, and an unknown
/// `envMode` as `kEnvMerge`.
struct SpawnSpec {
    std::string program;
    std::vector<std::string> args;
    int shellKind = kShellDefault;
    /// Used only with `kShellCustom`. On POSIX, a name without a `/` is searched for as `program` is with
    /// `kShellNone`. On Windows it is not searched for on `PATH`, and no extension is added to it.
    std::string customShell;
    bool inheritCwd = true;
    std::string cwd; ///< Used only when `inheritCwd` is false. Do not leave it empty then: what that does varies.
    int envMode = kEnvInherit;
    std::vector<std::pair<std::string, std::string>> env;
    std::string outputPath; ///< Used only by `StdioMode::ToFile`.
    std::string inputPath;  ///< Used only by `StdioMode::ToFile`; empty means the null device.
    /// Windows only, ignored on POSIX: puts the child, before it runs, in a Job object that ends every process
    /// in it when the Job's last handle is closed. `killChild` then ends the whole Job, and `releaseChild`
    /// closes the handle. If the Job cannot be created or the child cannot be assigned to it, the child runs
    /// without one. If the Job's kill-on-close limit cannot be set, the Job is kept without it. None of these
    /// failures is reported in `SpawnedChild::err`, but `SpawnedChild::job` is null when the child has no Job.
    /// When false, `releaseChild` does not end the child, which can outlive the parent.
    bool killTreeOnRelease = false;
};

/// How the child's standard input, output and error (descriptors 0 to 2) are connected.
///
/// Where a mode gives the child a stream of the parent's, the parent may lack that stream. On macOS
/// `spawnChild` then returns an error. On Windows the stream is left unset in the child, as is one that cannot
/// be duplicated.
enum class StdioMode : uint8_t {
    Inherit,    ///< All three are the parent's.
    Pipes,      ///< Each is a pipe to the parent.
    Null,       ///< All three are the null device.
    RunPipes,   ///< Input is the null device; output and error are pipes.
    StdinPipe,  ///< Input is a pipe; output and error are the parent's.
    /// Input is the file `SpawnSpec::inputPath`, or the null device when that is empty. Output and error both
    /// go to the file `SpawnSpec::outputPath`, which is created or truncated. The parent opens the files, so
    /// relative paths start from its working directory, not from `SpawnSpec::cwd`.
    ToFile,
};

/// The result of `spawnChild`: whether a child was started, and the handles on it.
///
/// When `err` is non-zero no child exists, `pid` is -1, every descriptor is -1 and both handles are null.
///
/// The record is plain data and releases nothing by itself. Whoever holds it must close the descriptors, call
/// `releaseChild` and, on POSIX, reap the child with `pollChild` or `waitChild`. A copy refers to the same
/// child, descriptors and handles, so only one copy may be used to close them.
struct SpawnedChild {
    /// Zero on success, or an `errno` value for the failure. On Windows it is `ENOENT`, `EACCES`, `ENOMEM` or
    /// `ENOEXEC` for some system errors, and `EIO` for any other.
    int err = 0;
    int64_t pid = -1;
    // The parent's ends of the pipes, blocking, and -1 for a stream that is not a pipe. On POSIX they are
    // close-on-exec. On Windows they are C runtime descriptors over pipe handles that are not inheritable, and
    // one that could not be made is -1 too, with `err` still zero.
    int stdinFd = -1;     ///< Write end of the child's input pipe.
    int stdoutFd = -1;    ///< Read end of the child's output pipe.
    int stderrFd = -1;    ///< Read end of the child's error pipe.
    /// Windows: the process handle, closed by `releaseChild`. Null on POSIX. Once it is passed to
    /// `registerProcessHandle` the record no longer owns it, and must have it set to null before
    /// `releaseChild`.
    void* process = nullptr;
    /// Windows: the Job handle, closed by `releaseChild`. Null unless `SpawnSpec::killTreeOnRelease` put the
    /// child in a Job. Null on POSIX.
    void* job = nullptr;
};

/// Starts the child that `spec` describes, with its standard streams connected as `mode` says, and returns
/// the handles on it, or the error in `SpawnedChild::err`.
///
/// When `newSession` is true the child is put in a new session, or, where `POSIX_SPAWN_SETSID` is not
/// defined, in a new process group. On Windows it is put in a new process group. On POSIX the child starts
/// with an empty signal mask, and with the default action for `SIGPIPE`, `SIGINT`, `SIGTERM`, `SIGWINCH` and
/// every signal reserved with `eco_signal_reserve`. When an error is returned, every descriptor and handle
/// opened for the child has been closed.
///
/// A child that was started may still fail to run the program. A shell that cannot run it reports so by its
/// exit status, which is 127 when `/bin/sh` does not find it. The same holds for the `/bin/sh` that sets the
/// working directory on some POSIX builds. When that shell cannot enter `cwd` it exits with a non-zero status,
/// which need not be 127. With neither, on POSIX it is up to `posix_spawn` whether such a failure is returned in
/// `err` or seen as a child that exits. On Windows a failure of `CreateProcessW` is returned in `err`.
///
/// On POSIX this reads the process's environment without a lock, so no other thread may change the
/// environment during the call.
SpawnedChild spawnChild(const SpawnSpec& spec, StdioMode mode, bool newSession);

/// How a child ended.
///
/// Both flags are false when the outcome is unknown, except that on Windows a failure to read the exit code is not
/// detected, and looks like a normal exit with code 0.
struct ChildExit {
    bool exited = false;     ///< The child ended normally, with exit status `code`.
    int code = 0;
    /// POSIX: the child was ended by the signal `signal`. Windows: its exit code has the form `0xCxxxxxxx`, as
    /// an NTSTATUS error such as an access violation has, and `signal` holds that code, as a negative number.
    bool signaled = false;
    int signal = 0;
};

/// Resource usage reported for one reaped child, from the `struct rusage` that `wait4` fills in for it (not
/// `RUSAGE_CHILDREN`, which covers every child reaped so far).
struct ChildUsage {
    bool known = false;      ///< Whether the rest was filled in. Stays false on Windows.
    /// The peak resident set size (`ru_maxrss`), in KiB. On Linux at least, it can be higher than the child's
    /// own peak: it also reflects the peak the parent had reached when it started the child, and the peaks of
    /// descendants that the child has waited for.
    uint64_t peakRssKb = 0;
};

/// What `pollChild` found: the child is still running, it has ended, or the check failed.
enum class ChildState : uint8_t { Running, Ended, Error };

/// Checks, without blocking, whether `child` has ended, and on `Ended` writes how to `out`.
///
/// On POSIX `Ended` also means that the child has been reaped. Do not poll it again: its pid is free for
/// reuse, and the call returns `Error` unless another child of this process has the pid by then. On Windows
/// nothing is reaped, and a later call returns `Ended` again. `Error` is also returned for a record with no
/// child (no pid on POSIX, no process handle on Windows).
///
/// `usage` may be null. On POSIX it is written when `out` is. On Windows it is left as it was.
ChildState pollChild(SpawnedChild& child, ChildExit& out, ChildUsage* usage = nullptr);

/// Blocks until `child` ends, and returns how. On POSIX the child has then been reaped, as after `pollChild`.
///
/// For a record with no child, or on POSIX when the wait fails, both flags of the result are false. On Windows
/// a failed wait is not detected, and the result can then look like a normal exit, even one with code 0. `usage`
/// is treated as by `pollChild`.
ChildExit waitChild(SpawnedChild& child, ChildUsage* usage = nullptr);

/// Kills `child` without waiting for it or reaping it. A failure is not reported, and a record with no child is
/// ignored.
///
/// On POSIX it sends `SIGKILL` to the child alone, not to its process group. The child must not have been
/// reaped yet, or the signal may reach an unrelated process that has the same pid. On Windows it ends every
/// process in the child's Job, or the child alone if it has none. They end with exit code 1, which
/// `ChildExit` cannot tell from an ordinary exit.
void killChild(SpawnedChild& child);

/// Closes the process and Job handles on Windows and sets both to null. On POSIX it only sets them to null. It
/// does not close the pipe descriptors.
///
/// Closing the last handle of a Job that has the kill-on-close limit, as `SpawnSpec::killTreeOnRelease` asks
/// for, ends every process in the Job. Otherwise the child keeps running.
void releaseChild(SpawnedChild& child);

#if defined(_WIN32)
/// Removes the process handle registered for `pid` and returns it, or returns null if there is none. The caller
/// then owns the handle and must close it. May be called from any thread.
void* takeProcessHandle(int64_t pid);

/// Registers `process` as the handle for `pid`, for a later `takeProcessHandle`. May be called from any thread.
///
/// The registry takes over ownership, so the `SpawnedChild` the handle came from must give it up. A handle
/// never taken is never closed, and neither is one already registered for `pid`, which is replaced.
/// `spawnChild` does not register the children it starts.
void registerProcessHandle(int64_t pid, void* process);
#endif

} // namespace Elm::platform

#endif // ECO_PLATFORM_SPAWN_HPP
