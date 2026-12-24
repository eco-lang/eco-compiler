#pragma once

// A test that crashes, hangs or changes process-wide state would spoil the tests after it if they all ran in
// one process. This header runs such tests in processes of their own, and reports what became of each.
//
// The process of a test is a child, started by the test binary, its parent. It is spawned with
// `Elm::platform::spawnChild` and not forked, so it begins without the parent's heap, collector threads or
// singletons. It does get the parent's environment and working directory.
//
// There are two ways to use it:
//
// - `runSpawnedChildren` runs a list of tests, several at once, each in a copy of this same binary, and prints
//   each result. Most of the header is in service of this.
// - `runCaptured` runs one program, which can be any, and returns its output and how it ended.
//
// A child of `runSpawnedChildren` is started as `<self> --isolated-child <result> <kind> <args…>`:
//
// - `<result>` is the path of a result file, which the parent creates full of zeros, with the size of a result
//   record that the caller chooses. The child maps the file shared, so what it stored there reaches the parent
//   even if it then crashes or exits early.
// - `<kind> <args…>` come from the caller, and say which test to run. The `main` of the binary must recognise
//   `--isolated-child` and act on them.
//
// The child's stdout and stderr go together to a second file, and its stdin is the null device. The parent polls
// its children, kills one that passes its time limit, and reads both files when a child has ended.
//
// `defaultVerdict` and `runChildBody`, the usual parent and child ends of this protocol, are templates over the
// type of the result record. It must be trivially copyable and have at least the members `bool completed`,
// `bool passed` and `char error[N]`.

#include "../runtime/src/platform/Spawn.hpp"
#include "TestSuite.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iterator>
#include <optional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace eco_test {

/// The first argument of a process started to run one test, which tells `main` not to run the whole suite.
constexpr const char* kChildFlag = "--isolated-child";
/// The largest number of children `runSpawnedChildren` has running at once.
constexpr size_t kMaxParallelChildren = 8;

/// Returns the path of the running executable, in UTF-8 on Windows. The result is empty if the system does not
/// give the path.
inline std::string selfExePath() {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    const int len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), out.data(), len, nullptr, nullptr);
    return out;
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return std::string();
    return std::filesystem::weakly_canonical(buf).string();
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : p.string();
#endif
}

/// Returns the process id of this process.
inline int currentPid() {
#if defined(_WIN32)
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(::getpid());
#endif
}

/// Returns the bytes of the file at `path`, or an empty string if it cannot be opened.
inline std::string readWholeFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Creates an empty directory under the system's temporary directory and returns its path. The caller removes it.
///
/// The name is made of the process id and a counter, so each call in a process gives another directory. One left
/// behind with the same name is deleted first. Errors are ignored: the directory may not exist, and if the system's
/// temporary directory cannot be found, the path is relative to the working directory.
inline std::filesystem::path makeRunDir() {
    static std::atomic<int> counter{0};
    std::error_code ec;
    auto dir = std::filesystem::temp_directory_path(ec) /
               ("eco-test-" + std::to_string(currentPid()) + "-" + std::to_string(counter++));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

/// Maps the first `size` bytes of the existing file at `path`, shared and writable, and returns their address, or
/// null on failure. What is stored there goes to the file even if the process then crashes.
///
/// The file should already have at least `size` bytes. The mapping is never undone, so the pointer is valid until
/// the process ends.
inline void* mapResultFile(const std::string& path, size_t size) {
#if defined(_WIN32)
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0);
    std::wstring wpath(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), wpath.data(), wlen);
    HANDLE f = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(size), nullptr);
    CloseHandle(f);
    if (!m) return nullptr;
    return MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, size);
#else
    int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return nullptr;
    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    return p == MAP_FAILED ? nullptr : p;
#endif
}

/// Prepares a child process to run a test: on POSIX it ignores `SIGPIPE`, so that a write to a closed pipe fails
/// with `EPIPE` instead of killing the child. On Windows it does nothing.
inline void childProcessSetup() {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

/// How a child of `runSpawnedChildren` ended, and what it left behind.
///
/// Look at `timedOut` and `interrupted` before `exit`. After a kill, `exit` normally describes that death, which on
/// Windows looks like an ordinary exit with code 1. If `Elm::platform::pollChild` failed for the child, neither flag
/// of `exit` is set.
struct ChildOutcome {
    bool timedOut = false;           ///< The parent killed it at its time limit.
    /// A `SIGINT` stopped the run before the parent had found that the child had ended.
    bool interrupted = false;
    /// The child could not be started. `runSpawnedChildren` reports that itself, and never passes such an outcome
    /// to its `finish`.
    bool spawnFailed = false;
    std::string spawnError;
    Elm::platform::ChildExit exit;
    std::string output;              ///< Its stdout and stderr, in the order written.
    std::vector<char> result;        ///< The bytes of its result file.
};

/// Whether a test passed, and what to print about it.
struct ChildVerdict {
    bool passed = false;
    std::string error;               ///< Printed only when the test failed.
    std::string output;              ///< Printed under the test's name, whether or not it passed.
    /// Printed after `OK`, such as `XFAIL: <reason> -- <error>`. A pass with a note is counted as an expected
    /// failure. Ignored when the test failed.
    std::string note;
};

/// The counts of one `runSpawnedChildren` call, and the names of the tests that failed.
struct SpawnedRunSummary {
    size_t passCount = 0;
    size_t failCount = 0;
    size_t xfailCount = 0;           ///< How many of `passCount` had a `ChildVerdict::note`.
    std::vector<std::string> failedTests;
};

/// Returns text for `sig`, the `signal` of a `ChildExit`: on POSIX the signal's name or number, on Windows the
/// exception code in hexadecimal.
inline std::string signalDescription(int sig) {
#if defined(_WIN32)
    char buf[64];
    std::snprintf(buf, sizeof(buf), "exception 0x%08X", static_cast<unsigned>(sig));
    return buf;
#else
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (Segmentation fault)";
        case SIGABRT: return "SIGABRT (Aborted)";
        case SIGFPE:  return "SIGFPE (Floating point exception)";
        case SIGBUS:  return "SIGBUS (Bus error)";
        case SIGILL:  return "SIGILL (Illegal instruction)";
        case SIGKILL: return "SIGKILL (Killed)";
        case SIGTERM: return "SIGTERM (Terminated)";
        default:      return "Signal " + std::to_string(sig);
    }
#endif
}

/// Returns whether result lines show how long each child ran, as in `- FooTest [3.42 s]`. That is asked for by
/// setting the environment variable `ECO_TEST_TIMES` to anything but `0` or an empty string. The variable is read
/// once, at the first call.
inline bool showChildTimes() {
    static const bool on = [] {
        const char* env = std::getenv("ECO_TEST_TIMES");
        return env && *env && std::string(env) != "0";
    }();
    return on;
}

/// Prints the result of the test `name` to stdout: its name, then `output`, then `OK` with any `note`, or `FAILED`
/// with `error`.
///
/// `seconds` is the time the test took, printed if `showChildTimes` says so. A negative value means that it is not
/// known. If the write to stdout fails, this says so on stderr and clears the error, so that later results are
/// still attempted.
inline void printChildResult(const std::string& name, const std::string& output, bool passed,
                             const std::string& error, const std::string& note = std::string(),
                             double seconds = -1) {
    namespace Color = Testing::Color;
    std::ostringstream oss;
    oss << "- " << Color::bold() << name << Color::reset();
    if (seconds >= 0 && showChildTimes()) oss << " [" << std::fixed << std::setprecision(2) << seconds << " s]";
    oss << "\n";
    if (!output.empty()) {
        oss << Color::dim() << output << Color::reset();
        if (output.back() != '\n') oss << "\n";
    }
    if (passed) {
        oss << Color::bold() << Color::green() << "OK" << Color::reset();
        if (!note.empty()) oss << " (" << note << ")";
        oss << "\n";
    } else {
        oss << Color::bold() << Color::red() << "FAILED" << Color::reset() << ": " << Color::red() << error
            << Color::reset() << "\n";
    }
    std::cout << oss.str() << std::flush;
    if (!std::cout) {
        // Until its error state is cleared, the stream silently drops everything written to it, which would lose the
        // later results and the summary. The non-blocking flag is printed because it is a likely cause: a write to a
        // full non-blocking pipe fails with EAGAIN.
        const int err = errno;
#if defined(_WIN32)
        const char* nonBlocking = "n/a";
#else
        const int fl = ::fcntl(1, F_GETFL);
        const char* nonBlocking = fl < 0 ? "unknown" : (fl & O_NONBLOCK) ? "yes" : "no";
#endif
        std::fprintf(stderr,
                     "[test runner] writing the result of %s to stdout failed (errno %d, %s; fd 1 O_NONBLOCK %s)\n",
                     name.c_str(), err, std::strerror(err), nonBlocking);
        std::cout.clear();
    }
}

/// Whether `SIGINT` (Ctrl+C) has arrived during the current `runSpawnedChildren` call, which clears it at its start.
inline volatile std::sig_atomic_t g_childRunInterrupted = 0;
/// Handles `SIGINT` during `runSpawnedChildren` by setting `g_childRunInterrupted`.
inline void childRunSigint(int) { g_childRunInterrupted = 1; }

/// What one child of `runSpawnedChildren` is to run, and for how long.
struct ChildJob {
    std::vector<std::string> args;                                   ///< `<kind> <args…>` of the command line.
    std::vector<std::pair<std::string, std::string>> env;            ///< Added to the parent's, replacing equal names.
    /// Counted from the start of the child. Zero does not mean no limit: with zero or less, a child still running at
    /// the first check is killed.
    int timeoutSeconds = 60;
};

/// Runs one child of this binary for each entry of `names`, up to `kMaxParallelChildren` at once, prints each result
/// as its child ends, and returns the counts. Blocks until all of them have ended.
///
/// `resultSize` is the size in bytes of the result record. `makeJob` is given an index into `names` and says what
/// that child runs. It is called just before the child is started, in index order. `finish` is given the same index
/// and the outcome, and decides whether the test passed. It is called as children are found to have ended, which
/// need not be index order. Both are called on the calling thread, and neither may throw: children would be left
/// running and the `SIGINT` handler left in place.
///
/// A test whose child cannot be started fails without a call to `finish`. On Ctrl+C the children not yet found to
/// have ended are killed and passed to `finish` with `ChildOutcome::interrupted` set, and the tests not yet started
/// are reported as failed. The call then returns normally, so a caller with more tests to run goes on to them.
///
/// Only one call may be active at a time, because the `SIGINT` handler and its flag belong to the process. The
/// handler that was there before is put back at the end.
///
/// A kill reaches only the child itself on POSIX, and normally the processes it started too on Windows, where a
/// child is normally also killed when the parent dies.
inline SpawnedRunSummary runSpawnedChildren(
    const std::vector<std::string>& names, size_t resultSize,
    const std::function<ChildJob(size_t)>& makeJob,
    const std::function<ChildVerdict(size_t, const ChildOutcome&)>& finish) {
    SpawnedRunSummary summary;
    const size_t n = names.size();
    if (n == 0) return summary;

    const std::string self = selfExePath();
    const std::filesystem::path dir = makeRunDir();

    struct Running {
        size_t index;
        Elm::platform::SpawnedChild child;
        std::chrono::steady_clock::time_point start;
        int timeoutSeconds;
        std::string resultPath, outputPath;
    };
    std::vector<Running> running;

    auto report = [&](size_t idx, const ChildVerdict& v, double seconds = -1) {
        printChildResult(names[idx], v.output, v.passed, v.error, v.note, seconds);
        if (v.passed) {
            summary.passCount++;
            if (!v.note.empty()) summary.xfailCount++;
        } else {
            summary.failCount++;
            summary.failedTests.push_back(names[idx]);
        }
    };
    auto collect = [&](Running& r, ChildOutcome& o) {
        o.output = readWholeFile(r.outputPath);
        std::string res = readWholeFile(r.resultPath);
        o.result.assign(res.begin(), res.end());
        o.result.resize(resultSize, 0);
        Elm::platform::releaseChild(r.child);
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - r.start).count();
        report(r.index, finish(r.index, o), seconds);
        std::error_code ec;
        std::filesystem::remove(r.resultPath, ec);
        std::filesystem::remove(r.outputPath, ec);
    };

    g_childRunInterrupted = 0;
    auto oldSigint = std::signal(SIGINT, childRunSigint);

    size_t next = 0;
    while ((next < n || !running.empty()) && !g_childRunInterrupted) {
        while (running.size() < kMaxParallelChildren && next < n && !g_childRunInterrupted) {
            const size_t idx = next++;
            ChildJob job = makeJob(idx);
            Running r;
            r.index = idx;
            r.timeoutSeconds = job.timeoutSeconds;
            r.resultPath = (dir / (std::to_string(idx) + ".res")).string();
            r.outputPath = (dir / (std::to_string(idx) + ".out")).string();
            {
                std::ofstream res(r.resultPath, std::ios::binary | std::ios::trunc);
                std::vector<char> zeros(resultSize, 0);
                res.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
            }
            Elm::platform::SpawnSpec spec;
            spec.program = self;
            spec.shellKind = Elm::platform::kShellNone;
            spec.args = {kChildFlag, r.resultPath};
            spec.args.insert(spec.args.end(), job.args.begin(), job.args.end());
            spec.envMode = job.env.empty() ? Elm::platform::kEnvInherit : Elm::platform::kEnvMerge;
            spec.env = job.env;
            spec.outputPath = r.outputPath;
            spec.killTreeOnRelease = true;
            std::cout.flush();
            std::fflush(nullptr);
            r.child = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::ToFile, /*newSession=*/false);
            if (r.child.err != 0) {
                ChildOutcome o;
                o.spawnFailed = true;
                o.spawnError = std::strerror(r.child.err);
                ChildVerdict v;
                v.error = "Spawn failed: " + o.spawnError;
                report(idx, v);
                continue;
            }
            r.start = std::chrono::steady_clock::now();
            running.push_back(std::move(r));
        }

        bool progressed = false;
        for (size_t i = 0; i < running.size();) {
            ChildOutcome o;
            const auto st = Elm::platform::pollChild(running[i].child, o.exit);
            if (st == Elm::platform::ChildState::Running) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - running[i].start).count();
                if (elapsed < running[i].timeoutSeconds) {
                    ++i;
                    continue;
                }
                Elm::platform::killChild(running[i].child);
                o.exit = Elm::platform::waitChild(running[i].child);
                o.timedOut = true;
            }
            collect(running[i], o);
            running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
            progressed = true;
        }
        if (!progressed) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (g_childRunInterrupted) {
        for (auto& r : running) {
            Elm::platform::killChild(r.child);
            ChildOutcome o;
            o.exit = Elm::platform::waitChild(r.child);
            o.interrupted = true;
            collect(r, o);
        }
        for (; next < n; ++next) {
            ChildVerdict v;
            v.error = "Test interrupted by user";
            report(next, v);
        }
    }
    std::signal(SIGINT, oldSigint);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    return summary;
}

/// Returns a copy of the result record the child left in `o`. `Record` must be trivially copyable, and the type the
/// child wrote. Where `o.result` is too short, the rest of the record keeps its initial value.
template <class Record>
Record resultRecord(const ChildOutcome& o) {
    Record rec{};
    std::memcpy(static_cast<void*>(&rec), o.result.data(), std::min(sizeof(Record), o.result.size()));
    return rec;
}

/// Returns the usual verdict on `o`: the test passed if its `Record` says `completed` and `passed`.
///
/// It failed if the child was interrupted, timed out or crashed, whatever the record says, or if the record is not
/// `completed`, as when the child exits in the middle of the test. Once a record is `completed`, the child's exit
/// code is ignored. `timeoutSeconds` is used only in the message for a timeout. The verdict carries the child's
/// output and no note.
template <class Record>
ChildVerdict defaultVerdict(const ChildOutcome& o, int timeoutSeconds) {
    ChildVerdict v;
    v.output = o.output;
    if (o.interrupted) {
        v.error = "Test interrupted by user";
    } else if (o.timedOut) {
        v.error = "Test timed out after " + std::to_string(timeoutSeconds) + " seconds";
    } else if (o.exit.signaled) {
        v.error = "Test crashed: " + signalDescription(o.exit.signal);
    } else {
        const Record rec = resultRecord<Record>(o);
        if (!rec.completed) {
            v.error = "Test exited unexpectedly (exit code " + std::to_string(o.exit.code) + ")";
        } else {
            v.passed = rec.passed;
            if (!rec.passed) v.error = std::string(rec.error, strnlen(rec.error, sizeof(rec.error)));
        }
    }
    return v;
}

/// Runs the test `body` in a child process, records in the result file at `resultPath` whether it passed, and
/// returns the exit status for the child: 0 for a pass, 1 for a failure, and 2 if the file cannot be mapped, in
/// which case `body` is not run.
///
/// The test fails if `body` throws, and the message of a `std::exception` is recorded, cut to fit the record. If
/// `body` ends the process, the record is not marked `completed`. Call this once in a process, on a file of zeros.
template <class Record>
int runChildBody(const std::string& resultPath, const std::function<void()>& body) {
    childProcessSetup();
    auto* rec = static_cast<Record*>(mapResultFile(resultPath, sizeof(Record)));
    if (!rec) {
        std::cerr << "isolated child: cannot map result file " << resultPath << std::endl;
        return 2;
    }
    try {
        body();
        rec->passed = true;
        rec->completed = true;
    } catch (const std::exception& e) {
        rec->passed = false;
        rec->completed = true;
        std::strncpy(rec->error, e.what(), sizeof(rec->error) - 1);
        rec->error[sizeof(rec->error) - 1] = '\0';
    } catch (...) {
        rec->passed = false;
        rec->completed = true;
        std::strncpy(rec->error, "Unknown exception", sizeof(rec->error) - 1);
    }
    std::cout.flush();
    std::fflush(nullptr);
    return rec->passed ? 0 : 1;
}

/// What `runCaptured` returns: how a program ended, and what it printed.
struct CapturedRun {
    /// The program's exit code, or 128 plus `termSignal` if a signal ended it. It is 127 if the program could not be
    /// started, and -1 if none was given. On POSIX it is also 0, as for a success, if waiting for the program
    /// failed.
    int exitCode = -1;
    int termSignal = 0;              ///< The `signal` of the program's `ChildExit`, or 0 if that is not `signaled`.
    bool timedOut = false;           ///< The program was killed at the time limit.
    /// The peak resident set as `Elm::platform::ChildUsage` gives it, so on Linux it can be higher than the program's
    /// own peak. It is -1 when not known, which is always so on Windows.
    long maxRssKiB = -1;
    std::string output;              ///< Its stdout and stderr together, or why no program was started.
};

/// Runs the program `argv[0]` with the rest of `argv` as its arguments, waits for it to end, and returns its output
/// and how it ended.
///
/// The program is found as `Elm::platform::spawnChild` finds one without a shell. `extraEnv` holds `KEY=VALUE`
/// strings, added to this process's environment. A string with no `=` is ignored. An empty `cwd` means this
/// process's working directory. `stdinText` is what the program reads from its stdin, which is the null device when
/// there is none.
///
/// A program still running after `timeoutSeconds` is killed. On POSIX the processes it started are not. With zero or
/// less there is no limit.
inline CapturedRun runCaptured(const std::vector<std::string>& argv,
                               const std::vector<std::string>& extraEnv,
                               const std::string& cwd,
                               const std::optional<std::string>& stdinText = std::nullopt,
                               int timeoutSeconds = 0) {
    CapturedRun r;
    if (argv.empty()) {
        r.output = "no program";
        return r;
    }
    const std::filesystem::path dir = makeRunDir();
    Elm::platform::SpawnSpec spec;
    spec.program = argv[0];
    spec.args.assign(argv.begin() + 1, argv.end());
    spec.shellKind = Elm::platform::kShellNone;
    for (const auto& kv : extraEnv) {
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) spec.env.push_back({kv.substr(0, eq), kv.substr(eq + 1)});
    }
    spec.envMode = spec.env.empty() ? Elm::platform::kEnvInherit : Elm::platform::kEnvMerge;
    spec.inheritCwd = cwd.empty();
    spec.cwd = cwd;
    spec.outputPath = (dir / "out").string();
    if (stdinText.has_value()) {
        spec.inputPath = (dir / "in").string();
        std::ofstream in(spec.inputPath, std::ios::binary);
        in << *stdinText;
    }
    spec.killTreeOnRelease = true;
    Elm::platform::SpawnedChild child =
        Elm::platform::spawnChild(spec, Elm::platform::StdioMode::ToFile, /*newSession=*/false);
    if (child.err != 0) {
        r.exitCode = 127;
        r.output = "spawn(" + argv[0] + ") failed: " + std::strerror(child.err) + "\n";
    } else {
        Elm::platform::ChildExit e;
        Elm::platform::ChildUsage usage;
        if (timeoutSeconds <= 0) {
            e = Elm::platform::waitChild(child, &usage);
        } else {
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
            for (;;) {
                const Elm::platform::ChildState st = Elm::platform::pollChild(child, e, &usage);
                if (st == Elm::platform::ChildState::Ended) break;
                if (st == Elm::platform::ChildState::Error) {
                    e = Elm::platform::waitChild(child, &usage);
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    Elm::platform::killChild(child);
                    e = Elm::platform::waitChild(child, &usage);
                    r.timedOut = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        r.maxRssKiB = usage.known ? static_cast<long>(usage.peakRssKb) : -1;
        Elm::platform::releaseChild(child);
        if (e.signaled) {
            r.termSignal = e.signal;
            r.exitCode = 128 + e.signal;
        } else {
            r.exitCode = e.code;
        }
        r.output = readWholeFile(spec.outputPath);
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    return r;
}

} // namespace eco_test
