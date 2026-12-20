//===- JitTooling.cpp - eco-run's profiling and debugging switches --------===//
//
// The code-map listener (and the perf map it writes) and the JITLink plugins
// of plans/eco-run-jit-15-tooling-and-release.md, D1-D5. The listener is fed
// by the engine's linker-neutral object events (05's JitObjectListener, which
// 11 implements on JITLink): the stub block once, the data unit, then each
// unit when it links, before any slot points into it (M33f), and each tier-1
// object before its slots are redirected (HEAP_105). Every named code symbol
// is taken, whatever its prefix. Links are
// serialised, so calls never overlap; the mutexes keep the map and the file
// correct for any host.
//
//===----------------------------------------------------------------------===//

#include "JitTooling.h"

#include "EcoLazyEngine.h"   // eco::jit::absorbSpeculativeFatal, currentLoweringReason (06)
#include "EcoStubBlock.h"    // eco::jit::kStubObjectName (05)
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

// The next code-map key, shared by every listener of the process.
std::atomic<uint64_t> gNextKey{1};

// The end given to a code symbol without a size: the next code symbol of the
// same object, but at most this far (D2).
constexpr uint64_t kUnsizedMaxBytes = 64;
// The end of the last unsized code symbol of an object: a stub is 8 bytes and
// a lazy entry 16 on x86-64, 16 each on arm64 (05 Design 7).
constexpr uint64_t kUnsizedLastBytes = 16;

#if !defined(_WIN32)
/**
 * Blocks SIGXFSZ on the calling thread while a tooling file is written. Under
 * RLIMIT_FSIZE a write past the limit then fails with EFBIG instead of ending
 * the run: the perf map and the jitdump file are the user's diagnostics, not
 * the program's output, and the guest's own writes keep the default action
 * (as the object cache's writes, JITC_003). The SIGXFSZ such a write raised
 * is taken before the mask is restored.
 */
class XfszBlocked {
public:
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

// True when `name` is set to exactly `value`.
bool envIs(const char *name, const char *value) {
    const char *v = std::getenv(name);
    return v && std::strcmp(v, value) == 0;
}

// True when a tracer (a debugger) is attached to this process: the
// `TracerPid:` line of /proc/self/status is not 0. Read with open/read, not
// a stdio stream (13's environment check counts those). Linux only.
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
// LLVM's three jitdump writers, each run with SIGXFSZ blocked (XfszBlocked).
// The plugin is given these addresses; they have the writers' signature.
llvm::orc::shared::CWrapperFunctionBuffer jitdumpStart(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfStart(data, size);
}
llvm::orc::shared::CWrapperFunctionBuffer jitdumpRecords(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfImpl(data, size);
}
llvm::orc::shared::CWrapperFunctionBuffer jitdumpEnd(const char *data, size_t size) {
    XfszBlocked blocked;
    return llvm_orc_registerJITLoaderPerfEnd(data, size);
}

// The directory LLVM's jitdump writer creates its files under:
// $JITDUMPDIR/.debug/jit, else $HOME/.debug/jit, else ./.debug/jit. Created
// here, so a path that cannot be written is an error naming it.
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

/**
 * Keeps the code map (JitCodeMap.h) and, on request, the perf map.
 */
class CodeMapListener final : public eco::jit::JitObjectListener {
public:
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

    void objectLinked(const eco::jit::JitObject &object) override {
        std::vector<const eco::jit::JitSymbol *> code;
        for (const eco::jit::JitSymbol &s : object.symbols)
            if (s.code && !s.name.empty())
                code.push_back(&s);
        if (code.empty())
            return;   // the data unit, or an object without named code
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
            // Keys are unique in the process, so that one listener's destructor retires only its
            // own segments (review round 2026-12-17, R8).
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
    // Opens /tmp/perf-<pid>.map for writing, empty, or returns -1 with a
    // warning. /tmp is shared and the pid is predictable, so a name planted
    // there is never followed or written through (review round 2026-12-17,
    // R6): no symlink (O_NOFOLLOW), and an existing file must be a regular file
    // of this user's with one link. One left by an earlier process of the same
    // user with this pid is emptied, as perf expects.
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

    // Appends one "start size name" line per range to /tmp/perf-<pid>.map
    // (D3), opened at the first object. perf looks only in /tmp and reads the
    // file after the process ended, so it is never deleted.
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
        // One object's lines in one write where the kernel takes it whole.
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
    std::mutex mu_;
    std::vector<uint64_t> keys_;
    bool fullWarned_ = false;
    std::mutex perfMu_;
    int perfFd_ = -1;
    bool perfFailed_ = false;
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
        t.debugger = tracedAtStart();   // unset, or any other value: automatic (D5, U12)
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
        // D4: jitdump records per link graph. The plugin is given the three
        // process-side writers by address, so no JITDylib holds them and JIT
        // code can never resolve against them (CGEN_102). It honours
        // JITDUMPDIR.
        out.push_back([](llvm::orc::LLJIT &j, llvm::orc::ObjectLinkingLayer &)
                          -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
            using llvm::orc::ExecutorAddr;
            // LLVM's plugin ignores a failed start, and every later link then fails with
            // "PerfState not initialized"; refuse at start-up instead (D4: the user asked for it).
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
    // The slot is marked only where 06 really parks the thread: a speculative job's fatal error
    // before the backend stage is not absorbed (06 review S1), and the run then ends as for a
    // demand job.
    eco::jit::absorbSpeculativeFatal(reason, options.crashReport ? &noteCrashReporterParked : nullptr);
}

} // namespace eco::run
