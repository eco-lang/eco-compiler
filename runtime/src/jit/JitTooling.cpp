//===- JitTooling.cpp - eco-run's profiling and debugging switches --------===//
//
// The largest part of this file is `CodeMapListener`, which turns the symbols of a linked object into address ranges
// and gives the same ranges to the code map and to the perf map. The two are independent: an object that the full code
// map refuses is still written to the perf map.
//
// The files written here are the user's diagnostics, not the program's output, so a file-size limit that one of them
// reaches must not end the run. `XfszBlocked` is there for that reason.
//
//===----------------------------------------------------------------------===//

#include "JitTooling.h"

#include "EcoLazyEngine.h"   // eco::jit::absorbSpeculativeFatal
#include "EcoStubBlock.h"    // eco::jit::kStubObjectName
#include "JitCrashReport.h"  // eco::run::noteCrashReporterParked

#include "llvm/ExecutionEngine/Orc/Shared/ExecutorAddress.h"

#if defined(__linux__)
#include "JitDebugRegistration.h"

#include "llvm/ExecutionEngine/Orc/Debugging/PerfSupportPlugin.h"
#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderPerf.h"
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

namespace eco::run {
namespace {

/// The next code map key. It is shared by all listeners of the process, so that the destructor of one retires only its
/// own segments.
std::atomic<uint64_t> gNextKey{1};

/// The most bytes a code symbol without a size is taken to cover when another code symbol of its object starts above
/// it. It covers fewer if that symbol starts sooner.
constexpr uint64_t kUnsizedMaxBytes = 64;
/// The bytes a code symbol without a size is taken to cover when no code symbol of its object starts above it. It is
/// short because nothing then shows where the code ends.
constexpr uint64_t kUnsizedLastBytes = 16;

#if !defined(_WIN32)
/// A block on SIGXFSZ for the calling thread, held from construction until destruction, for use while a tooling file is
/// written.
///
/// A write past the process's file-size limit (`RLIMIT_FSIZE`) raises that signal, whose default action ends the
/// process. While it is blocked, the write only fails, with `EFBIG`. Other threads are not affected, so the program's
/// own writes keep whatever action the signal has.
///
/// The destructor restores the thread's earlier signal mask. If that mask lets SIGXFSZ through, it first discards one
/// that is pending, which would otherwise be delivered at that moment. It must run on the thread that made the object.
class XfszBlocked {
public:
    /// Blocks the signal on the calling thread.
    XfszBlocked() {
        sigemptyset(&xfsz_);
        sigaddset(&xfsz_, SIGXFSZ);
        pthread_sigmask(SIG_BLOCK, &xfsz_, &old_);
    }
    ~XfszBlocked() {
        if (!sigismember(&old_, SIGXFSZ)) {
            sigset_t pending;
            if (sigpending(&pending) == 0 && sigismember(&pending, SIGXFSZ)) {
#if defined(__APPLE__)
                int sig;
                sigwait(&xfsz_, &sig);
#else
                const timespec zero{0, 0};
                (void)sigtimedwait(&xfsz_, nullptr, &zero);
#endif
            }
        }
        pthread_sigmask(SIG_SETMASK, &old_, nullptr);
    }
    XfszBlocked(const XfszBlocked &) = delete;
    XfszBlocked &operator=(const XfszBlocked &) = delete;

private:
    sigset_t xfsz_, old_;
};
#endif

/// Returns whether the environment variable `name` is set to exactly `value`.
bool envIs(const char *name, const char *value) {
    const char *v = std::getenv(name);
    return v && std::strcmp(v, value) == 0;
}

/// Returns whether a tracer, such as a debugger, is attached to this process now: whether `TracerPid:` in
/// `/proc/self/status` is other than 0. Returns false if that cannot be read, and on platforms other than Linux.
///
/// It reads the file with plain system calls. `check-run-cache-env.py` counts the calls in this file that can read
/// files, so another way of reading would need that count checked.
bool tracedAtStart() {
#if defined(__linux__)
    const int fd = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[4096];
    size_t n = 0;
    for (;;) {
        const ssize_t r = ::read(fd, buf + n, sizeof buf - 1 - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        n += static_cast<size_t>(r);
        if (n == sizeof buf - 1)
            break;
    }
    ::close(fd);
    buf[n] = '\0';
    const char *line = std::strstr(buf, "\nTracerPid:");
    if (!line)
        return false;
    line += std::strlen("\nTracerPid:");
    while (*line == ' ' || *line == '\t')
        ++line;
    return *line >= '1' && *line <= '9';
#else
    return false;
#endif
}

#if defined(__linux__)
// The next three functions stand in for LLVM's jitdump writers, whose signature they have, so that a write made during
// one of these calls cannot end the process with SIGXFSZ.

/// Calls LLVM's function that starts the jitdump file, with SIGXFSZ blocked.
llvm::orc::shared::CWrapperFunctionBuffer jitdumpStart(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfStart(data, size);
}
/// Calls LLVM's function that writes jitdump records, with SIGXFSZ blocked.
llvm::orc::shared::CWrapperFunctionBuffer jitdumpRecords(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfImpl(data, size);
}
/// Calls LLVM's function that ends the jitdump file, with SIGXFSZ blocked.
llvm::orc::shared::CWrapperFunctionBuffer jitdumpEnd(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfEnd(data, size);
}

/// Creates the directory that is checked before LLVM's jitdump writer starts, and returns an error that names it if it
/// cannot be created or written. It is `.debug/jit` under `$JITDUMPDIR`, or under `$HOME` if that is unset or empty, or
/// under the current directory if both are.
///
/// LLVM's writer makes its own choice, which is the same if `JITDUMPDIR` is set and not empty, or if it is unset and
/// `HOME` is set and not empty.
llvm::Error checkJitdumpDirectory() {
    std::string base;
    if (const char *d = std::getenv("JITDUMPDIR"); d && *d)
        base = d;
    else if (const char *h = std::getenv("HOME"); h && *h)
        base = h;
    else
        base = ".";
    const std::string dir = base + "/.debug/jit";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!ec && ::access(dir.c_str(), W_OK | X_OK) != 0)
        ec = std::error_code(errno, std::generic_category());
    if (ec)
        return llvm::createStringError("ECO_RUN_JITDUMP: cannot write " + dir + ": " +
                                       ec.message() + " (set JITDUMPDIR)");
    return llvm::Error::success();
}
#endif

/// A listener that names JIT code for the crash report, through the code map, and optionally for perf, through the perf
/// map.
///
/// It names each code symbol that has a name, whatever the name looks like, so stubs, lazy entries and function bodies
/// are all included.
///
/// The destructor retires every segment the listener published and closes the perf map, which stays on disk. The
/// published ranges and names are never freed.
class CodeMapListener final : public eco::jit::JitObjectListener {
public:
    /// Creates a listener that has published nothing. With `perfMap` it also writes the perf map, which it opens at the
    /// first object that has named code.
    explicit CodeMapListener(bool perfMap) : perfMap_(perfMap) {}

    ~CodeMapListener() override {
        std::lock_guard<std::mutex> lock(mu_);
        for (uint64_t key : keys_)
            retireCodeSegment(key);
#if !defined(_WIN32)
        if (perfFd_ >= 0)
            ::close(perfFd_);
#endif
    }

    /// Publishes the object's named code symbols as one segment, and writes them to the perf map if that is on. An
    /// object without any, such as one that holds only data, is ignored.
    ///
    /// The stub block's ranges are marked `kJitCodeNoFrame`. Calls may overlap. The end of a symbol without a size is a
    /// guess, limited by `kUnsizedMaxBytes` and `kUnsizedLastBytes`.
    void objectLinked(const eco::jit::JitObject &object) override {
        std::vector<const eco::jit::JitSymbol *> code;
        for (const eco::jit::JitSymbol &s : object.symbols)
            if (s.code && !s.name.empty())
                code.push_back(&s);
        if (code.empty())
            return;
        std::stable_sort(code.begin(), code.end(),
                         [](const auto *a, const auto *b) { return a->address < b->address; });
        const bool noFrame = object.name == eco::jit::kStubObjectName;
        // Never freed: the crash handler may read them until the process ends.
        auto *ranges = new JitCodeRange[code.size()];
        for (size_t i = 0; i < code.size(); ++i) {
            const eco::jit::JitSymbol &s = *code[i];
            uint64_t end = s.address + s.size;
            if (s.size == 0) {
                end = s.address + kUnsizedLastBytes;
                for (size_t j = i + 1; j < code.size(); ++j)
                    if (code[j]->address > s.address) {
                        end = std::min(code[j]->address, s.address + kUnsizedMaxBytes);
                        break;
                    }
            }
            char *name = new char[s.name.size() + 1];
            std::memcpy(name, s.name.c_str(), s.name.size() + 1);
            ranges[i] = JitCodeRange{s.address, end, name, noFrame ? kJitCodeNoFrame : 0u};
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            const uint64_t key = gNextKey.fetch_add(1, std::memory_order_relaxed);
            if (publishCodeSegment(key, ranges, code.size())) {
                keys_.push_back(key);
            } else if (!fullWarned_) {
                fullWarned_ = true;
                std::fputs("eco-run: warning: crash report code map full\n", stderr);
            }
        }
        if (perfMap_)
            writePerfMap(ranges, code.size());
    }

private:
    /// Opens the file `path` for writing and empties it, creating it if there is none. Returns its descriptor, which
    /// the caller must close, or prints a warning and returns -1. On Windows it only returns -1.
    ///
    /// The name of a perf map can be predicted and `/tmp` is shared, so another user may have put something there
    /// first. A symbolic link is therefore not followed, and an existing file is used only if it is a regular file
    /// with one link that belongs to this user. Such a file can be left from an earlier process that had the same
    /// process id.
    static int openPerfMap(const std::string &path) {
#if !defined(_WIN32)
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) {
            std::fprintf(stderr, "eco-run: warning: cannot write %s: %s\n", path.c_str(),
                         std::strerror(errno));
            return -1;
        }
        struct stat st;
        const char *why = nullptr;
        if (::fstat(fd, &st) != 0)
            why = std::strerror(errno);
        else if (!S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || st.st_nlink != 1)
            why = "the existing file is not a regular file of this user's with one link";
        else if (::ftruncate(fd, 0) != 0)
            why = std::strerror(errno);
        if (why) {
            std::fprintf(stderr, "eco-run: warning: cannot write %s: %s\n", path.c_str(), why);
            ::close(fd);
            return -1;
        }
        return fd;
#else
        (void)path;
        return -1;
#endif
    }

    /// Appends a line `<start> <size> <name>` to the perf map, with both numbers in hexadecimal, for each of the
    /// `count` ranges at `ranges`. Opens the file if this is the first call.
    ///
    /// After a failure to open or write the file it prints a warning, and later calls do nothing. A failed write can
    /// leave part of the object's lines in the file. Calls may overlap. Does nothing on Windows.
    ///
    /// The file goes in `/tmp`, whatever `TMPDIR` says, because that is where perf looks for it. perf reads it after
    /// the process has ended, so nothing deletes it.
    void writePerfMap(const JitCodeRange *ranges, size_t count) {
#if !defined(_WIN32)
        std::lock_guard<std::mutex> lock(perfMu_);
        if (perfFailed_)
            return;
        if (perfFd_ < 0) {
            perfFd_ = openPerfMap("/tmp/perf-" + std::to_string(::getpid()) + ".map");
            if (perfFd_ < 0) {
                perfFailed_ = true;
                return;
            }
        }
        std::string text;
        char line[64];
        for (size_t i = 0; i < count; ++i) {
            std::snprintf(line, sizeof line, "%llx %llx ",
                          static_cast<unsigned long long>(ranges[i].start),
                          static_cast<unsigned long long>(ranges[i].end - ranges[i].start));
            text += line;
            text += ranges[i].name;
            text += '\n';
        }
        XfszBlocked blocked;
        const char *p = text.data();
        size_t left = text.size();
        while (left > 0) {
            const ssize_t w = ::write(perfFd_, p, left);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                perfFailed_ = true;
                std::fprintf(stderr, "eco-run: warning: cannot write the perf map: %s\n",
                             std::strerror(errno));
                return;
            }
            p += w;
            left -= static_cast<size_t>(w);
        }
#else
        (void)ranges;
        (void)count;
#endif
    }

    const bool perfMap_;
    std::mutex mu_;                ///< Guards `keys_` and `fullWarned_`, and is held while a segment is published.
    std::vector<uint64_t> keys_;   ///< The keys of the segments this listener published.
    bool fullWarned_ = false;      ///< The warning that the code map is full has been printed.
    std::mutex perfMu_;            ///< Guards the two members below, and keeps each object's lines together.
    int perfFd_ = -1;              ///< The open perf map, or -1.
    bool perfFailed_ = false;      ///< Opening or writing failed, so nothing more is written.
};

} // namespace

ToolingOptions ToolingOptions::fromEnvironment() {
    ToolingOptions t;
    t.perfMap = envIs("ECO_RUN_PERF_MAP", "1");
    t.jitdump = envIs("ECO_RUN_JITDUMP", "1");
    t.debuggerExplicit = envIs("ECO_RUN_DEBUGGER", "1");
    if (t.debuggerExplicit)
        t.debugger = true;
    else if (!envIs("ECO_RUN_DEBUGGER", "0") && !envIs("ECO_RUN_DEBUGGER", "1"))
        t.debugger = tracedAtStart();
    t.crashReport = !envIs("ECO_RUN_CRASH_REPORT", "0");
    return t;
}

std::unique_ptr<eco::jit::JitObjectListener> makeCodeMapListener(const ToolingOptions &options) {
    return std::make_unique<CodeMapListener>(options.perfMap);
}

std::vector<eco::jit::LinkPluginFactory> toolingLinkPlugins(const ToolingOptions &options) {
    std::vector<eco::jit::LinkPluginFactory> out;
#if defined(__linux__)
    if (options.jitdump)
        // The plugin gets the writers by address. `PerfSupportPlugin::Create` would take a JITDylib to find them in,
        // and JIT code could then resolve references against them.
        out.push_back([](llvm::orc::LLJIT &j, llvm::orc::ObjectLinkingLayer &)
                          -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
            using llvm::orc::ExecutorAddr;
            // Checked first, because the plugin has no way to report that its start failed: its constructor returns no
            // error, and the trouble would show only in later links, if at all.
            if (llvm::Error err = checkJitdumpDirectory())
                return std::move(err);
            auto &epc = j.getExecutionSession().getExecutorProcessControl();
            return std::make_shared<llvm::orc::PerfSupportPlugin>(
                epc, ExecutorAddr::fromPtr(&jitdumpStart), ExecutorAddr::fromPtr(&jitdumpEnd),
                ExecutorAddr::fromPtr(&jitdumpRecords),
                /*EmitDebugInfo=*/false, /*EmitUnwindInfo=*/true);
        });
    if (options.debugger)
        out.push_back([](llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)
                          -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
            return std::make_shared<GdbJitRegistrationPlugin>();
        });
#else
    (void)options;
#endif
    return out;
}

void parkSpeculativeFatal(const ToolingOptions &options, const char *reason) {
    // The mark is made by a callback, not before the call, because only `absorbSpeculativeFatal` knows whether the
    // thread will be stopped, and a mark cannot be taken back.
    eco::jit::absorbSpeculativeFatal(reason, options.crashReport ? &noteCrashReporterParked : nullptr);
}

} // namespace eco::run
