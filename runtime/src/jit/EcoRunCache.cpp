//===- EcoRunCache.cpp - eco-run's per-unit object cache ------------------===//
//
// See EcoRunCache.h and plans/eco-run-jit-13-warm-start-cache.md.
//
// THE WRITER'S RULE. The writer thread, the prefetch thread and the eviction
// they run touch only their own heap state (a WriterState, never freed), the
// buffers they own, POSIX calls, llvm::BLAKE3 (no static state) and snprintf
// into local buffers. No llvm::errs(), no LoweringStats, no LLVM file-system
// helpers (some keep static state), no object with static storage: static
// destructors run while these threads still run during the process's exit.
//
// THE DIRECTORY RULE. <D> is opened once, by `Cache::open`, and checked
// through that descriptor; every later file operation (lookup, store, touch,
// record, eviction, prefetch) is relative to it (`openat`, `renameat`,
// `unlinkat`, ...), never to a path. Paths inside WriterState are relative to
// <D>. Every name opened for reading is opened with O_NONBLOCK, so a FIFO or
// a device at an entry's name never blocks a thread.
//
//===----------------------------------------------------------------------===//

#include "EcoRunCache.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif
#endif

extern char **environ;

namespace eco::run::cache {

using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::Digest;
using eco::jit::LowerReason;
using eco::jit::UnitCacheKey;

namespace {

constexpr char kMagic[8] = {'E', 'C', 'O', 'R', 'U', 'N', 'O', '1'};
constexpr uint64_t kQueueBoundBytes = 256ull << 20;         // Design 7, Bounds
constexpr uint64_t kRecordMaxBytes = 64ull << 20;           // a last-run record
constexpr int64_t kTouchAfterSeconds = 24 * 3600;           // refresh an entry's mtime at most daily
constexpr int64_t kTmpMaxAgeSeconds = 3600;                 // stale temporary files
constexpr int64_t kRecordMaxAgeSeconds = 30 * 24 * 3600;    // stale last-run records
constexpr int64_t kOtherBuildAgeSeconds = 600;              // trees of other eco-run binaries
constexpr unsigned kOtherBuildUnlinksPerRun = 5000;
constexpr unsigned kScanMaxEntries = 200000;
constexpr int64_t kScanMaxMillis = 2000;
constexpr int64_t kPrefetchMaxMillis = 2000;

Digest blake3(llvm::ArrayRef<uint8_t> bytes) { return llvm::BLAKE3::hash(bytes); }

Digest blake3(llvm::StringRef s) {
    return blake3(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(s.data()), s.size()));
}

int64_t steadyMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The spelling of a kind in the entry key's `kind=` line, the report and the
// last-run record. No default: a new kind must be named here.
const char *kindName(CachedKind k) {
    switch (k) {
    case CachedKind::CodeUnit: return "code";
    case CachedKind::DataUnit: return "data";
    case CachedKind::HotUnit: return "hot";
    }
    return "code";
}

// The kind `kindName` spells as `name`; false for any other text.
bool kindFromName(llvm::StringRef name, CachedKind &out) {
    for (CachedKind k : {CachedKind::CodeUnit, CachedKind::DataUnit, CachedKind::HotUnit})
        if (name == kindName(k)) {
            out = k;
            return true;
        }
    return false;
}

const char *whyName(LowerReason why) {
    switch (why) {
    case LowerReason::Start: return "start";
    case LowerReason::Eager: return "eager";
    case LowerReason::Demand: return "demand";
    case LowerReason::Speculative: return "speculative";
    case LowerReason::TierUp: return "tier";
    }
    return "-";
}

bool isLowerHex(llvm::StringRef s) {
    return !s.empty() && s.find_first_not_of("0123456789abcdef") == llvm::StringRef::npos;
}

// ^[0-9a-f]{64}<suffix>$
bool isKeyName(llvm::StringRef name, llvm::StringRef suffix) {
    return name.consume_back(suffix) && name.size() == 64 && isLowerHex(name);
}

// ^[0-9]+-[0-9a-f]{16}\.tmp$
bool isTmpName(llvm::StringRef name) {
    if (!name.consume_back(".tmp"))
        return false;
    auto [pid, rnd] = name.split('-');
    return !pid.empty() && pid.find_first_not_of("0123456789") == llvm::StringRef::npos &&
           rnd.size() == 16 && isLowerHex(rnd);
}

// ^[0-9a-f]{16,64}$
bool isBuildIdName(llvm::StringRef name) {
    return name.size() >= 16 && name.size() <= 64 && isLowerHex(name);
}

// ^[0-9a-f]{2}$
bool isShardName(llvm::StringRef name) { return name.size() == 2 && isLowerHex(name); }

bool digestFromHex(llvm::StringRef hex, Digest &out) {
    if (hex.size() != 64 || !isLowerHex(hex))
        return false;
    for (size_t k = 0; k < 32; ++k) {
        unsigned v;
        if (hex.substr(2 * k, 2).getAsInteger(16, v))
            return false;
        out[k] = (uint8_t)v;
    }
    return true;
}

} // namespace

// ========== Pure helpers ==========

std::string toHex(const Digest &d) {
    static const char hx[] = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (uint8_t c : d) {
        s += hx[c >> 4];
        s += hx[c & 15];
    }
    return s;
}

std::string EngineKey::hex() const { return toHex(digest); }

EnvClass classifyEnv(llvm::StringRef name) {
#define ECO_RUN_CACHE_ENV_RUN_ONLY_PREFIX(p)                                                       \
    if (name.starts_with(p))                                                                       \
        return EnvClass::RunOnly;
#define ECO_RUN_CACHE_ENV_RUN_ONLY(n)                                                              \
    if (name == n)                                                                                 \
        return EnvClass::RunOnly;
#define ECO_RUN_CACHE_ENV_RUN_ONLY_AUDITED(n, reason)                                              \
    if (name == n)                                                                                 \
        return EnvClass::RunOnly;
#define ECO_RUN_CACHE_ENV_BYPASS(n)                                                                \
    if (name == n)                                                                                 \
        return EnvClass::Bypass;
#define ECO_RUN_CACHE_ENV_KEYED(n, reason)                                                         \
    if (name == n)                                                                                 \
        return EnvClass::Keyed;
#include "EcoRunCacheEnv.def"
#undef ECO_RUN_CACHE_ENV_RUN_ONLY_PREFIX
#undef ECO_RUN_CACHE_ENV_RUN_ONLY
#undef ECO_RUN_CACHE_ENV_RUN_ONLY_AUDITED
#undef ECO_RUN_CACHE_ENV_BYPASS
#undef ECO_RUN_CACHE_ENV_KEYED
    return EnvClass::Keyed;
}

std::string escapeKeyValue(llvm::StringRef value) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c < 0x20 || c >= 0x7f) {
            out += "\\x";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += (char)c;
        }
    }
    return out;
}

bool privateOk(unsigned owner, unsigned mode, unsigned euid) {
    return owner == euid && (mode & 022) == 0;
}

bool isNetworkFileSystem(long fType) {
    switch ((unsigned long)(uint32_t)fType) {
    case 0x6969UL:       // NFS
    case 0x517bUL:       // SMB
    case 0xff534d42UL:   // CIFS
    case 0xfe534d42UL:   // SMB2
    case 0x5346414fUL:   // AFS
    case 0x73757245UL:   // Coda
    case 0x01021997UL:   // 9P
    case 0x65735546UL:   // FUSE
    case 0x00c36400UL:   // Ceph
    case 0x0bd00bd0UL:   // Lustre
    case 0x47504653UL:   // GPFS
        return true;
    default:
        return false;
    }
}

KeyedEnvironment keyedEnvironment(const std::vector<std::string> &environment) {
    // The ECO_* variables, sorted by name; the first occurrence of a name wins
    // (as getenv).
    std::map<std::string, std::string> vars;
    for (const std::string &kv : environment) {
        llvm::StringRef s(kv);
        if (!s.starts_with("ECO_"))
            continue;
        auto [name, value] = s.split('=');
        if (name.size() == s.size())
            continue;   // no '='
        vars.emplace(name.str(), value.str());
    }
    KeyedEnvironment out;
    for (const auto &[name, value] : vars) {
        switch (classifyEnv(name)) {
        case EnvClass::RunOnly:
            break;
        case EnvClass::Bypass:
            out.bypass = name + " is set";
            out.lines.clear();
            return out;
        case EnvClass::Keyed:
            // The name is escaped too: an environment name may hold any byte
            // but '=' and NUL, a newline among them (13 review K9).
            out.lines += "env:" + escapeKeyValue(name) + "=" + escapeKeyValue(value) + "\n";
            break;
        }
    }
    return out;
}

std::vector<std::string> processEnvironment() {
    std::vector<std::string> env;
    for (char **e = environ; e && *e; ++e)
        env.emplace_back(*e);
    return env;
}

std::variant<EngineKey, std::string> computeEngineKey(const EngineInputs &in) {
    KeyedEnvironment env = keyedEnvironment(in.environment);
    if (!env.bypass.empty())
        return env.bypass;
    std::string shared;
    for (size_t k = 0; k < in.sharedLibraryIds.size(); ++k) {
        if (k)
            shared += '\n';
        shared += in.sharedLibraryIds[k];
    }
    EngineKey key;
    std::string &t = key.text;
    // Version 3: environment names escaped (13 review K9), owned names escaped
    // one by one in the request lines (K10), ECO_CAP_INLINE_LIST a bypass
    // variable and no `file:` lines (K3), the unit's diagnostics in its facts
    // (K5). Entries written under an older version are never hit.
    t += "eco-run-cache-key=3\n";
    t += "eco-run-build=" + escapeKeyValue(in.buildId) + "\n";
    t += "shared-libs=" + toHex(blake3(shared)) + "\n";
    t += "llvm=" + escapeKeyValue(in.llvmVersion) + "\n";
    t += "triple=" + escapeKeyValue(in.triple) + "\n";
    t += "cpu=" + escapeKeyValue(in.cpu) + "\n";
    t += "features=" + escapeKeyValue(in.features) + "\n";
    t += in.loweringLines;
    t += in.codegenLines;
    t += "jit-linker=" + escapeKeyValue(in.jitLinker) + "\n";
    t += std::string("inline-tls=") + (in.inlineTls ? "1" : "0") + "\n";
    if (in.inlineTls)
        t += "inline-tls-offsets=" + std::to_string(in.tlsBumpState) + "," +
             std::to_string(in.tlsRootSp) + "\n";
    t += env.lines;
    key.envLines = std::move(env.lines);
    key.digest = blake3(t);
    return key;
}

Digest entryKey(const EngineKey &engine, CachedKind kind, const Digest &content,
                llvm::StringRef requestLines) {
    std::string t = "eco-run-cache-entry=1\n";
    t += "engine=" + engine.hex() + "\n";
    t += std::string("kind=") + kindName(kind) + "\n";
    t += "content=" + toHex(content) + "\n";
    t += requestLines;
    return blake3(t);
}

std::array<uint8_t, kHeaderBytes> encodeHeader(CachedKind kind, const Digest &key,
                                               llvm::ArrayRef<uint8_t> object,
                                               llvm::ArrayRef<uint8_t> facts) {
    using namespace llvm::support::endian;
    std::array<uint8_t, kHeaderBytes> h{};
    std::memcpy(h.data(), kMagic, 8);
    write32le(h.data() + 8, kLayoutVersion);
    write32le(h.data() + 12, (uint32_t)kind);
    std::memcpy(h.data() + 16, key.data(), 32);
    write64le(h.data() + 48, object.size());
    write64le(h.data() + 56, facts.size());
    llvm::BLAKE3 payload;
    payload.update(object);
    payload.update(facts);
    const Digest pd = payload.final();
    std::memcpy(h.data() + 64, pd.data(), 32);
    const Digest hd = blake3(llvm::ArrayRef<uint8_t>(h.data(), 96));
    std::memcpy(h.data() + 96, hd.data(), 32);
    return h;
}

llvm::Expected<HeaderFields> decodeHeader(llvm::ArrayRef<uint8_t> header, uint64_t fileSize) {
    using namespace llvm::support::endian;
    auto bad = [](const char *why) {
        return llvm::createStringError(std::errc::invalid_argument, "%s", why);
    };
    if (header.size() < kHeaderBytes)
        return bad("short header");
    const uint8_t *p = header.data();
    if (std::memcmp(p, kMagic, 8) != 0)
        return bad("bad magic");
    const Digest hd = blake3(llvm::ArrayRef<uint8_t>(p, 96));
    if (std::memcmp(hd.data(), p + 96, 32) != 0)
        return bad("header digest");
    if (read32le(p + 8) != kLayoutVersion)
        return bad("layout version");
    const uint32_t kind = read32le(p + 12);
    if (kind != (uint32_t)CachedKind::CodeUnit && kind != (uint32_t)CachedKind::DataUnit &&
        kind != (uint32_t)CachedKind::HotUnit)
        return bad("kind");
    HeaderFields f;
    f.kind = (CachedKind)kind;
    std::memcpy(f.key.data(), p + 16, 32);
    f.objectSize = read64le(p + 48);
    f.factsSize = read64le(p + 56);
    std::memcpy(f.payloadDigest.data(), p + 64, 32);
    if (f.objectSize < 1 || f.factsSize < 1)
        return bad("empty object or facts");
    // 128 + objectSize + factsSize == fileSize, without overflow.
    if (fileSize < kHeaderBytes || f.objectSize > fileSize - kHeaderBytes ||
        f.factsSize != fileSize - kHeaderBytes - f.objectSize)
        return bad("sizes do not match the file");
    return f;
}

// ========== Configuration ==========

namespace {

// Parses ECO_RUN_CACHE_MAX_SIZE: <n>, <n>K, <n>M, <n>G (binary units), at
// least 1M.
std::optional<uint64_t> parseMaxSize(llvm::StringRef v) {
    uint64_t mult = 1;
    if (!v.empty()) {
        switch (v.back()) {
        case 'K': case 'k': mult = 1ull << 10; v = v.drop_back(); break;
        case 'M': case 'm': mult = 1ull << 20; v = v.drop_back(); break;
        case 'G': case 'g': mult = 1ull << 30; v = v.drop_back(); break;
        default: break;
        }
    }
    uint64_t n;
    if (v.empty() || v.find_first_not_of("0123456789") != llvm::StringRef::npos || v.size() > 19 ||
        v.getAsInteger(10, n))
        return std::nullopt;
    if (n > UINT64_MAX / mult)
        return std::nullopt;
    const uint64_t bytes = n * mult;
    if (bytes < (1ull << 20))
        return std::nullopt;
    return bytes;
}

} // namespace

Config resolveConfig(llvm::StringRef cliCacheDir, bool cliNoCache) {
    Config c;
    if (const char *m = std::getenv("ECO_RUN_CACHE_MAX_SIZE")) {
        if (auto v = parseMaxSize(m))
            c.maxBytes = *v;
        else
            c.warning = std::string("ECO_RUN_CACHE_MAX_SIZE '") + m +
                        "' is not <n>[K|M|G] of at least 1M; using 1G";
    }
#if defined(_WIN32)
    c.offReason = "not supported on Windows";
    (void)cliCacheDir;
    (void)cliNoCache;
    return c;
#else
    if (cliNoCache) {
        c.offReason = "--no-cache";
        return c;
    }
    if (const char *e = std::getenv("ECO_RUN_CACHE"); e && std::strcmp(e, "0") == 0) {
        c.offReason = "ECO_RUN_CACHE=0";
        return c;
    }
    if (cliCacheDir.empty()) {
        c.offReason = "no --cache-dir";
        return c;
    }
    llvm::SmallString<256> dir(cliCacheDir);
    if (std::error_code ec = llvm::sys::fs::make_absolute(dir)) {
        c.offReason = "cannot make " + cliCacheDir.str() + " absolute: " + ec.message();
        return c;
    }
    llvm::sys::path::remove_dots(dir, /*remove_dot_dot=*/false);
    c.dir = std::string(dir.str());
    c.enabled = true;
    return c;
#endif
}

namespace {

// Writes `line` to the report file `fd` (errors other than EINTR ignored). The
// write never raises SIGXFSZ in the calling thread (a compile thread, or the
// mutator at exit): under RLIMIT_FSIZE the report just stops growing, and the
// guest's own writes keep the default action (Design 6).
void writeLine(int fd, const std::string &line) {
#if !defined(_WIN32)
    if (fd < 0)
        return;
    sigset_t xfsz, old;
    sigemptyset(&xfsz);
    sigaddset(&xfsz, SIGXFSZ);
    pthread_sigmask(SIG_BLOCK, &xfsz, &old);
    // The whole line: a write a signal interrupted is made again and a short one continued
    // (the mutator writes here at exit and takes the sample signal, SYS_013). The descriptor is
    // opened for appending, so the line stays in one piece unless a write was cut short.
    const char *p = line.data();
    size_t left = line.size();
    ssize_t w = 0;
    while (left > 0) {
        w = ::write(fd, p, left);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        p += w;
        left -= (size_t)w;
    }
    if (w < 0 && errno == EFBIG && !sigismember(&old, SIGXFSZ)) {
        // Take the SIGXFSZ this write raised before it can be delivered.
        const timespec zero{0, 0};
#if defined(__APPLE__)
        int sig;
        sigset_t pending;
        if (sigpending(&pending) == 0 && sigismember(&pending, SIGXFSZ))
            sigwait(&xfsz, &sig);
        (void)zero;
#else
        (void)sigtimedwait(&xfsz, nullptr, &zero);
#endif
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
#else
    (void)fd;
    (void)line;
#endif
}

// One report line: event, kind, key, head, why, reason, ms (Design 11).
std::string reportLine(const char *event, const char *kind, const Digest *key,
                       llvm::StringRef head, const char *why, llvm::StringRef reason, double ms) {
    std::string s = event;
    s += '\t';
    s += kind;
    s += '\t';
    s += key ? toHex(*key) : std::string("-");
    s += '\t';
    s += head.empty() ? std::string("-") : escapeKeyValue(head);
    s += '\t';
    s += why;
    s += '\t';
    s += reason.empty() ? std::string("-") : escapeKeyValue(reason);
    s += '\t';
    if (ms < 0) {
        s += '-';
    } else {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.3f", ms);
        s += buf;
    }
    s += '\n';
    return s;
}

int openReportFile() {
#if !defined(_WIN32)
    const char *p = std::getenv("ECO_RUN_CACHE_REPORT");
    if (!p || !*p)
        return -1;
    return ::open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
#else
    return -1;
#endif
}

} // namespace

void reportOff(llvm::StringRef reason) {
#if !defined(_WIN32)
    int fd = openReportFile();
    if (fd < 0)
        return;
    writeLine(fd, reportLine("off", "-", nullptr, "", "-", reason, -1));
    ::close(fd);
#else
    (void)reason;
#endif
}

#if !defined(_WIN32)

// ========== The writer's state ==========

/**
 * A job of the writer thread (Design 7).
 */
struct Job {
    enum Kind { Store, Touch, Linked } kind = Store;
    CachedKind ck = CachedKind::CodeUnit;
    Digest key{};
    std::string head;
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::string facts;
    uint64_t bytes = 0;   // counted in queuedBytes
};

/**
 * Everything the writer, the prefetch thread and eviction use. Allocated with
 * new and never deleted, so no destructor runs under them at exit.
 */
struct WriterState {
    // Fixed after `Cache::open`. `dirFd` is <D>, opened and checked once and
    // never closed; the other paths are relative to it, `dir` is <D>'s
    // absolute path for messages and Cache::entryPath.
    int dirFd = -1;
    std::string dir, v1, buildDir, tmpDir, lastDir, recordPath, buildId;
    uint64_t maxBytes = kDefaultMaxBytes;
    bool verbose = false;
    std::string engineHex, engineText, envLines;
    int reportFd = -1;
    long pid = 0;
    unsigned euid = 0;
    WriterState *next = nullptr;   // the process's list (processExiting)

    // The queue.
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> queue;
    uint64_t queuedBytes = 0;   // guarded by mu
    bool busy = false;          // guarded by mu: the writer is working on a job
    std::atomic<uint64_t> queuedJobs{0};
    std::once_flag started;
    bool startFailed = false;

    std::atomic<bool> exiting{false};   // the process is exiting
    std::atomic<bool> closed{false};    // the Cache was destroyed
    // The keyed environment differs from the engine key's: nothing more is
    // stored in this run (13 review K2).
    std::atomic<bool> environmentChanged{false};

    // Counters (Counters).
    std::atomic<uint64_t> hits{0}, speculativeHits{0}, tierHits{0}, misses{0}, stored{0}, storeFailed{0},
        storeSkipped{0}, dropped{0}, loadFailed{0}, evicted{0}, storeMicros{0}, evictMicros{0};
    std::atomic<bool> storedThisRun{false};

    // Keys used in this run (hit or stored), with the inode of a hit's file
    // (loadFailed deletes only that inode). Eviction never removes them.
    std::mutex usedMu;
    std::map<Digest, std::pair<uint64_t, uint64_t>> used;   // key -> (dev, ino), (0, 0) when stored

    // Writer-only state.
    bool stampTouched = false;
    bool cleanedThisRun = false;
    bool evictedThisRun = false;
    std::vector<std::string> recordLines;   // "<kind> <key hex> <head>"
    bool recordDirty = false;
    int64_t recordWrittenMs = -1;

    // Prefetch's comparison with the last run.
    std::mutex changedMu;
    std::string changed;

#ifdef ECO_RUN_CACHE_TESTING
    std::function<void()> hookBeforeUnlink, hookBeforeWrite;
#endif

    bool stopping() const {
        return exiting.load(std::memory_order_acquire) || closed.load(std::memory_order_acquire);
    }
    void report(const char *event, const char *kind, const Digest *key, llvm::StringRef head,
                const char *why, llvm::StringRef reason, double ms) {
        if (reportFd >= 0)
            writeLine(reportFd, reportLine(event, kind, key, head, why, reason, ms));
    }
    // The entry's path relative to <D>.
    std::string entryRel(const Digest &key) const {
        const std::string hex = toHex(key);
        return buildDir + "/" + hex.substr(0, 2) + "/" + hex + ".o";
    }
    void markUsed(const Digest &key, uint64_t dev, uint64_t ino) {
        std::lock_guard<std::mutex> lock(usedMu);
        used[key] = {dev, ino};
    }
    bool isUsed(const Digest &key) {
        std::lock_guard<std::mutex> lock(usedMu);
        return used.count(key) != 0;
    }
};

namespace {

std::atomic<WriterState *> gStates{nullptr};

void registerState(WriterState *s) {
    WriterState *head = gStates.load();
    do {
        s->next = head;
    } while (!gStates.compare_exchange_weak(head, s));
}

int64_t nowSeconds() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec;
}

int64_t mtimeSeconds(const struct stat &st) {
#if defined(__APPLE__)
    return st.st_mtimespec.tv_sec;
#else
    return st.st_mtim.tv_sec;
#endif
}

// Reads exactly `n` bytes at `off`; false on an error or a short file.
bool preadAll(int fd, void *buf, size_t n, off_t off) {
    char *p = static_cast<char *>(buf);
    while (n > 0) {
        ssize_t r = ::pread(fd, p, n, off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
        off += r;
    }
    return true;
}

// Writes all of `n` bytes; false (errno set) on an error.
bool writeAll(int fd, const void *buf, size_t n) {
    const char *p = static_cast<const char *>(buf);
    while (n > 0) {
        ssize_t w = ::write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0)
            return false;
        if (w == 0) {
            errno = EIO;
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

// Creates `path` with mode 0700 unless it exists. A directory it creates is
// chmod'ed to 0700 so the umask cannot widen it. Returns "" or the reason.
std::string makePrivateDir(const std::string &path) {
    if (::mkdir(path.c_str(), 0700) == 0) {
        ::chmod(path.c_str(), 0700);
        return "";
    }
    const int err = errno;
    struct stat st;
    if (::lstat(path.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode))
            return "";
        return path + " is not a directory";
    }
    return "cannot create " + path + ": " + std::strerror(err);
}

// mkdir -p of `path` with mode 0700 for each directory it creates.
std::string makeDirs(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode) ? "" : path + " is not a directory";
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        std::string parent = path.substr(0, slash);
        if (std::string err = makeDirs(parent); !err.empty())
            return err;
    }
    return makePrivateDir(path);
}

// As makePrivateDir, for `rel` under the directory `dfd`; a symlink at `rel`
// is not a directory.
std::string makePrivateDirAt(int dfd, const std::string &rel) {
    if (::mkdirat(dfd, rel.c_str(), 0700) == 0) {
        ::fchmodat(dfd, rel.c_str(), 0700, 0);
        return "";
    }
    const int err = errno;
    struct stat st;
    if (::fstatat(dfd, rel.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISDIR(st.st_mode))
            return "";
        return rel + " is not a directory";
    }
    return "cannot create " + rel + ": " + std::strerror(err);
}

// 64 random bits as 16 hex digits.
std::string randomHex16() {
    uint8_t b[8] = {};
#if defined(__linux__)
    size_t got = 0;
    while (got < sizeof b) {
        ssize_t r = getrandom(b + got, sizeof b - got, 0);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    if (got < sizeof b) {   // no getrandom: time and address bits, still unique with O_EXCL
        timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t v = (uint64_t)ts.tv_nsec ^ ((uint64_t)ts.tv_sec << 30) ^ (uint64_t)(uintptr_t)&ts;
        std::memcpy(b, &v, 8);
    }
#elif defined(__APPLE__)
    arc4random_buf(b, sizeof b);
#endif
    static const char hx[] = "0123456789abcdef";
    std::string s;
    for (uint8_t c : b) {
        s += hx[c >> 4];
        s += hx[c & 15];
    }
    return s;
}

// Lowers the calling thread's scheduling priority (nice 10).
void lowerPriority() {
#if defined(__linux__)
    (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}

// Starts `fn(arg)` on a detached thread that has every signal blocked (so it
// never runs a handler, and SIGXFSZ stays pending on it instead of killing
// the process). False if the thread cannot be created.
bool startDetached(void *(*fn)(void *), void *arg) {
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_t t;
    const int rc = pthread_create(&t, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    return rc == 0;
}

// lstat of `rel` under `dfd`.
bool lstatAt(int dfd, const std::string &rel, struct stat &st) {
    return ::fstatat(dfd, rel.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
}

// Removes `rel` under `dfd` if it still names the inode (dev, ino) that was
// checked.
bool unlinkIfSame(int dfd, const std::string &rel, uint64_t dev, uint64_t ino) {
    struct stat st;
    if (!lstatAt(dfd, rel, st))
        return false;
    if ((uint64_t)st.st_dev != dev || (uint64_t)st.st_ino != ino)
        return false;
    return ::unlinkat(dfd, rel.c_str(), 0) == 0;
}

// Opens `rel` under `dfd` for reading: no symlink, no blocking (a FIFO or a
// device opens at once and is then refused as not a regular file).
int openReadAt(int dfd, const std::string &rel) {
    return ::openat(dfd, rel.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
}

// ========== The writer (Design 7) ==========

// Touches v1/<build-id>/stamp (creating it), so a binary in use keeps its tree.
void touchStamp(WriterState &s) {
    const std::string stamp = s.buildDir + "/stamp";
    int fd = ::openat(s.dirFd, stamp.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK,
                      0600);
    if (fd >= 0)
        ::close(fd);
    ::utimensat(s.dirFd, stamp.c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
}

void storeEntry(WriterState &s, Job &job) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::string hex = toHex(job.key);
    auto fail = [&](const std::string &tmp, const char *what, int err) {
        if (!tmp.empty())
            ::unlinkat(s.dirFd, tmp.c_str(), 0);
        s.storeFailed.fetch_add(1);
        std::string reason = std::string(what) + ": " + std::strerror(err);
        s.report("store-failed", kindName(job.ck), &job.key, job.head, "-", reason, -1);
    };
    llvm::ArrayRef<uint8_t> object(reinterpret_cast<const uint8_t *>(job.object->getBufferStart()),
                                   job.object->getBufferSize());
    llvm::ArrayRef<uint8_t> facts(reinterpret_cast<const uint8_t *>(job.facts.data()),
                                  job.facts.size());
    const std::array<uint8_t, kHeaderBytes> header = encodeHeader(job.ck, job.key, object, facts);
    const std::string tmp = s.tmpDir + "/" + std::to_string(s.pid) + "-" + randomHex16() + ".tmp";
#ifdef ECO_RUN_CACHE_TESTING
    if (s.hookBeforeWrite)
        s.hookBeforeWrite();
    if (s.stopping()) {
        s.dropped.fetch_add(1);
        return;
    }
#endif
    int fd = ::openat(s.dirFd, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                      0600);
    if (fd < 0)
        return fail("", "create", errno);
    ::fchmod(fd, 0600);
    if (!writeAll(fd, header.data(), header.size()) || !writeAll(fd, object.data(), object.size()) ||
        !writeAll(fd, facts.data(), facts.size())) {
        const int err = errno;
        ::close(fd);
        return fail(tmp, "write", err);
    }
    if (::close(fd) != 0)
        return fail(tmp, "close", errno);
    const std::string shard = s.buildDir + "/" + hex.substr(0, 2);
    if (::mkdirat(s.dirFd, shard.c_str(), 0700) == 0)
        ::fchmodat(s.dirFd, shard.c_str(), 0700, 0);
    if (::renameat(s.dirFd, tmp.c_str(), s.dirFd, s.entryRel(job.key).c_str()) != 0)
        return fail(tmp, "rename", errno);
    s.markUsed(job.key, 0, 0);
    s.stored.fetch_add(1);
    s.storedThisRun.store(true);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    s.storeMicros.fetch_add((uint64_t)us);
    s.report("store", kindName(job.ck), &job.key, job.head, "-",
             std::to_string(header.size() + object.size() + facts.size()) + " bytes",
             (double)us / 1000.0);
}

// Writes the last-run record (Design 10.1): temporary file, then rename.
void writeRecord(WriterState &s) {
    std::string text = "eco-run-cache-last=1\n";
    text += "engine=" + s.engineHex + "\n";
    size_t lines = 0;
    for (char c : s.engineText)
        lines += c == '\n';
    text += "key-text-lines=" + std::to_string(lines) + "\n";
    text += s.engineText;
    for (const std::string &l : s.recordLines) {
        text += l;
        text += '\n';
    }
    const std::string tmp = s.tmpDir + "/" + std::to_string(s.pid) + "-" + randomHex16() + ".tmp";
    int fd = ::openat(s.dirFd, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                      0600);
    if (fd < 0)
        return;
    const bool ok = writeAll(fd, text.data(), text.size());
    if (::close(fd) != 0 || !ok ||
        ::renameat(s.dirFd, tmp.c_str(), s.dirFd, s.recordPath.c_str()) != 0) {
        ::unlinkat(s.dirFd, tmp.c_str(), 0);
        return;
    }
    s.recordDirty = false;
    s.recordWrittenMs = steadyMillis();
}

void cleanup(WriterState &s);
void evictToCap(WriterState &s);

void runJob(WriterState &s, Job &job) {
    if (!s.stampTouched) {
        touchStamp(s);
        s.stampTouched = true;
    }
    switch (job.kind) {
    case Job::Store:
        storeEntry(s, job);
        break;
    case Job::Touch:
        ::utimensat(s.dirFd, s.entryRel(job.key).c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
        break;
    case Job::Linked:
        s.recordLines.push_back(std::string(kindName(job.ck)) + " " + toHex(job.key) + " " +
                                escapeKeyValue(job.head));
        s.recordDirty = true;
        break;
    }
}

void *writerMain(void *arg) {
    WriterState &s = *static_cast<WriterState *>(arg);
    lowerPriority();
    std::unique_lock<std::mutex> lock(s.mu);
    for (;;) {
        if (s.stopping())
            return nullptr;   // the queue is left as it is (dropped)
        if (s.queue.empty()) {
            // Idle work, without the lock: the record; once per run the clean-up of stale
            // temporary files, records and other binaries' trees, whether or not anything was
            // stored (13 review K7); once per run that stored, the cap. The writer counts as busy
            // until it is done, so "idle" means nothing of it is in flight.
            s.busy = true;
            lock.unlock();
            if (s.recordDirty &&
                (s.recordWrittenMs < 0 || steadyMillis() - s.recordWrittenMs >= 1000))
                writeRecord(s);
            if (!s.cleanedThisRun && !s.stopping()) {
                s.cleanedThisRun = true;
                cleanup(s);
            }
            if (!s.evictedThisRun && s.storedThisRun.load() && !s.stopping()) {
                s.evictedThisRun = true;
                evictToCap(s);
            }
            lock.lock();
            if (!s.queue.empty())
                continue;
            s.busy = false;
            s.cv.notify_all();
            if (!s.stopping())
                s.cv.wait_for(lock, std::chrono::seconds(1));
            continue;
        }
        Job job = std::move(s.queue.front());
        s.queue.pop_front();
        s.queuedBytes -= job.bytes;
        s.queuedJobs.fetch_sub(1);
        s.busy = true;
        lock.unlock();
        if (s.stopping()) {
            if (job.kind == Job::Store)
                s.dropped.fetch_add(1);
            return nullptr;
        }
        runJob(s, job);
        job = Job();   // frees the object here, without the lock
        lock.lock();
    }
}

// Queues `job`; starts the writer on the first call.
void enqueue(WriterState &s, Job job) {
    std::call_once(s.started, [&s] {
        s.startFailed = !startDetached(&writerMain, &s);
    });
    if (s.startFailed) {
        if (job.kind == Job::Store) {
            s.storeFailed.fetch_add(1);
            s.report("store-failed", kindName(job.ck), &job.key, job.head, "-",
                     "no writer thread", -1);
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s.mu);
        s.queuedBytes += job.bytes;
        s.queue.push_back(std::move(job));
        s.queuedJobs.fetch_add(1);
    }
    s.cv.notify_one();
}

// ========== Eviction (Design 9) ==========

struct DirCloser {
    DIR *d;
    ~DirCloser() {
        if (d)
            ::closedir(d);
    }
};

// The names in directory `rel` under `dfd` (without . and ..), or empty. A
// symlink at `rel` is not followed.
std::vector<std::string> listDir(int dfd, const std::string &rel) {
    std::vector<std::string> names;
    int fd = ::openat(dfd, rel.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return names;
    DirCloser dc{::fdopendir(fd)};
    if (!dc.d) {
        ::close(fd);
        return names;
    }
    while (dirent *e = ::readdir(dc.d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0)
            continue;
        names.emplace_back(e->d_name);
    }
    return names;
}

// Steps 1 and 3 of Design 9, once per run when the writer is first idle:
// temporary files older than an hour, records older than 30 days, and the
// trees of other eco-run binaries unused for 10 minutes (at most 5,000
// unlinks per run).
void cleanup(WriterState &s) {
    const auto t0 = std::chrono::steady_clock::now();
    const int64_t now = nowSeconds();
    struct stat st;
    for (const std::string &n : listDir(s.dirFd, s.tmpDir)) {
        if (s.stopping())
            return;
        const std::string p = s.tmpDir + "/" + n;
        if (isTmpName(n) && lstatAt(s.dirFd, p, st) && S_ISREG(st.st_mode) &&
            now - mtimeSeconds(st) > kTmpMaxAgeSeconds && ::unlinkat(s.dirFd, p.c_str(), 0) == 0)
            s.report("evict", "-", nullptr, n, "-", "tmp", -1);
    }
    for (const std::string &n : listDir(s.dirFd, s.lastDir)) {
        if (s.stopping())
            return;
        const std::string p = s.lastDir + "/" + n;
        if (isKeyName(n, ".run") && lstatAt(s.dirFd, p, st) && S_ISREG(st.st_mode) &&
            now - mtimeSeconds(st) > kRecordMaxAgeSeconds && ::unlinkat(s.dirFd, p.c_str(), 0) == 0)
            s.report("evict", "-", nullptr, n, "-", "record", -1);
    }
    unsigned unlinks = 0;
    for (const std::string &id : listDir(s.dirFd, s.v1)) {
        if (s.stopping())
            return;
        if (!isBuildIdName(id) || id == s.buildId)
            continue;
        const std::string tree = s.v1 + "/" + id;
        if (!lstatAt(s.dirFd, tree, st) || !S_ISDIR(st.st_mode))
            continue;
        struct stat stamp;
        const int64_t age = now - mtimeSeconds(lstatAt(s.dirFd, tree + "/stamp", stamp) &&
                                                       S_ISREG(stamp.st_mode)
                                                   ? stamp
                                                   : st);
        if (age <= kOtherBuildAgeSeconds)
            continue;
        unsigned removed = 0;
        bool complete = true;
        for (const std::string &shard : listDir(s.dirFd, tree)) {
            if (!isShardName(shard))
                continue;
            const std::string sp = tree + "/" + shard;
            for (const std::string &e : listDir(s.dirFd, sp)) {
                if (s.stopping())
                    return;
                if (!isKeyName(e, ".o"))
                    continue;
                if (unlinks >= kOtherBuildUnlinksPerRun) {
                    complete = false;
                    break;
                }
                const std::string ep = sp + "/" + e;
                if (lstatAt(s.dirFd, ep, st) && !S_ISDIR(st.st_mode) &&
                    ::unlinkat(s.dirFd, ep.c_str(), 0) == 0) {
                    ++unlinks;
                    ++removed;
                }
            }
            ::unlinkat(s.dirFd, sp.c_str(), AT_REMOVEDIR);   // only if empty
            if (!complete)
                break;
        }
        if (complete) {
            ::unlinkat(s.dirFd, (tree + "/stamp").c_str(), 0);
            ::unlinkat(s.dirFd, tree.c_str(), AT_REMOVEDIR);   // only if empty: other names stay
        }
        s.evicted.fetch_add(removed);
        s.report("evict", "-", nullptr, id, "-",
                 "build " + id + ": " + std::to_string(removed) + " entries" +
                     (complete ? "" : " (more next run)"),
                 -1);
        if (!complete)
            break;
    }
    s.evictMicros.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count());
}

// Step 4 of Design 9: the entries of every build tree in <D> above the cap,
// least recently used first, never one this run used; the cap bounds the
// whole directory (open decision 11 (a)). Then empty shards go.
void evictToCap(WriterState &s) {
    const auto t0 = std::chrono::steady_clock::now();
    struct stat st;
    struct Entry {
        int64_t mtime;
        std::string name, path;
        uint64_t bytes;
        bool own;   // in this binary's tree
    };
    std::vector<Entry> entries;
    uint64_t total = 0;
    bool truncated = false;
    const int64_t scanStart = steadyMillis();
    std::vector<std::string> trees;
    for (const std::string &id : listDir(s.dirFd, s.v1))
        if (isBuildIdName(id))
            trees.push_back(id);
    for (const std::string &id : trees) {
        const std::string tree = s.v1 + "/" + id;
        for (const std::string &shard : listDir(s.dirFd, tree)) {
            if (s.stopping())
                return;
            if (!isShardName(shard))
                continue;
            const std::string sp = tree + "/" + shard;
            for (const std::string &e : listDir(s.dirFd, sp)) {
                if (!isKeyName(e, ".o"))
                    continue;
                if (entries.size() >= kScanMaxEntries || steadyMillis() - scanStart > kScanMaxMillis) {
                    truncated = true;
                    break;
                }
                const std::string ep = sp + "/" + e;
                if (!lstatAt(s.dirFd, ep, st) || !S_ISREG(st.st_mode))
                    continue;
                const uint64_t bytes = (uint64_t)st.st_blocks * 512;
                total += bytes;
                entries.push_back({mtimeSeconds(st), e, ep, bytes, id == s.buildId});
            }
            if (truncated)
                break;
        }
        if (truncated)
            break;
    }
    if (truncated)
        s.report("evict", "-", nullptr, "", "-", "truncated", -1);
    if (total > s.maxBytes) {
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
            return a.mtime != b.mtime ? a.mtime < b.mtime : a.path < b.path;
        });
        const uint64_t target = s.maxBytes / 10 * 9;
        for (const Entry &e : entries) {
            if (total <= target || s.stopping())
                break;
            Digest key;
            if (!digestFromHex(llvm::StringRef(e.name).drop_back(2), key) || (e.own && s.isUsed(key)))
                continue;
            if (::unlinkat(s.dirFd, e.path.c_str(), 0) == 0) {
                total -= e.bytes;
                s.evicted.fetch_add(1);
                s.report("evict", "-", &key, "", "-", "cap", -1);
            }
        }
    }
    for (const std::string &id : trees) {
        const std::string tree = s.v1 + "/" + id;
        for (const std::string &shard : listDir(s.dirFd, tree))
            if (isShardName(shard))
                ::unlinkat(s.dirFd, (tree + "/" + shard).c_str(), AT_REMOVEDIR);   // only if empty
    }
    s.evictMicros.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count());
}

// ========== The last-run record and prefetch (Design 10) ==========

/**
 * A parsed last-run record.
 */
struct Record {
    std::string engineHex;
    std::vector<std::string> keyText;   // the engine key text, line by line
    struct Line {
        CachedKind kind;
        Digest key;
        std::string head;   // escaped
    };
    std::vector<Line> entries;
};

// Reads and parses the record `rel` under `dfd` (at most 64 MiB); false if
// absent or malformed.
bool readRecord(int dfd, const std::string &rel, Record &out) {
    int fd = openReadAt(dfd, rel);
    if (fd < 0)
        return false;
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > kRecordMaxBytes) {
        ::close(fd);
        return false;
    }
    std::string text((size_t)st.st_size, '\0');
    const bool ok = text.empty() || preadAll(fd, text.data(), text.size(), 0);
    ::close(fd);
    if (!ok)
        return false;
    llvm::SmallVector<llvm::StringRef, 0> lines;
    llvm::StringRef(text).split(lines, '\n', -1, /*KeepEmpty=*/false);
    size_t at = 0;
    if (lines.size() < 3 || lines[0] != "eco-run-cache-last=1")
        return false;
    llvm::StringRef e = lines[1];
    if (!e.consume_front("engine="))
        return false;
    out.engineHex = e.str();
    llvm::StringRef n = lines[2];
    unsigned count;
    if (!n.consume_front("key-text-lines=") || n.getAsInteger(10, count) || count > lines.size() - 3)
        return false;
    at = 3;
    for (unsigned k = 0; k < count; ++k)
        out.keyText.push_back(lines[at++].str());
    for (; at < lines.size(); ++at) {
        llvm::SmallVector<llvm::StringRef, 3> f;
        lines[at].split(f, ' ', 2);
        Record::Line l;
        if (f.size() != 3 || !kindFromName(f[0], l.kind))
            return false;
        if (!digestFromHex(f[1], l.key))
            return false;
        l.head = f[2].str();
        out.entries.push_back(std::move(l));
    }
    return true;
}

// The names of the key lines that differ between `old` and `now` (text before
// the first '='), in `now`'s order, then those only in `old`.
std::string changedNames(const std::vector<std::string> &old, llvm::StringRef nowText) {
    std::map<std::string, std::string> before;
    std::vector<std::string> beforeOrder;
    for (const std::string &l : old) {
        auto [k, v] = llvm::StringRef(l).split('=');
        if (before.emplace(k.str(), v.str()).second)
            beforeOrder.push_back(k.str());
    }
    llvm::SmallVector<llvm::StringRef, 64> lines;
    nowText.split(lines, '\n', -1, /*KeepEmpty=*/false);
    std::set<std::string> seen;
    std::string out;
    auto add = [&](llvm::StringRef name) {
        if (!out.empty())
            out += ", ";
        out += name;
    };
    for (llvm::StringRef l : lines) {
        auto [k, v] = l.split('=');
        seen.insert(k.str());
        auto it = before.find(k.str());
        if (it == before.end() || it->second != v)
            add(k);
    }
    for (const std::string &k : beforeOrder)
        if (!seen.count(k))
            add(k);
    return out;
}

void *prefetchMain(void *arg) {
    WriterState &s = *static_cast<WriterState *>(arg);
    lowerPriority();
    Record r;
    if (!readRecord(s.dirFd, s.recordPath, r))
        return nullptr;
    if (r.engineHex != s.engineHex) {
        std::string names = changedNames(r.keyText, s.engineText);
        std::lock_guard<std::mutex> lock(s.changedMu);
        s.changed = std::move(names);
        return nullptr;
    }
    const int64_t t0 = steadyMillis();
    uint64_t n = 0;
    for (const Record::Line &l : r.entries) {
        if (s.stopping() || steadyMillis() - t0 > kPrefetchMaxMillis)
            break;
        int fd = openReadAt(s.dirFd, s.entryRel(l.key));
        if (fd >= 0) {
            struct stat st;
            if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
#if defined(__linux__)
                (void)posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
#elif defined(__APPLE__)
                radvisory ra;
                ra.ra_offset = 0;
                ra.ra_count = (int)std::min<off_t>(st.st_size, INT32_MAX);
                (void)fcntl(fd, F_RDADVISE, &ra);
#endif
            }
            ::close(fd);
        }
        ++n;
    }
    s.report("prefetch", "-", nullptr, "", "-", std::to_string(n), (double)(steadyMillis() - t0));
    return nullptr;
}

} // namespace

// ========== Cache ==========

std::unique_ptr<Cache> Cache::open(const Config &cfg, const EngineKey &engine,
                                   llvm::StringRef buildId, llvm::StringRef programName,
                                   std::string &whyNot) {
    if (!cfg.enabled) {
        whyNot = cfg.offReason.empty() ? "off" : cfg.offReason;
        return nullptr;
    }
    if (buildId.empty()) {
        whyNot = "eco-run has no build ID";
        return nullptr;
    }
    if (std::string err = makeDirs(cfg.dir); !err.empty()) {
        whyNot = err;
        return nullptr;
    }
    // <D> is opened once (symlinks followed, Design 6) and checked through the
    // descriptor; everything after is relative to it (13 review K11).
    const int dirFd = ::open(cfg.dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    if (dirFd < 0 || ::fstat(dirFd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (dirFd >= 0)
            ::close(dirFd);
        whyNot = "cache dir " + cfg.dir + " is not a directory";
        return nullptr;
    }
    auto refuse = [&](std::string why) -> std::unique_ptr<Cache> {
        ::close(dirFd);
        whyNot = std::move(why);
        return nullptr;
    };
    if (!privateOk((unsigned)st.st_uid, (unsigned)st.st_mode, (unsigned)::geteuid()))
        return refuse("cache dir " + cfg.dir + " is not private (owner or mode)");
#if defined(__linux__)
    struct statfs fs;
    if (::fstatfs(dirFd, &fs) == 0 && isNetworkFileSystem((long)fs.f_type))
        return refuse("cache dir " + cfg.dir + " is on a network file system");
#elif defined(__APPLE__)
    struct statfs fs;
    if (::fstatfs(dirFd, &fs) == 0 && !(fs.f_flags & MNT_LOCAL))
        return refuse("cache dir " + cfg.dir + " is on a network file system");
#endif
    auto *s = new WriterState();   // never deleted (the writer may outlive the Cache)
    s->dirFd = dirFd;
    s->dir = cfg.dir;
    s->v1 = "v1";
    s->buildId = buildId.str();
    s->buildDir = s->v1 + "/" + s->buildId;
    s->tmpDir = s->v1 + "/tmp";
    s->lastDir = s->v1 + "/last";
    s->maxBytes = cfg.maxBytes;
    s->verbose = cfg.verbose;
    s->engineHex = engine.hex();
    s->engineText = engine.text;
    s->envLines = engine.envLines;
    s->pid = (long)::getpid();
    s->euid = (unsigned)::geteuid();
    for (const std::string *d : {&s->v1, &s->buildDir, &s->tmpDir, &s->lastDir}) {
        if (std::string err = makePrivateDirAt(dirFd, *d); !err.empty()) {
            delete s;   // no thread has seen it
            return refuse("cache dir " + cfg.dir + ": " + err);
        }
    }
    // The program id: the current directory and the program's name.
    llvm::SmallString<256> cwd;
    if (llvm::sys::fs::current_path(cwd))
        cwd = "?";
    s->recordPath = s->lastDir + "/" + toHex(blake3((cwd + "\n" + programName).str())) + ".run";
    s->reportFd = openReportFile();
    registerState(s);
    auto c = std::unique_ptr<Cache>(new Cache());
    c->state_ = s;
    struct stat rs;
    if (lstatAt(dirFd, s->recordPath, rs))
        (void)startDetached(&prefetchMain, s);
    return c;
}

Cache::~Cache() {
    if (!state_)
        return;
    state_->closed.store(true, std::memory_order_release);
    state_->cv.notify_all();
}

const std::string &Cache::dir() const { return state_->dir; }

std::string Cache::entryPath(const Digest &key) const {
    return state_->dir + "/" + state_->entryRel(key);
}

UnitCacheKey Cache::key(CachedKind kind, llvm::StringRef head, LowerReason why,
                        const Digest &content, llvm::StringRef requestLines) {
    EngineKey engine;
    // The engine digest is all entryKey needs of the engine key.
    for (size_t k = 0; k < 32; ++k) {
        unsigned v = 0;
        (void)llvm::StringRef(state_->engineHex).substr(2 * k, 2).getAsInteger(16, v);
        engine.digest[k] = (uint8_t)v;
    }
    UnitCacheKey key;
    key.digest = entryKey(engine, kind, content, requestLines);
    key.kind = kind;
    key.head = head.str();
    key.why = why;
    return key;
}

std::optional<CachedUnit> Cache::lookup(const UnitCacheKey &key) {
    WriterState &s = *state_;
    const auto t0 = std::chrono::steady_clock::now();
    auto ms = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
            .count();
    };
    const std::string rel = s.entryRel(key.digest);
    auto miss = [&](llvm::StringRef reason) -> std::optional<CachedUnit> {
        s.misses.fetch_add(1);
        s.report("miss", kindName(key.kind), &key.digest, key.head, whyName(key.why), reason, ms());
        return std::nullopt;
    };
    int fd = openReadAt(s.dirFd, rel);
    if (fd < 0) {
        const int err = errno;
        if (err == ENOENT)
            return miss("absent");
        struct stat ls;
        if (err == ELOOP && lstatAt(s.dirFd, rel, ls) && S_ISLNK(ls.st_mode)) {
            ::unlinkat(s.dirFd, rel.c_str(), 0);   // the link itself, never its target
            return miss("rejected:symlink");
        }
        return miss("io-error");
    }
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return miss("io-error");
    }
    // A rejected entry is unlinked only while its name still names this inode.
    auto reject = [&](const char *why) {
#ifdef ECO_RUN_CACHE_TESTING
        if (s.hookBeforeUnlink)
            s.hookBeforeUnlink();
#endif
        unlinkIfSame(s.dirFd, rel, (uint64_t)st.st_dev, (uint64_t)st.st_ino);
        ::close(fd);
        return miss(std::string("rejected:") + why);
    };
    if (!S_ISREG(st.st_mode))
        return reject("not a regular file");
    if ((unsigned)st.st_uid != s.euid)
        return reject("owner");
    if ((st.st_mode & 022) != 0)
        return reject("mode");
    const uint64_t size = (uint64_t)st.st_size;
    if (size < kHeaderBytes + 2)
        return reject("size");
    if (size > s.maxBytes) {
        // Valid, perhaps, for a run with a larger cap (13 review K4): a miss
        // that leaves the file alone.
        ::close(fd);
        return miss("too-large");
    }
    std::array<uint8_t, kHeaderBytes> header;
    if (!preadAll(fd, header.data(), header.size(), 0))
        return reject("short read");
    llvm::Expected<HeaderFields> h = decodeHeader(header, size);
    if (!h) {
        llvm::consumeError(h.takeError());
        return reject("header");
    }
    if (h->kind != key.kind)
        return reject("kind");
    if (h->key != key.digest)
        return reject("key");
    std::unique_ptr<llvm::WritableMemoryBuffer> object =
        llvm::WritableMemoryBuffer::getNewUninitMemBuffer(h->objectSize, key.objectName);
    if (!object) {
        ::close(fd);
        return miss("io-error");
    }
    std::string facts(h->factsSize, '\0');
    if (!preadAll(fd, object->getBufferStart(), h->objectSize, kHeaderBytes) ||
        !preadAll(fd, facts.data(), facts.size(), (off_t)(kHeaderBytes + h->objectSize)))
        return reject("short read");
    llvm::BLAKE3 payload;
    payload.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(object->getBufferStart()),
                                           object->getBufferSize()));
    payload.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(facts.data()),
                                           facts.size()));
    if (payload.final() != h->payloadDigest)
        return reject("payload digest");
    ::close(fd);
    if (nowSeconds() - mtimeSeconds(st) > kTouchAfterSeconds) {
        Job touch;
        touch.kind = Job::Touch;
        touch.key = key.digest;
        enqueue(s, std::move(touch));
    }
    s.markUsed(key.digest, (uint64_t)st.st_dev, (uint64_t)st.st_ino);
    s.hits.fetch_add(1);
    if (key.why == LowerReason::Speculative)
        s.speculativeHits.fetch_add(1);
    if (key.why == LowerReason::TierUp)
        s.tierHits.fetch_add(1);
    s.report("hit", kindName(key.kind), &key.digest, key.head, whyName(key.why), "", ms());
    CachedUnit out;
    out.object = std::move(object);
    out.facts = std::move(facts);
    return out;
}

void Cache::linked(const UnitCacheKey &key, LowerReason linkedBy,
                   std::optional<CachedUnit> toStore) {
    WriterState &s = *state_;
    s.report("linked", kindName(key.kind), &key.digest, key.head, whyName(linkedBy),
             toStore ? "miss" : "hit", -1);
    if (!toStore)
        s.markUsed(key.digest, 0, 0);
    Job linkedJob;
    linkedJob.kind = Job::Linked;
    linkedJob.ck = key.kind;
    linkedJob.key = key.digest;
    linkedJob.head = key.head;
    enqueue(s, std::move(linkedJob));
    if (!toStore || !toStore->object)
        return;
    const uint64_t bytes = toStore->object->getBufferSize() + toStore->facts.size();
    auto skip = [&](const char *why) {
        s.storeSkipped.fetch_add(1);
        s.report("store-skipped", kindName(key.kind), &key.digest, key.head, "-", why, -1);
    };
    // The object was lowered under the environment the engine key names only
    // if the keyed environment is still that one (lowering reads ECO_*
    // variables when it runs; 13 review K2). Once it differs nothing more is
    // stored in this run.
    if (!s.environmentChanged.load(std::memory_order_relaxed)) {
        KeyedEnvironment now = keyedEnvironment(processEnvironment());
        if (!now.bypass.empty() || now.lines != s.envLines)
            s.environmentChanged.store(true, std::memory_order_relaxed);
    }
    if (s.environmentChanged.load(std::memory_order_relaxed))
        return skip("environment changed");
    if (kHeaderBytes + bytes > s.maxBytes / 4)
        return skip("larger than cap/4");
    {
        std::lock_guard<std::mutex> lock(s.mu);
        if (s.queuedBytes + bytes > kQueueBoundBytes)
            return skip("queue full");
    }
    Job store;
    store.kind = Job::Store;
    store.ck = key.kind;
    store.key = key.digest;
    store.head = key.head;
    store.object = std::move(toStore->object);
    store.facts = std::move(toStore->facts);
    store.bytes = bytes;
    enqueue(s, std::move(store));
}

void Cache::loadFailed(const UnitCacheKey &key, llvm::StringRef reason) {
    WriterState &s = *state_;
    std::pair<uint64_t, uint64_t> inode{0, 0};
    {
        std::lock_guard<std::mutex> lock(s.usedMu);
        auto it = s.used.find(key.digest);
        if (it != s.used.end()) {
            inode = it->second;
            s.used.erase(it);
        }
    }
    const bool removed = (inode.first || inode.second) &&
                         unlinkIfSame(s.dirFd, s.entryRel(key.digest), inode.first, inode.second);
    s.loadFailed.fetch_add(1);
    s.report("load-failed", kindName(key.kind), &key.digest, key.head, whyName(key.why), reason, -1);
    if (s.verbose) {
        std::string line = "eco-run: cache: entry " + toHex(key.digest).substr(0, 12) + " of " +
                           key.head + " failed to load (" + reason.str() + ")" +
                           (removed ? "; removed" : "") + "\n";
        ssize_t w = ::write(2, line.data(), line.size());
        (void)w;
    }
}

std::vector<std::string> Cache::lastRunHeads(CachedKind kind) {
    Record r;
    std::vector<std::string> heads;
    if (!readRecord(state_->dirFd, state_->recordPath, r) || r.engineHex != state_->engineHex)
        return heads;
    for (const Record::Line &l : r.entries) {
        if (l.kind != kind)
            continue;
        std::string head;
        // Unescape (escapeKeyValue's rules).
        llvm::StringRef t(l.head);
        for (size_t i = 0; i < t.size(); ++i) {
            if (t[i] != '\\' || i + 1 >= t.size()) {
                head += t[i];
            } else if (t[i + 1] == '\\') {
                head += '\\';
                ++i;
            } else if (t[i + 1] == 'n') {
                head += '\n';
                ++i;
            } else if (t[i + 1] == 'x' && i + 3 < t.size()) {
                unsigned v = 0;
                (void)t.substr(i + 2, 2).getAsInteger(16, v);
                head += (char)v;
                i += 3;
            } else {
                head += t[i];
            }
        }
        heads.push_back(std::move(head));
    }
    return heads;
}

Counters Cache::counters() const {
    const WriterState &s = *state_;
    Counters c;
    c.hits = s.hits.load();
    c.speculativeHits = s.speculativeHits.load();
    c.tierHits = s.tierHits.load();
    c.misses = s.misses.load();
    c.stored = s.stored.load();
    c.storeFailed = s.storeFailed.load();
    c.storeSkipped = s.storeSkipped.load();
    c.dropped = s.dropped.load();
    c.loadFailed = s.loadFailed.load();
    c.evicted = s.evicted.load();
    c.pending = s.queuedJobs.load();
    c.storeMicros = s.storeMicros.load();
    c.evictMicros = s.evictMicros.load();
    return c;
}

std::string Cache::changedSettings() const {
    std::lock_guard<std::mutex> lock(state_->changedMu);
    return state_->changed;
}

uint64_t Cache::processExiting() {
    uint64_t pending = 0;
    for (WriterState *s = gStates.load(); s; s = s->next) {
        s->exiting.store(true, std::memory_order_release);
        s->cv.notify_all();   // without the mutex: nothing here waits
        const uint64_t n = s->queuedJobs.load(std::memory_order_relaxed);
        pending += n;
        s->report("exit", "-", nullptr, "", "-", "pending " + std::to_string(n), -1);
    }
    return pending;
}

#ifdef ECO_RUN_CACHE_TESTING
void Cache::setTestHookBeforeUnlink(std::function<void()> hook) {
    state_->hookBeforeUnlink = std::move(hook);
}
void Cache::setTestHookBeforeWrite(std::function<void()> hook) {
    state_->hookBeforeWrite = std::move(hook);
}
void Cache::evictNowForTest() {
    cleanup(*state_);
    evictToCap(*state_);
}
bool Cache::waitIdleForTest(unsigned ms) {
    WriterState &s = *state_;
    std::unique_lock<std::mutex> lock(s.mu);
    return s.cv.wait_for(lock, std::chrono::milliseconds(ms),
                         [&] { return s.queue.empty() && !s.busy; });
}
#endif

#else // _WIN32: the cache is off on Windows (resolveConfig says so).

struct WriterState {};

std::unique_ptr<Cache> Cache::open(const Config &, const EngineKey &, llvm::StringRef,
                                   llvm::StringRef, std::string &whyNot) {
    whyNot = "not supported on Windows";
    return nullptr;
}
Cache::~Cache() = default;
const std::string &Cache::dir() const {
    static const std::string none;
    return none;
}
std::string Cache::entryPath(const Digest &) const { return ""; }
UnitCacheKey Cache::key(CachedKind kind, llvm::StringRef head, LowerReason why, const Digest &,
                        llvm::StringRef) {
    UnitCacheKey k;
    k.kind = kind;
    k.head = head.str();
    k.why = why;
    return k;
}
std::optional<CachedUnit> Cache::lookup(const UnitCacheKey &) { return std::nullopt; }
void Cache::linked(const UnitCacheKey &, LowerReason, std::optional<CachedUnit>) {}
void Cache::loadFailed(const UnitCacheKey &, llvm::StringRef) {}
std::vector<std::string> Cache::lastRunHeads(CachedKind) { return {}; }
Counters Cache::counters() const { return {}; }
std::string Cache::changedSettings() const { return ""; }
uint64_t Cache::processExiting() { return 0; }

#endif

} // namespace eco::run::cache
