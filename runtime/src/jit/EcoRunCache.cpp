//===- EcoRunCache.cpp - What eco-run keeps on disk between runs -----------===//
//
// The reader and the writer may still be running while the process exits and destructors of static objects run. They
// therefore keep to a restricted set of things: the `WriterState`, which is never freed, memory of their own, system
// calls, and library functions without static state that a destructor could take away. They do not use
// `llvm::errs()`, the lowering statistics or LLVM's file system functions. Apart from `gReaderHold`, which only a
// build for tests has, the one static object with a destructor that they use is the empty profile in
// `writeProfileIfDue`.
//
// `Cache::open` opens the cache's directory once and checks it through the descriptor. From then on every file in it
// is named relative to that descriptor, never by a full path. Files are opened for reading in a way that neither
// follows a symbolic link in the last part of the name nor waits, so that a FIFO or a device under an entry's name
// cannot block a thread.
//
//===----------------------------------------------------------------------===//

#include "EcoRunCache.h"

#include "llvm/ADT/StringExtras.h"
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

/// The environment of the process, as POSIX defines it. No header is sure to declare it.
extern char **environ;

namespace eco::run::cache {

using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::Digest;
using eco::jit::LoadedProgramModule;
using eco::jit::LowerReason;
using eco::jit::ProgramItem;
using eco::jit::ProgramItemSink;
using eco::jit::ProgramItemVersions;
using eco::jit::ProgramKey;
using eco::jit::UnitCacheKey;

namespace {

/// The mark at the start of each entry and program item.
constexpr char kMagic[8] = {'E', 'C', 'O', 'R', 'U', 'N', 'O', '1'};
/// The limit, in bytes, on the objects, facts and items in the writer's queue. It is checked before a job is added, so
/// jobs that several threads add at once can pass it.
constexpr uint64_t kQueueBoundBytes = 256ull << 20;
/// The size in bytes above which a last-run record is not read.
constexpr uint64_t kRecordMaxBytes = 64ull << 20;
/// How old an entry's modification time must be before a hit brings it up to date. This saves most hits a write.
constexpr int64_t kTouchAfterSeconds = 24 * 3600;
/// The age from which a temporary file is taken to be left over from another run and deleted.
constexpr int64_t kTmpMaxAgeSeconds = 3600;
/// The age from which a last-run record is deleted.
constexpr int64_t kRecordMaxAgeSeconds = 30 * 24 * 3600;
/// The age in seconds that the stamp file of another build of eco-run must have passed before `cleanup` deletes that
/// build's files.
constexpr int64_t kOtherBuildAgeSeconds = 600;
/// About how many files of other builds one run deletes. Any that remain are left to later runs.
constexpr unsigned kOtherBuildUnlinksPerRun = 5000;
/// How many entries `evictToCap` looks at, at most.
constexpr unsigned kScanMaxEntries = 200000;
/// How long `evictToCap` looks for entries, at most, in milliseconds.
constexpr int64_t kScanMaxMillis = 2000;
/// How long the reader goes on asking for files to be read ahead, in milliseconds.
constexpr int64_t kPrefetchMaxMillis = 2000;

/// Returns the BLAKE3 digest of `bytes`.
Digest blake3(llvm::ArrayRef<uint8_t> bytes) { return llvm::BLAKE3::hash(bytes); }

/// Returns the BLAKE3 digest of the bytes of `s`.
Digest blake3(llvm::StringRef s) {
    return blake3(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(s.data()), s.size()));
}

/// Returns the time in milliseconds on a clock that never goes back. Only differences between two results mean
/// anything.
int64_t steadyMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// Returns the name of `k` in entry keys, the report and last-run records, as a string constant. Changing a name
/// changes the entry keys of its kind.
const char *kindName(CachedKind k) {
    // Without a default case, so that the compiler can warn about a kind that is missing.
    switch (k) {
    case CachedKind::CodeUnit: return "code";
    case CachedKind::DataUnit: return "data";
    case CachedKind::HotUnit: return "hot";
    case CachedKind::ProgramModule: return "program-module";
    case CachedKind::ProgramPlan: return "program-plan";
    case CachedKind::ProgramFacts: return "program-facts";
    case CachedKind::ProgramTierFacts: return "program-tierfacts";
    case CachedKind::ProgramExterns: return "program-externs";
    case CachedKind::ProgramManifest: return "program-manifest";
    case CachedKind::PartSymbols: return "part-symbols";
    case CachedKind::PartFacts: return "part-facts";
    case CachedKind::PartLowered: return "part-lowered";
    }
    return "code";
}

/// Returns whether `k` is a result for a fragment.
bool isPartKind(CachedKind k) { return k >= CachedKind::PartSymbols && k <= CachedKind::PartLowered; }

/// The text at the end of the file of a part. The file format wants one that is not empty.
constexpr char kPartTrailer[] = "eco-run-part=1\n";

/// Sets `out` to the kind of unit object that `kindName` calls `name`, and returns whether there is one. If not, `out`
/// is unchanged. The names of program items are refused, since a last-run record never lists them that way.
bool kindFromName(llvm::StringRef name, CachedKind &out) {
    for (CachedKind k : {CachedKind::CodeUnit, CachedKind::DataUnit, CachedKind::HotUnit})
        if (name == kindName(k)) {
            out = k;
            return true;
        }
    return false;
}

/// Returns the name of `why` in the report, as a string constant.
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

/// Returns whether `s` is not empty and has only the characters 0-9 and a-f.
bool isLowerHex(llvm::StringRef s) {
    return !s.empty() && s.find_first_not_of("0123456789abcdef") == llvm::StringRef::npos;
}

/// Returns whether `name` is 64 lowercase hex digits followed by `suffix`.
bool isKeyName(llvm::StringRef name, llvm::StringRef suffix) {
    return name.consume_back(suffix) && name.size() == 64 && isLowerHex(name);
}

/// Returns whether `name` has the form of the cache's temporary files: decimal digits, `-`, 16 lowercase hex digits
/// and `.tmp`.
bool isTmpName(llvm::StringRef name) {
    if (!name.consume_back(".tmp"))
        return false;
    auto [pid, rnd] = name.split('-');
    return !pid.empty() && pid.find_first_not_of("0123456789") == llvm::StringRef::npos &&
           rnd.size() == 16 && isLowerHex(rnd);
}

/// Returns whether `name` could be the directory of a build: 16 to 64 lowercase hex digits.
bool isBuildIdName(llvm::StringRef name) {
    return name.size() >= 16 && name.size() <= 64 && isLowerHex(name);
}

/// Returns whether `name` is two lowercase hex digits, as the directories that hold entries are named.
bool isShardName(llvm::StringRef name) { return name.size() == 2 && isLowerHex(name); }

/// Sets `out` to the digest that `hex` spells and returns true. Returns false, with `out` unchanged, unless `hex` is
/// 64 lowercase hex digits.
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
    // Sorted by name. `emplace` keeps the first value of a name that occurs twice, which is the one `getenv` would
    // find.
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
            // The name is escaped too, because it may hold any byte but '=' and NUL, even a newline.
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
    // Raising this number makes all entries and program items that exist unreachable. It must be raised when the same
    // text would come to stand for different objects.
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

ProgramKey computeProgramKey(const EngineKey &engine, const Digest &input, uint64_t inputBytes,
                             const ProgramItemVersions &versions) {
    // check-run-cache-env.py allows only these lines.
    ProgramKey key;
    std::string &t = key.text;
    t += "eco-run-program-key=1\n";
    t += "engine=" + engine.hex() + "\n";
    t += "input=" + toHex(input) + "\n";
    t += "input-bytes=" + std::to_string(inputBytes) + "\n";
    t += "items=";
    for (unsigned i = 0; i < eco::jit::kProgramItemCount; ++i) {
        if (i)
            t += ' ';
        t += std::string(eco::jit::programItemName((ProgramItem)i)) + ":" + std::to_string(versions[i]);
    }
    t += "\n";
    key.digest = blake3(t);
    return key;
}

Digest programItemKey(const ProgramKey &program, ProgramItem item, const Digest &setId,
                      const ProgramItemVersions &versions) {
    std::string t = "eco-run-program-item=1\n";
    t += "program=" + program.hex() + "\n";
    t += std::string("item=") + eco::jit::programItemName(item) + "\n";
    t += "version=" + std::to_string(versions[(unsigned)item]) + "\n";
    if (item != ProgramItem::Module)
        t += "set=" + toHex(setId) + "\n";
    return blake3(t);
}

Digest programSetId(llvm::StringRef moduleBytes) { return blake3(moduleBytes); }

std::string programItemTrailer(const ProgramKey &program, ProgramItem item, const Digest &setId) {
    std::string t = "eco-run-program-item=1\n";
    t += "program=" + program.hex() + "\n";
    t += std::string("item=") + eco::jit::programItemName(item) + "\n";
    t += "version=" + std::to_string(eco::jit::kProgramItemVersions[(unsigned)item]) + "\n";
    t += "set=" + (item == ProgramItem::Module ? std::string("-") : toHex(setId)) + "\n";
    return t;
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

namespace {

/// As `encodeHeader`, for a file whose content has been digested already. `payloadDigest` is the digest of the object
/// and the facts, in that order, and the sizes are theirs in bytes.
std::array<uint8_t, kHeaderBytes> encodeHeaderDigested(CachedKind kind, const Digest &key,
                                                       uint64_t objectSize, uint64_t factsSize,
                                                       const Digest &payloadDigest) {
    using namespace llvm::support::endian;
    std::array<uint8_t, kHeaderBytes> h{};
    std::memcpy(h.data(), kMagic, 8);
    write32le(h.data() + 8, kLayoutVersion);
    write32le(h.data() + 12, (uint32_t)kind);
    std::memcpy(h.data() + 16, key.data(), 32);
    write64le(h.data() + 48, objectSize);
    write64le(h.data() + 56, factsSize);
    std::memcpy(h.data() + 64, payloadDigest.data(), 32);
    const Digest hd = blake3(llvm::ArrayRef<uint8_t>(h.data(), 96));
    std::memcpy(h.data() + 96, hd.data(), 32);
    return h;
}

} // namespace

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
        kind != (uint32_t)CachedKind::HotUnit &&
        (kind < (uint32_t)CachedKind::ProgramModule || kind > (uint32_t)CachedKind::ProgramManifest) &&
        !isPartKind((CachedKind)kind))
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

/// Returns the number of bytes that `v`, a value of `ECO_RUN_CACHE_MAX_SIZE`, stands for, or `std::nullopt` if it is
/// malformed, less than 1 MiB, or too large for 64 bits. The form is a decimal number of at most 19 digits with an
/// optional `K`, `M` or `G`, in either case, for 2^10, 2^20 or 2^30.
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
    if (const char *p = std::getenv("ECO_RUN_CACHE_PROGRAM"); p && std::strcmp(p, "0") == 0)
        c.programEnabled = false;
    return c;
#endif
}

namespace {

/// Writes `line` to the report file `fd`, and does nothing if `fd` is negative. Errors are ignored, so the line may
/// be missing or cut short.
///
/// If the process has reached its limit on file sizes, the report just stops growing. The signal SIGXFSZ that the
/// system sends in that case is not delivered, although the process keeps its own setting for it, because the program
/// that eco-run runs may depend on it.
void writeLine(int fd, const std::string &line) {
#if !defined(_WIN32)
    if (fd < 0)
        return;
    sigset_t xfsz, old;
    sigemptyset(&xfsz);
    sigaddset(&xfsz, SIGXFSZ);
    pthread_sigmask(SIG_BLOCK, &xfsz, &old);
    // A signal can interrupt the write, which is then made again, and a short write is continued. The file is open
    // for appending, so the line stays in one piece among those of other processes unless a write was short.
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
        // Take back the SIGXFSZ that this write raised, before it is unblocked and delivered.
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

/// Returns one line of the report, ending with a newline. Its columns are separated by tabs: `event`, `kind`, `key`
/// in hex, `head`, `why`, `reason`, and `ms` with three decimals.
///
/// A null `key`, an empty `head` or `reason` and a negative `ms` are written as `-`. `head` and `reason` are escaped
/// by `escapeKeyValue`. The other texts are written as they are and must not hold tabs or newlines.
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

/// Opens the report for appending, creating it if needed, and returns its descriptor, which the caller must close.
/// Returns -1 if `ECO_RUN_CACHE_REPORT` is unset or empty, if the file cannot be opened, or on Windows.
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

std::optional<LastRunRecord> decodeLastRunRecord(llvm::StringRef text) {
    LastRunRecord out;
    llvm::SmallVector<llvm::StringRef, 0> lines;
    text.split(lines, '\n', -1, /*KeepEmpty=*/false);
    size_t at = 0;
    if (lines.size() < 3 || lines[0] != "eco-run-cache-last=1")
        return std::nullopt;
    llvm::StringRef e = lines[1];
    if (!e.consume_front("engine="))
        return std::nullopt;
    out.engineHex = e.str();
    llvm::StringRef n = lines[2];
    unsigned count;
    if (!n.consume_front("key-text-lines=") || n.getAsInteger(10, count) || count > lines.size() - 3)
        return std::nullopt;
    at = 3;
    for (unsigned k = 0; k < count; ++k)
        out.keyText.push_back(lines[at++].str());
    for (; at < lines.size(); ++at) {
        llvm::SmallVector<llvm::StringRef, 3> f;
        lines[at].split(f, ' ', 2);
        if (f.size() == 2 && f[0] == "program") {
            Digest d;
            if (!digestFromHex(f[1], d))
                return std::nullopt;
            out.program = f[1].str();
            continue;
        }
        LastRunRecord::Line l;
        if (f.size() != 3 || !kindFromName(f[0], l.kind))
            return std::nullopt;
        if (!digestFromHex(f[1], l.key))
            return std::nullopt;
        l.head = f[2].str();
        out.entries.push_back(std::move(l));
    }
    return out;
}

std::string profileIdFor(llvm::StringRef cwd, llvm::StringRef programName, llvm::StringRef canonicalInput) {
    return toHex(blake3((cwd + "\n" + programName + "\n" + canonicalInput).str()));
}

#if !defined(_WIN32)

// ========== The writer's state ==========

/// One piece of work for the writer. Which members are used depends on `kind`.
struct Job {
    /// `Store` writes an entry or a program item. `Touch` sets the modification time of an entry to now. `Linked`
    /// adds a line to the last-run record. `Publish` gives the module item that a `ModuleSink` has written its own
    /// name.
    enum Kind { Store, Touch, Linked, Publish } kind = Store;
    CachedKind ck = CachedKind::CodeUnit;
    /// The entry key or, for a program item, the item key.
    Digest key{};
    /// The unit's name, for messages and the last-run record, or, for a program item, the program key in hex.
    std::string head;
    /// The object to store, or null for a program item.
    std::unique_ptr<llvm::MemoryBuffer> object;
    /// The facts or, for a program item, its trailer.
    std::string facts;
    uint64_t bytes = 0;   ///< What this job adds to `queuedBytes`.
    /// For program items and parts only, and otherwise empty. `itemBytes` is the content to store, `rel` the path the
    /// file is to have, `setDir` the directory it goes in, and `tmp` the file that `Publish` renames. The paths are relative
    /// to the cache's directory.
    std::string itemBytes, rel, setDir, tmp;
};

/// Everything that a `Cache` shares with the reader and the writer.
///
/// `Cache::open` allocates it and it is never freed, so the threads can use it for as long as they run, even while
/// the process exits. Members for which no comment says otherwise are set by `Cache::open` and do not change after
/// it.
struct WriterState {
    /// The cache's directory, open for as long as the process runs.
    int dirFd = -1;
    /// `dir` is the absolute path of the cache's directory, for messages and for callers. The other paths here are
    /// relative to that directory.
    std::string dir, v1, buildDir, tmpDir, lastDir, recordPath, buildId;
    uint64_t maxBytes = kDefaultMaxBytes, partsMaxBytes = kPartsMaxBytes;
    bool verbose = false;
    /// The engine key: its digest in hex, its text, and the `env:` lines of the text.
    std::string engineHex, engineText, envLines;
    int reportFd = -1;   ///< The report, or -1.
    long pid = 0;
    unsigned euid = 0;
    WriterState *next = nullptr;   ///< The next state in the list that starts at `gStates`, or null in the last one.

    // The queue
    /// Guards `queue`, `queuedBytes`, `busy`, `profilePending` and `profileFlushNow`. The writer does not hold it
    /// while it works on files.
    std::mutex mu;
    /// Wakes the writer when there may be something to do, and `waitIdleForTest` and `flushProfileForTest` when the
    /// writer has become idle.
    std::condition_variable cv;
    /// Guarded by `mu`.
    std::deque<Job> queue;
    uint64_t queuedBytes = 0;   ///< The sum of `Job::bytes` over `queue`. Guarded by `mu`.
    bool busy = false;   ///< Whether the writer is working, on a job or otherwise. Guarded by `mu`.
    /// The size of `queue`, which can be read without `mu`. `mu` is held when it changes, but the change is not made
    /// at the same instant as that of `queue`.
    std::atomic<uint64_t> queuedJobs{0};
    /// Used by `ensureWriter`, which starts the writer when it is first needed.
    std::once_flag started;
    bool startFailed = false;   ///< Whether the writer could not be started. Set through `started`.

    std::atomic<bool> exiting{false};   ///< `Cache::processExiting` was called.
    std::atomic<bool> closed{false};   ///< The `Cache` was destroyed.
    /// Whether the keyed environment variables have been found to differ from those in the engine key. Never set back
    /// to false. Once it is true, no more objects, program items or run profiles are accepted for storing.
    std::atomic<bool> environmentChanged{false};

    // Counts, with the meaning of the members of `Counters` that have the same names
    std::atomic<uint64_t> hits{0}, speculativeHits{0}, tierHits{0}, misses{0}, stored{0}, storeFailed{0},
        storeSkipped{0}, dropped{0}, loadFailed{0}, evicted{0}, storeMicros{0}, evictMicros{0};
    std::atomic<bool> storedThisRun{false};   ///< Whether an entry has been stored.
    // Program items
    std::string progDir;   ///< The directory of this build's program sets.
    /// Counts, with the meaning of the members of `Counters` that have the same names.
    std::atomic<uint64_t> programHits{0}, programMisses{0}, programStored{0}, programEvicted{0};
    // Parts
    std::string partDir;   ///< The directory of this build's parts.
    std::atomic<uint64_t> partHits{0}, partMisses{0}, partStored{0}, partEvicted{0};
    std::atomic<uint64_t> partBytesQueued{0};   ///< The bytes of the parts that this run has accepted for storing.
    std::atomic<bool> partStoredThisRun{false};   ///< Whether a part has been stored.
    bool partsEvictedThisRun = false;   ///< Whether the parts have been trimmed. Used by the writer only.
    std::atomic<bool> programStoredThisRun{false};   ///< Whether a program item has been stored.
    bool programsEvictedThisRun = false;   ///< Whether `evictPrograms` has run. Used by the writer only.
    /// The program sets of which this run has read the module item or accepted an item for storing, as
    /// `<build ID>/<program key>`. They are not deleted to keep to the limit. Guarded by `usedMu`.
    std::set<std::string> usedPrograms;
    /// The device and inode numbers of the file that was last read for each program item, by its path. `loadFailed`
    /// deletes only that file. Guarded by `usedMu`.
    std::map<std::string, std::pair<uint64_t, uint64_t>> usedItems;

    /// Guards `used`, `usedPrograms`, `usedItems` and `recordProgram`.
    std::mutex usedMu;
    /// The entries that `markUsed` has noted, less those that `loadFailed` has taken out. They are not deleted to keep
    /// to the size limit. The value is the device and inode number of the file that `lookup` read, the only one that
    /// `loadFailed` deletes, or two zeros if there is none to delete. Guarded by `usedMu`.
    std::map<Digest, std::pair<uint64_t, uint64_t>> used;

    // Used by the writer only, except `recordProgram`
    bool stampTouched = false;   ///< Whether `touchStamp` has run.
    bool cleanedThisRun = false;   ///< Whether `cleanup` has run.
    bool evictedThisRun = false;   ///< Whether `evictToCap` has run.
    std::vector<std::string> recordLines;   ///< The object lines of this run's last-run record.
    /// The program key of this run in hex, for the last-run record, or empty. Guarded by `usedMu`.
    std::string recordProgram;
    bool recordDirty = false;   ///< Whether `recordLines` has changed since the record was written.
    int64_t recordWrittenMs = -1;   ///< When the record was written, by `steadyMillis`, or -1.

    // What `Cache::changedSettings` returns
    /// Guards `changed`.
    std::mutex changedMu;
    std::string changed;   ///< Empty until the reader has compared the engine keys.

    // What the reader has read. It is set once, together with `readerDone`, and not changed after that.
    /// Guards `lastRecord` and `runProf`. `readerDone` is set while it is held.
    std::mutex readerMu;
    /// Wakes threads that wait for `readerDone`.
    std::condition_variable readerCv;
    /// Whether the reader has finished with both files, or could not be started.
    std::atomic<bool> readerDone{false};
    std::shared_ptr<const LastRunRecord> lastRecord;   ///< Null if there is no valid record. Guarded by `readerMu`.
    /// Null if the run profile is off or the reader could not be started. Guarded by `readerMu`.
    std::shared_ptr<const RunProfileRead> runProf;
    // The run profile
    RunProfileMode profileMode = RunProfileMode::Off;
    std::string profilePath;   ///< Relative to the cache's directory, and set even if the profile is off.
    /// The latest snapshot, if it has not been written yet. Guarded by `mu`.
    std::optional<ProfileSnapshot> profilePending;
    /// Whether to write the next snapshot without waiting for the period to pass. Guarded by `mu`.
    bool profileFlushNow = false;
    /// When the writer last tried to write a snapshot, by `steadyMillis`, or -1. Used by the writer only.
    int64_t profileWrittenMs = -1;
    /// The content of the run profile as last written, so that writing the same again can be skipped. Used by the
    /// writer only.
    std::string profileLastBytes;
    /// Counts, with the meaning of the members of `Counters` that have the same names.
    std::atomic<uint64_t> profileWrites{0}, profileWriteFailed{0}, profileDropped{0};

#ifdef ECO_RUN_CACHE_TESTING
    /// What the functions `setTestHookBeforeUnlink` and `setTestHookBeforeWrite` were given.
    std::function<void()> hookBeforeUnlink, hookBeforeWrite;
#endif

    /// Returns whether the threads should stop.
    bool stopping() const {
        return exiting.load(std::memory_order_acquire) || closed.load(std::memory_order_acquire);
    }
    /// Writes a line made by `reportLine` from the same arguments to the report, if there is one. May be called on
    /// any thread.
    void report(const char *event, const char *kind, const Digest *key, llvm::StringRef head,
                const char *why, llvm::StringRef reason, double ms) {
        if (reportFd >= 0)
            writeLine(reportFd, reportLine(event, kind, key, head, why, reason, ms));
    }
    /// Returns the directory of the program set of `key`, relative to the cache's directory.
    std::string setRel(const ProgramKey &key) const { return progDir + "/" + key.hex(); }
    /// Returns the path of `item` of `key`, relative to the cache's directory.
    std::string itemRel(const ProgramKey &key, ProgramItem item) const {
        return setRel(key) + "/" + eco::jit::programItemName(item) + ".p";
    }
    /// Notes that this run uses the program set of `key`. Locks `usedMu`.
    void markProgramUsed(const ProgramKey &key) {
        std::lock_guard<std::mutex> lock(usedMu);
        usedPrograms.insert(buildId + "/" + key.hex());
    }
    /// Returns the path of the entry with the key `key`, relative to the cache's directory.
    std::string entryRel(const Digest &key) const {
        const std::string hex = toHex(key);
        return buildDir + "/" + hex.substr(0, 2) + "/" + hex + ".o";
    }
    /// Returns the directory of the part with the key `key`, relative to the cache's directory.
    std::string partShard(const Digest &key) const { return partDir + "/" + toHex(key).substr(0, 2); }
    /// Returns the path of the part with the key `key`, relative to the cache's directory.
    std::string partRel(const Digest &key) const { return partShard(key) + "/" + toHex(key) + ".l"; }
    /// Notes that this run uses the entry with the key `key`, replacing what was noted for it. `dev` and `ino` are
    /// the numbers of the file that was read, or zeros. Locks `usedMu`.
    void markUsed(const Digest &key, uint64_t dev, uint64_t ino) {
        std::lock_guard<std::mutex> lock(usedMu);
        used[key] = {dev, ino};
    }
    /// Returns whether `markUsed` has been called for `key`, and `Cache::loadFailed` not after it. Locks `usedMu`.
    bool isUsed(const Digest &key) {
        std::lock_guard<std::mutex> lock(usedMu);
        return used.count(key) != 0;
    }
};

namespace {

/// The list of the states that `registerState` was given, newest first. States are never taken out. The pointer needs
/// no destructor, so it can still be read while the process exits.
std::atomic<WriterState *> gStates{nullptr};

/// Adds `s` to `gStates`. May be called on any thread, once for each state.
void registerState(WriterState *s) {
    WriterState *head = gStates.load();
    do {
        s->next = head;
    } while (!gStates.compare_exchange_weak(head, s));
}

/// Returns the time in seconds since 1970, for comparing with the modification times of files.
int64_t nowSeconds() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec;
}

/// Returns the modification time in `st`, in seconds since 1970.
int64_t mtimeSeconds(const struct stat &st) {
#if defined(__APPLE__)
    return st.st_mtimespec.tv_sec;
#else
    return st.st_mtim.tv_sec;
#endif
}

/// Reads exactly `n` bytes at the offset `off` of `fd` into `buf`. Returns false on an error or if the file is too
/// short; `buf` may then be partly filled.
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

/// Writes `n` bytes from `buf` to `fd`. Returns false, with the reason in `errno`, if not all of them could be
/// written.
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

/// Creates the directory `path`, accessible only to the user, unless a directory is there already, whose mode is then
/// left as it is. Its parent must exist. Returns the reason for a failure, or an empty string. A symbolic link does
/// not count as a directory.
std::string makePrivateDir(const std::string &path) {
    if (::mkdir(path.c_str(), 0700) == 0) {
        // The umask can have taken bits away from the mode.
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

/// Creates the directory `path` and those above it that are missing, each accessible only to the user. Returns the
/// reason for a failure, or an empty string. Symbolic links to directories are followed.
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

/// As `makePrivateDir`, for the path `rel` relative to the open directory `dfd`.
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

/// Returns 16 lowercase hex digits made from 64 random bits. If the system gives none, they come from the clock and
/// an address and are not random. The result only helps to find an unused file name, so it need not be hard to guess.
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
    if (got < sizeof b) {   // getrandom failed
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

/// Lowers the priority of the calling thread, on Linux only, so that it gives way to those that run the program.
void lowerPriority() {
#if defined(__linux__)
    (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}

/// Runs `fn(arg)` on a new thread that nobody has to join, and returns whether it could be created.
///
/// All signals are blocked on that thread, so it never runs one of the program's signal handlers. A write beyond the
/// limit on file sizes then fails there with an error instead of ending the process.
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

/// Sets `st` to the attributes of `rel`, relative to the open directory `dfd`, and returns whether that worked. If
/// `rel` is a symbolic link, they are those of the link. After a failure the content of `st` is unspecified.
bool lstatAt(int dfd, const std::string &rel, struct stat &st) {
    return ::fstatat(dfd, rel.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
}

/// Deletes `rel`, relative to the open directory `dfd`, if it is the file with the device and inode numbers `dev` and
/// `ino`. Returns whether it was deleted. Another process could still replace the file between the check and the
/// deletion.
bool unlinkIfSame(int dfd, const std::string &rel, uint64_t dev, uint64_t ino) {
    struct stat st;
    if (!lstatAt(dfd, rel, st))
        return false;
    if ((uint64_t)st.st_dev != dev || (uint64_t)st.st_ino != ino)
        return false;
    return ::unlinkat(dfd, rel.c_str(), 0) == 0;
}

/// Opens `rel`, relative to the open directory `dfd`, for reading. Returns the descriptor, or -1 with the reason in
/// `errno`.
///
/// Fails if `rel` is a symbolic link. Does not wait on a FIFO or a device, so the caller must check that it has a
/// regular file.
int openReadAt(int dfd, const std::string &rel) {
    return ::openat(dfd, rel.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
}

// ========== The writer ==========

/// Sets the modification time of this build's stamp file to now, creating the file if needed. `cleanup` in another
/// build of eco-run spares this build's files while the stamp is recent. A run calls this only once, so a long run can
/// lose that protection.
void touchStamp(WriterState &s) {
    const std::string stamp = s.buildDir + "/stamp";
    int fd = ::openat(s.dirFd, stamp.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK,
                      0600);
    if (fd >= 0)
        ::close(fd);
    ::utimensat(s.dirFd, stamp.c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
}

/// Gives the temporary file `tmp` the name `rel`, after creating the missing ones of the directories `dirs`, which are
/// `rel`'s own and the ones above it, outermost first. All are relative to the open directory `dfd`. Returns whether that
/// worked; if not, the reason is in `errno`.
///
/// Another process that evicts entries deletes a directory that it finds empty, also between the creation here and the
/// renaming. Then both are done again, a few times at most.
bool renameInto(int dfd, const std::string &tmp, const std::string &rel, llvm::ArrayRef<const std::string *> dirs) {
    constexpr int kAttempts = 5;
    for (int attempt = 1;; ++attempt) {
        for (const std::string *d : dirs)
            if (::mkdirat(dfd, d->c_str(), 0700) == 0)
                ::fchmodat(dfd, d->c_str(), 0700, 0);
        if (::renameat(dfd, tmp.c_str(), dfd, rel.c_str()) == 0)
            return true;
        if (errno != ENOENT || attempt == kAttempts)
            return false;
    }
}

/// Writes the entry, program item or part of `job`, a `Store` job, and counts and reports it or the failure. The file is
/// written under a temporary name and then renamed, replacing a file that has the name already.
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
    const bool item = !job.rel.empty();
    llvm::ArrayRef<uint8_t> object =
        item ? llvm::arrayRefFromStringRef(job.itemBytes)
             : llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(job.object->getBufferStart()),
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
    if (item) {
        const bool part = isPartKind(job.ck);
        if (!renameInto(s.dirFd, tmp, job.rel, {part ? &s.partDir : &s.progDir, &job.setDir}))
            return fail(tmp, "rename", errno);
        (part ? s.partStored : s.programStored).fetch_add(1);
        (part ? s.partStoredThisRun : s.programStoredThisRun).store(true);
    } else {
        const std::string shard = s.buildDir + "/" + hex.substr(0, 2);
        if (!renameInto(s.dirFd, tmp, s.entryRel(job.key), {&shard}))
            return fail(tmp, "rename", errno);
        s.markUsed(job.key, 0, 0);
        s.stored.fetch_add(1);
        s.storedThisRun.store(true);
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    s.storeMicros.fetch_add((uint64_t)us);
    s.report("store", kindName(job.ck), &job.key, job.head, "-",
             std::to_string(header.size() + object.size() + facts.size()) + " bytes",
             (double)us / 1000.0);
}

/// Writes this run's last-run record in place of the old one. If that fails, `recordDirty` stays set, so that the
/// writer tries again.
void writeRecord(WriterState &s) {
    std::string text = "eco-run-cache-last=1\n";
    text += "engine=" + s.engineHex + "\n";
    size_t lines = 0;
    for (char c : s.engineText)
        lines += c == '\n';
    text += "key-text-lines=" + std::to_string(lines) + "\n";
    text += s.engineText;
    {
        std::lock_guard<std::mutex> lock(s.usedMu);
        if (!s.recordProgram.empty())
            text += "program " + s.recordProgram + "\n";
    }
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

/// Writes the run profile if a snapshot is waiting and `kProfileSnapshotPeriod` has passed since the last attempt, or
/// `profileFlushNow` is set.
///
/// What is written is the profile as the reader found it, merged with the snapshot, so a later snapshot of the run
/// replaces the effect of an earlier one. Nothing is written if the result is what was written last. If the keyed
/// environment variables have been found to have changed, the snapshot is dropped. A snapshot whose writing fails is
/// not tried again.
void writeProfileIfDue(WriterState &s) {
    std::optional<ProfileSnapshot> snap;
    {
        std::lock_guard<std::mutex> lock(s.mu);
        if (!s.profilePending)
            return;
        if (s.environmentChanged.load()) {
            s.profilePending.reset();
            return;
        }
        const bool due = s.profileFlushNow || s.profileWrittenMs < 0 ||
                         steadyMillis() - s.profileWrittenMs >= kProfileSnapshotPeriod.count();
        if (!due)
            return;
        snap = std::move(s.profilePending);
        s.profilePending.reset();
        s.profileFlushNow = false;
    }
    std::shared_ptr<const RunProfileRead> read;
    {
        std::lock_guard<std::mutex> lock(s.readerMu);
        read = s.runProf;
    }
    // An exception to the rule in the file comment, not to be copied: this object can be destroyed while the process
    // exits and the writer still uses it.
    static const RunProfile kEmpty;
    const RunProfile &base = read && read->profile ? *read->profile : kEmpty;
    const auto t0 = std::chrono::steady_clock::now();
    const RunProfile merged = mergeRunProfile(base, s.engineHex, *snap, nowSeconds());
    std::string text = encodeRunProfile(merged, s.engineHex);
    s.profileWrittenMs = steadyMillis();
    if (text == s.profileLastBytes)
        return;
    const std::string tmp = s.tmpDir + "/" + std::to_string(s.pid) + "-" + randomHex16() + ".tmp";
    int fd = ::openat(s.dirFd, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                      0600);
    bool ok = fd >= 0;
    int err = ok ? 0 : errno;
    if (ok) {
        ok = writeAll(fd, text.data(), text.size());
        if (!ok)
            err = errno;
        if (::close(fd) != 0 && ok) {
            ok = false;
            err = errno;
        }
        if (ok && ::renameat(s.dirFd, tmp.c_str(), s.dirFd, s.profilePath.c_str()) != 0) {
            ok = false;
            err = errno;
        }
        if (!ok)
            ::unlinkat(s.dirFd, tmp.c_str(), 0);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!ok) {
        s.profileWriteFailed.fetch_add(1);
        s.report("runprof-write-failed", "-", nullptr, "", "-", std::strerror(err), ms);
        return;
    }
    s.profileWrites.fetch_add(1);
    const ProfileSection *own = merged.section(s.engineHex);
    s.report("runprof-write", "-", nullptr, "", "-",
             std::to_string(own ? own->records.size() : 0) + " records, " + std::to_string(text.size()) +
                 " bytes",
             ms);
    s.profileLastBytes = std::move(text);
}

/// Deletes temporary files, last-run records and run profiles that are too old, and run profiles beyond the newest
/// `kProfileFilesMax`. This run's own profile is kept. Also deletes files of other builds of eco-run whose stamp file
/// is older than `kOtherBuildAgeSeconds`, until about `kOtherBuildUnlinksPerRun` files are deleted; a later run goes
/// on with the rest. Returns early if the threads are to stop.
void cleanup(WriterState &s);
/// If the entries of all builds together take more space on disk than `maxBytes`, deletes the least recently used
/// ones until they take at most nine tenths of it. Entries that this run has used are kept. Then removes the
/// directories for entries that are empty. Returns early if the threads are to stop.
///
/// The files looked at have names that end in `ext` and are in the directories under `sub` of each build's directory.
/// `maxBytes` is their limit, and `count` counts those deleted.
void evictToCap(WriterState &s, const std::string &sub, const char *ext, uint64_t maxBytes,
                std::atomic<uint64_t> &count);
/// Deletes the least recently used program sets of all builds until at most `kProgramSetsMax` are left. Sets that
/// this run has used are kept, even if they alone are more. Returns early if the threads are to stop.
void evictPrograms(WriterState &s);

/// Does `job`. Before the first job of the run it also brings the build's stamp file up to date.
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
        ::utimensat(s.dirFd, (job.rel.empty() ? s.entryRel(job.key) : job.rel).c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
        break;
    case Job::Publish: {
        if (!renameInto(s.dirFd, job.tmp, job.rel, {&s.progDir, &job.setDir})) {
            const int err = errno;
            ::unlinkat(s.dirFd, job.tmp.c_str(), 0);
            s.storeFailed.fetch_add(1);
            s.report("store-failed", kindName(job.ck), &job.key, job.head, "-",
                     std::string("rename: ") + std::strerror(err), -1);
            break;
        }
        s.programStored.fetch_add(1);
        s.programStoredThisRun.store(true);
        s.report("store", kindName(job.ck), &job.key, job.head, "-", "streamed", -1);
        break;
    }
    case Job::Linked:
        s.recordLines.push_back(std::string(kindName(job.ck)) + " " + toHex(job.key) + " " +
                                escapeKeyValue(job.head));
        s.recordDirty = true;
        break;
    }
}

/// The writer's main function. `arg` is the `WriterState`. Does the jobs in the queue in order, and the rest of the
/// writer's work when the queue is empty, until the threads are to stop. Always returns null.
void *writerMain(void *arg) {
    WriterState &s = *static_cast<WriterState *>(arg);
    lowerPriority();
    std::unique_lock<std::mutex> lock(s.mu);
    for (;;) {
        if (s.stopping())
            return nullptr;   // what is left in the queue is dropped
        if (s.queue.empty()) {
            // The queue is empty, so there is time for the other work. `busy` stays set until it is done, so that a
            // test that waits for the writer also waits for this. `cleanup` runs whether or not anything has been
            // stored.
            s.busy = true;
            lock.unlock();
            // The reader must have read the old record and the old profile before they are replaced. Until then they
            // are kept for the next time the queue is empty.
            if (s.readerDone.load(std::memory_order_acquire)) {
                if (s.recordDirty &&
                    (s.recordWrittenMs < 0 || steadyMillis() - s.recordWrittenMs >= 1000))
                    writeRecord(s);
                writeProfileIfDue(s);
            }
            if (!s.cleanedThisRun && !s.stopping()) {
                s.cleanedThisRun = true;
                cleanup(s);
            }
            if (!s.evictedThisRun && s.storedThisRun.load() && !s.stopping()) {
                s.evictedThisRun = true;
                evictToCap(s, "", ".o", s.maxBytes, s.evicted);
            }
            if (!s.partsEvictedThisRun && s.partStoredThisRun.load() && !s.stopping()) {
                s.partsEvictedThisRun = true;
                evictToCap(s, "/parts", ".l", s.partsMaxBytes, s.partEvicted);
            }
            if (!s.programsEvictedThisRun && s.programStoredThisRun.load() && !s.stopping()) {
                s.programsEvictedThisRun = true;
                evictPrograms(s);
            }
            lock.lock();
            if (!s.queue.empty())
                continue;
            s.busy = false;
            s.cv.notify_all();
            if (!s.stopping())
                // Wakes up without a signal too, because the record and the profile may have to wait for their time.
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
            if (job.kind == Job::Store || job.kind == Job::Publish)
                s.dropped.fetch_add(1);
            if (job.kind == Job::Publish)
                ::unlinkat(s.dirFd, job.tmp.c_str(), 0);
            return nullptr;
        }
        runJob(s, job);
        job = Job();   // frees the object without holding the lock
        lock.lock();
    }
}

/// Starts the writer if this is the first call for `s`. Returns whether it could be started, then or earlier. May be
/// called on any thread.
bool ensureWriter(WriterState &s) {
    std::call_once(s.started, [&s] {
        s.startFailed = !startDetached(&writerMain, &s);
    });
    return !s.startFailed;
}

/// Adds `job` to the writer's queue, starting the writer if needed. If there is no writer the job is lost, and only a
/// `Store` job is then counted and reported as failed. The temporary file of a lost `Publish` job is left behind.
void enqueue(WriterState &s, Job job) {
    ensureWriter(s);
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

// ========== Cleaning ==========

/// Closes the directory stream `d`, if it is not null, when it is destroyed. Must not be copied, since the copy would
/// close the stream again.
struct DirCloser {
    DIR *d;
    ~DirCloser() {
        if (d)
            ::closedir(d);
    }
};

/// Returns the names in the directory `rel`, relative to the open directory `dfd`, without `.` and `..` and in no
/// particular order. The result is empty if `rel` cannot be read or is a symbolic link.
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

/// Deletes the program items in the directory `rel`, and then the directory if nothing else is in it. Returns the
/// number of files deleted.
unsigned removeProgramSet(WriterState &s, const std::string &rel) {
    unsigned removed = 0;
    struct stat st;
    for (unsigned i = 0; i < eco::jit::kProgramItemCount; ++i) {
        const std::string p = rel + "/" + eco::jit::programItemName((ProgramItem)i) + ".p";
        if (lstatAt(s.dirFd, p, st) && !S_ISDIR(st.st_mode) && ::unlinkat(s.dirFd, p.c_str(), 0) == 0)
            ++removed;
    }
    ::unlinkat(s.dirFd, rel.c_str(), AT_REMOVEDIR);   // fails if other files are there
    return removed;
}

// Only names of the forms the cache uses are touched, so other files in the directory survive.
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
    // Run profiles: first those that are too old, then all but the newest
    {
        std::vector<std::pair<int64_t, std::string>> profs;   // modification time and name
        const std::string own = llvm::StringRef(s.profilePath).rsplit('/').second.str();
        for (const std::string &n : listDir(s.dirFd, s.lastDir)) {
            if (s.stopping())
                return;
            const std::string p = s.lastDir + "/" + n;
            if (!isKeyName(n, ".prof") || !lstatAt(s.dirFd, p, st) || !S_ISREG(st.st_mode))
                continue;
            if (n != own && now - mtimeSeconds(st) > kProfileMaxAgeSeconds) {
                if (::unlinkat(s.dirFd, p.c_str(), 0) == 0)
                    s.report("evict", "-", nullptr, n, "-", "runprof", -1);
                continue;
            }
            profs.emplace_back(mtimeSeconds(st), n);
        }
        if (profs.size() > kProfileFilesMax) {
            std::sort(profs.begin(), profs.end(), [](const auto &a, const auto &b) {
                return a.first != b.first ? a.first > b.first : a.second < b.second;
            });
            for (size_t i = kProfileFilesMax; i < profs.size(); ++i) {
                if (profs[i].second == own)
                    continue;
                if (::unlinkat(s.dirFd, (s.lastDir + "/" + profs[i].second).c_str(), 0) == 0)
                    s.report("evict", "-", nullptr, profs[i].second, "-", "runprof", -1);
            }
        }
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
        // Without a stamp file, the time of the build's directory has to do.
        struct stat stamp;
        const int64_t age = now - mtimeSeconds(lstatAt(s.dirFd, tree + "/stamp", stamp) &&
                                                       S_ISREG(stamp.st_mode)
                                                   ? stamp
                                                   : st);
        if (age <= kOtherBuildAgeSeconds)
            continue;
        unsigned removed = 0;
        bool complete = true;
        // The program sets first, then the entries
        for (const std::string &set : listDir(s.dirFd, tree + "/prog")) {
            if (s.stopping())
                return;
            if (unlinks >= kOtherBuildUnlinksPerRun) {
                complete = false;
                break;
            }
            if (isKeyName(set, ""))
                unlinks += removeProgramSet(s, tree + "/prog/" + set);
        }
        if (complete)
            ::unlinkat(s.dirFd, (tree + "/prog").c_str(), AT_REMOVEDIR);   // fails if other files are there
        // Deletes the files whose names end in `ext` in the directories under `dir`. Returns false if the threads are to
        // stop.
        auto removeShards = [&](const std::string &dir, const char *ext) {
            for (const std::string &shard : listDir(s.dirFd, dir)) {
                if (!isShardName(shard))
                    continue;
                const std::string sp = dir + "/" + shard;
                for (const std::string &e : listDir(s.dirFd, sp)) {
                    if (s.stopping())
                        return false;
                    if (!isKeyName(e, ext))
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
                ::unlinkat(s.dirFd, sp.c_str(), AT_REMOVEDIR);   // fails if files are left
                if (!complete)
                    break;
            }
            return true;
        };
        if (complete && !removeShards(tree + "/parts", ".l"))
            return;
        if (complete)
            ::unlinkat(s.dirFd, (tree + "/parts").c_str(), AT_REMOVEDIR);   // fails if other files are there
        if (complete && !removeShards(tree, ".o"))
            return;
        if (complete) {
            ::unlinkat(s.dirFd, (tree + "/stamp").c_str(), 0);
            ::unlinkat(s.dirFd, tree.c_str(), AT_REMOVEDIR);   // fails if other files are there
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

// Sizes are counted in disk blocks. If there are too many entries to look at, or it takes too long, only those found
// so far count towards the total and can be deleted.
void evictToCap(WriterState &s, const std::string &sub, const char *ext, uint64_t maxBytes,
                std::atomic<uint64_t> &count) {
    const auto t0 = std::chrono::steady_clock::now();
    struct stat st;
    struct Entry {
        int64_t mtime;
        std::string name, path;
        uint64_t bytes;
        bool own;   ///< Whether it belongs to this build.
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
        const std::string tree = s.v1 + "/" + id + sub;
        for (const std::string &shard : listDir(s.dirFd, tree)) {
            if (s.stopping())
                return;
            if (!isShardName(shard))
                continue;
            const std::string sp = tree + "/" + shard;
            for (const std::string &e : listDir(s.dirFd, sp)) {
                if (!isKeyName(e, ext))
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
    if (total > maxBytes) {
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
            return a.mtime != b.mtime ? a.mtime < b.mtime : a.path < b.path;
        });
        const uint64_t target = maxBytes / 10 * 9;
        for (const Entry &e : entries) {
            if (total <= target || s.stopping())
                break;
            Digest key;
            if (!digestFromHex(llvm::StringRef(e.name).drop_back(2), key) || (e.own && s.isUsed(key)))
                continue;
            if (::unlinkat(s.dirFd, e.path.c_str(), 0) == 0) {
                total -= e.bytes;
                count.fetch_add(1);
                s.report("evict", "-", &key, "", "-", "cap", -1);
            }
        }
    }
    for (const std::string &id : trees) {
        const std::string tree = s.v1 + "/" + id + sub;
        for (const std::string &shard : listDir(s.dirFd, tree))
            if (isShardName(shard))
                ::unlinkat(s.dirFd, (tree + "/" + shard).c_str(), AT_REMOVEDIR);   // fails unless empty
    }
    s.evictMicros.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count());
}

// A set was last used at the newest modification time of its directory and files: `Cache::loadModule` sets that of
// the directory.
void evictPrograms(WriterState &s) {
    const auto t0 = std::chrono::steady_clock::now();
    struct Set {
        int64_t mtime;
        std::string rel, id;
    };
    std::vector<Set> sets;
    struct stat st;
    for (const std::string &id : listDir(s.dirFd, s.v1)) {
        if (!isBuildIdName(id))
            continue;
        const std::string prog = s.v1 + "/" + id + "/prog";
        for (const std::string &set : listDir(s.dirFd, prog)) {
            if (s.stopping())
                return;
            const std::string rel = prog + "/" + set;
            if (!isKeyName(set, "") || !lstatAt(s.dirFd, rel, st) || !S_ISDIR(st.st_mode))
                continue;
            int64_t newest = mtimeSeconds(st);
            for (const std::string &f : listDir(s.dirFd, rel)) {
                struct stat fs;
                if (lstatAt(s.dirFd, rel + "/" + f, fs))
                    newest = std::max(newest, mtimeSeconds(fs));
            }
            sets.push_back({newest, rel, id + "/" + set});
        }
    }
    std::sort(sets.begin(), sets.end(), [](const Set &a, const Set &b) {
        return a.mtime != b.mtime ? a.mtime > b.mtime : a.rel < b.rel;
    });
    std::set<std::string> used;
    {
        std::lock_guard<std::mutex> lock(s.usedMu);
        used = s.usedPrograms;
    }
    // The sets in use count towards the limit first, and the newest of the others fill what is left.
    unsigned kept = 0;
    for (const Set &set : sets)
        if (used.count(set.id))
            ++kept;
    for (const Set &set : sets) {
        if (s.stopping())
            break;
        if (used.count(set.id))
            continue;
        if (kept < eco::jit::kProgramSetsMax) {
            ++kept;
            continue;
        }
        removeProgramSet(s, set.rel);
        s.programEvicted.fetch_add(1);
        s.report("evict", "-", nullptr, set.id, "-", "program set", -1);
    }
    s.evictMicros.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count());
}

// ========== The reader ==========

/// A shorter name for the last-run record.
using Record = LastRunRecord;

/// Sets `out` to the content of the file `rel`, relative to the open directory `dfd`, and returns whether that
/// worked.
///
/// It fails if the file is missing, is not a regular file, is larger than `maxBytes` or cannot be read, and, with
/// `privateOnly`, if it does not satisfy `privateOk` for the user. `why`, if not null, is then set to the reason, or
/// to an empty string if the file is missing. After a failed read `out` holds unspecified bytes.
bool readSmallFile(int dfd, const std::string &rel, uint64_t maxBytes, bool privateOnly,
                   std::string &out, std::string *why = nullptr) {
    int fd = openReadAt(dfd, rel);
    if (fd < 0) {
        if (why)
            *why = errno == ENOENT ? "" : std::string("open: ") + std::strerror(errno);
        return false;
    }
    struct stat st;
    auto fail = [&](const char *w) {
        ::close(fd);
        if (why)
            *why = w;
        return false;
    };
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        return fail("not a regular file");
    if ((uint64_t)st.st_size > maxBytes)
        return fail("too large");
    if (privateOnly && !privateOk((unsigned)st.st_uid, (unsigned)st.st_mode, (unsigned)::geteuid()))
        return fail("not private (owner or mode)");
    out.assign((size_t)st.st_size, '\0');
    const bool ok = out.empty() || preadAll(fd, out.data(), out.size(), 0);
    ::close(fd);
    if (!ok && why)
        *why = "read failed";
    return ok;
}

/// Sets `out` to the last-run record in the file `rel`, relative to the open directory `dfd`. Returns false, with
/// `out` unchanged, if the file is missing, cannot be read, is larger than `kRecordMaxBytes` or is malformed.
bool readRecord(int dfd, const std::string &rel, Record &out) {
    std::string text;
    if (!readSmallFile(dfd, rel, kRecordMaxBytes, /*privateOnly=*/false, text))
        return false;
    std::optional<Record> r = decodeLastRunRecord(text);
    if (!r)
        return false;
    out = std::move(*r);
    return true;
}

/// Returns the names of the lines that differ between two texts of engine keys, separated by ", ". The name is the
/// part of a line before the first `=`. `old` holds the lines of the old text. Names in the new text come first, in
/// its order, and then those that only the old one has.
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

#ifdef ECO_RUN_CACHE_TESTING
/// Guards `gReaderHold`.
std::mutex gReaderHoldMu;
/// What `Cache::setTestReaderHold` was given. Guarded by `gReaderHoldMu`.
std::function<void()> gReaderHold;
#endif

/// Reads the run profile and reports what was found. Never returns null: if there is no usable profile, `profile` is
/// null in the result, and `ignored` gives the reason unless the file is simply missing.
std::shared_ptr<const RunProfileRead> readRunProfile(WriterState &s) {
    auto out = std::make_shared<RunProfileRead>();
    out->engine = s.engineHex;
    std::string bytes, why;
    if (!readSmallFile(s.dirFd, s.profilePath, kProfileMaxBytes, /*privateOnly=*/true, bytes, &why)) {
        out->ignored = why;
    } else {
        llvm::Expected<RunProfile> p = decodeRunProfile(bytes);
        if (p)
            out->profile = std::make_shared<const RunProfile>(std::move(*p));
        else
            out->ignored = llvm::toString(p.takeError());
    }
    if (out->profile) {
        const ProfileSection *own = out->own();
        s.report("runprof-read", "-", nullptr, "", "-",
                 std::to_string(own ? own->records.size() : 0) + " records of " +
                     std::to_string(own ? own->runs : 0) + " runs, " +
                     std::to_string(out->profile->sections.size()) + " sections",
                 -1);
    } else if (!out->ignored.empty()) {
        s.report("runprof-ignored", "-", nullptr, "", "-", out->ignored, -1);
    }
    return out;
}

/// The reader's main function. `arg` is the `WriterState`. Reads the last-run record and, unless it is turned off,
/// the run profile, and makes them available. Then, if there is a record with this run's engine key, it asks the
/// system to read ahead the entries that the record names and the items of its program except `TierFacts`, for at
/// most about `kPrefetchMaxMillis`. If the record has another engine key, it works out which settings changed
/// instead. Always returns null.
void *readerMain(void *arg) {
    WriterState &s = *static_cast<WriterState *>(arg);
    lowerPriority();
#ifdef ECO_RUN_CACHE_TESTING
    {
        std::function<void()> hold;
        {
            std::lock_guard<std::mutex> lock(gReaderHoldMu);
            hold = gReaderHold;
        }
        if (hold)
            hold();
    }
#endif
    auto rec = std::make_shared<Record>();
    const bool haveRecord = readRecord(s.dirFd, s.recordPath, *rec);
    std::shared_ptr<const RunProfileRead> prof;
    if (s.profileMode != RunProfileMode::Off)
        prof = readRunProfile(s);
    {
        std::lock_guard<std::mutex> lock(s.readerMu);
        if (haveRecord)
            s.lastRecord = rec;
        s.runProf = std::move(prof);
        s.readerDone.store(true, std::memory_order_release);
    }
    s.readerCv.notify_all();
    s.cv.notify_all();   // the writer may have put off a record or profile until now
    if (!haveRecord)
        return nullptr;
    const Record &r = *rec;
    if (r.engineHex != s.engineHex) {
        std::string names = changedNames(r.keyText, s.engineText);
        std::lock_guard<std::mutex> lock(s.changedMu);
        s.changed = std::move(names);
        return nullptr;
    }
    const int64_t t0 = steadyMillis();
    uint64_t n = 0;
    // The program items come first, because they are needed first.
    std::vector<std::string> paths;
    if (!r.program.empty())
        for (ProgramItem item : {ProgramItem::Module, ProgramItem::Plan, ProgramItem::Facts,
                                 ProgramItem::Externs, ProgramItem::Manifest})
            paths.push_back(s.progDir + "/" + r.program + "/" + eco::jit::programItemName(item) + ".p");
    for (const Record::Line &l : r.entries)
        paths.push_back(s.entryRel(l.key));
    for (const std::string &path : paths) {
        if (s.stopping() || steadyMillis() - t0 > kPrefetchMaxMillis)
            break;
        int fd = openReadAt(s.dirFd, path);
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
        // Counts the files tried, whether or not they exist.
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
    // Opened once and checked through the descriptor, so that what was checked is also what is used later. A symbolic
    // link to the directory is allowed.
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
    auto *s = new WriterState();   // never freed once a thread has seen it
    s->dirFd = dirFd;
    s->dir = cfg.dir;
    s->v1 = "v1";
    s->buildId = buildId.str();
    s->buildDir = s->v1 + "/" + s->buildId;
    s->tmpDir = s->v1 + "/tmp";
    s->lastDir = s->v1 + "/last";
    s->progDir = s->buildDir + "/prog";
    s->partDir = s->buildDir + "/parts";
    s->maxBytes = cfg.maxBytes;
    s->partsMaxBytes = cfg.partsMaxBytes;
    s->verbose = cfg.verbose;
    s->engineHex = engine.hex();
    s->engineText = engine.text;
    s->envLines = engine.envLines;
    s->pid = (long)::getpid();
    s->euid = (unsigned)::geteuid();
    for (const std::string *d : {&s->v1, &s->buildDir, &s->tmpDir, &s->lastDir}) {
        if (std::string err = makePrivateDirAt(dirFd, *d); !err.empty()) {
            delete s;   // no thread has seen it yet
            return refuse("cache dir " + cfg.dir + ": " + err);
        }
    }
    // The record's name is a digest of the current directory and the program's name.
    llvm::SmallString<256> cwd;
    if (llvm::sys::fs::current_path(cwd))
        cwd = "?";
    s->recordPath = s->lastDir + "/" + toHex(blake3((cwd + "\n" + programName).str())) + ".run";
    // The profile's name also covers the path of the input file. If there is none, or it cannot be resolved, the
    // profile has the record's name.
    s->profileMode = cfg.profileMode;
    {
        llvm::SmallString<256> canon;
        std::string id;
        if (!cfg.inputPath.empty() && !llvm::sys::fs::real_path(cfg.inputPath, canon))
            id = profileIdFor(cwd, programName, canon);
        else
            id = toHex(blake3((cwd + "\n" + programName).str()));
        s->profilePath = s->lastDir + "/" + id + ".prof";
    }
    s->reportFd = openReportFile();
    registerState(s);
    auto c = std::unique_ptr<Cache>(new Cache());
    c->state_ = s;
    c->engine_ = engine;
    c->programEnabled_ = cfg.programEnabled;
    // Without the thread, mark both files as read, so that nobody waits for them.
    if (!startDetached(&readerMain, s)) {
        std::lock_guard<std::mutex> lock(s->readerMu);
        s->readerDone.store(true, std::memory_order_release);
    }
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
    // `entryKey` uses only the digest of the engine key.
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
    // Deletes the file only if the name still stands for the one that was checked.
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
    // The object and the facts have at least one byte each.
    if (size < kHeaderBytes + 2)
        return reject("size");
    if (size > s.maxBytes) {
        // It may be valid for a run with a larger limit, so it is left alone.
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
    // An object that is to be stored is noted when that is done.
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
    // Lowering reads variables of the environment while it runs. If a keyed one has changed since the engine key was
    // computed, the object may not be what its key promises.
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

// ========== Program items ==========

namespace {

/// Returns whether the keyed environment variables are still those in the engine key. Once they have been found to
/// differ, it returns false for the rest of the run, even if they change back.
bool environmentUnchanged(WriterState &s) {
    if (!s.environmentChanged.load(std::memory_order_relaxed)) {
        KeyedEnvironment now = keyedEnvironment(processEnvironment());
        if (!now.bypass.empty() || now.lines != s.envLines)
            s.environmentChanged.store(true, std::memory_order_relaxed);
    }
    return !s.environmentChanged.load(std::memory_order_relaxed);
}

/// What `readChecked` read from a file, or the reason why it did not.
struct CheckedFile {
    std::unique_ptr<llvm::MemoryBuffer> bytes;   ///< Null if the file is missing or was rejected.
    std::string reason;                          ///< Why `bytes` is null, for the report.
    uint64_t dev = 0, ino = 0;                   ///< The device and inode numbers of the file.
    int64_t mtime = 0;                           ///< Its modification time in seconds.
};

/// Reads the content of the file `rel`, a program item or a part, into a buffer with the name `name`.
///
/// `kind`, `key` and `trailer` are what the file must have. The other checks are those of `Cache::lookup`, except that
/// there is no limit on the size, and a file that fails them is deleted in the same way.
CheckedFile readChecked(WriterState &s, const std::string &rel, CachedKind kind, const Digest &key,
                        llvm::StringRef trailer, const std::string &name) {
    CheckedFile out;
    auto miss = [&](llvm::StringRef reason) {
        out.reason = reason.str();
        return std::move(out);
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
    std::array<uint8_t, kHeaderBytes> header;
    if (!preadAll(fd, header.data(), header.size(), 0))
        return reject("short read");
    llvm::Expected<HeaderFields> h = decodeHeader(header, size);
    if (!h) {
        llvm::consumeError(h.takeError());
        return reject("header");
    }
    if (h->kind != kind)
        return reject("kind");
    if (h->key != key)
        return reject("key");
    if (h->factsSize != trailer.size())
        return reject("trailer");
    std::unique_ptr<llvm::WritableMemoryBuffer> bytes = llvm::WritableMemoryBuffer::getNewUninitMemBuffer(
        h->objectSize, name);
    if (!bytes) {
        ::close(fd);
        return miss("io-error");
    }
    std::string tail(h->factsSize, '\0');
    if (!preadAll(fd, bytes->getBufferStart(), h->objectSize, kHeaderBytes) ||
        !preadAll(fd, tail.data(), tail.size(), (off_t)(kHeaderBytes + h->objectSize)))
        return reject("short read");
    llvm::BLAKE3 payload;
    payload.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes->getBufferStart()),
                                           bytes->getBufferSize()));
    payload.update(llvm::arrayRefFromStringRef(tail));
    if (payload.final() != h->payloadDigest)
        return reject("payload digest");
    if (tail != trailer)
        return reject("trailer");
    ::close(fd);
    out.bytes = std::move(bytes);
    out.dev = (uint64_t)st.st_dev;
    out.ino = (uint64_t)st.st_ino;
    out.mtime = mtimeSeconds(st);
    return out;
}

/// Returns the bytes of `item` of `program`, or null, which is counted and reported as a miss. `key` and `trailer` are
/// the item key and the trailer that the file must have.
std::unique_ptr<llvm::MemoryBuffer> readProgramItem(WriterState &s, const ProgramKey &program,
                                                    ProgramItem item, const Digest &key,
                                                    const std::string &trailer) {
    const auto t0 = std::chrono::steady_clock::now();
    const CachedKind kind = eco::jit::programItemKind(item);
    const std::string rel = s.itemRel(program, item);
    CheckedFile file =
        readChecked(s, rel, kind, key, trailer, std::string("eco-program-") + eco::jit::programItemName(item));
    const bool hit = file.bytes != nullptr;
    if (hit) {
        std::lock_guard<std::mutex> lock(s.usedMu);
        s.usedItems[rel] = {file.dev, file.ino};
    }
    (hit ? s.programHits : s.programMisses).fetch_add(1);
    s.report(hit ? "hit" : "miss", kindName(kind), &key, program.hex(), "start", file.reason,
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return std::move(file.bytes);
}

} // namespace

// ========== Parts ==========

std::string Cache::partPath(CachedKind kind, const Digest &content) const {
    return state_->dir + "/" + state_->partRel(entryKey(engine_, kind, content, ""));
}

std::unique_ptr<llvm::MemoryBuffer> Cache::loadPart(CachedKind kind, const Digest &content) {
    WriterState &s = *state_;
    const auto t0 = std::chrono::steady_clock::now();
    const Digest key = entryKey(engine_, kind, content, "");
    const std::string rel = s.partRel(key);
    CheckedFile file = readChecked(s, rel, kind, key, kPartTrailer, "eco-program-part");
    const bool hit = file.bytes != nullptr;
    if (hit) {
        s.markUsed(key, file.dev, file.ino);
        if (nowSeconds() - file.mtime > kTouchAfterSeconds) {
            Job touch;
            touch.kind = Job::Touch;
            touch.key = key;
            touch.rel = rel;
            enqueue(s, std::move(touch));
        }
    }
    (hit ? s.partHits : s.partMisses).fetch_add(1);
    s.report(hit ? "hit" : "miss", kindName(kind), &key, "", "start", file.reason,
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return std::move(file.bytes);
}

void Cache::storePart(CachedKind kind, const Digest &content, std::string bytes) {
    WriterState &s = *state_;
    const Digest key = entryKey(engine_, kind, content, "");
    auto skip = [&](const char *why) {
        s.storeSkipped.fetch_add(1);
        s.report("store-skipped", kindName(kind), &key, "", "-", why, -1);
    };
    if (bytes.empty())
        return skip("empty");
    if (!environmentUnchanged(s))
        return skip("environment changed");
    // The parts have this limit in place of the one on the queue, so that they do not crowd out the objects.
    if (s.partBytesQueued.fetch_add(bytes.size()) + bytes.size() > s.partsMaxBytes)
        return skip("larger than the limit");
    s.markUsed(key, 0, 0);
    Job job;
    job.kind = Job::Store;
    job.ck = kind;
    job.key = key;
    job.itemBytes = std::move(bytes);
    job.facts = kPartTrailer;
    job.setDir = s.partShard(key);
    job.rel = s.partRel(key);
    enqueue(s, std::move(job));
}

// ========== Program items, continued ==========

std::string Cache::programItemPath(const ProgramKey &key, ProgramItem item) const {
    return state_->dir + "/" + state_->itemRel(key, item);
}

std::optional<LoadedProgramModule> Cache::loadModule(const ProgramKey &key) {
    WriterState &s = *state_;
    {
        // Noted whether or not the set exists, since the run may go on to store it.
        std::lock_guard<std::mutex> lock(s.usedMu);
        s.recordProgram = key.hex();
    }
    const Digest none{};
    std::unique_ptr<llvm::MemoryBuffer> bytes =
        readProgramItem(s, key, ProgramItem::Module, programItemKey(key, ProgramItem::Module, none),
                        programItemTrailer(key, ProgramItem::Module, none));
    if (!bytes)
        return std::nullopt;
    // This is what makes the set recently used. Entries are only touched now and then, but there are few sets.
    ::utimensat(s.dirFd, s.setRel(key).c_str(), nullptr, AT_SYMLINK_NOFOLLOW);
    s.markProgramUsed(key);
    LoadedProgramModule out;
    out.setId = programSetId(bytes->getBuffer());
    out.bytes = std::move(bytes);
    return out;
}

std::unique_ptr<llvm::MemoryBuffer> Cache::load(const ProgramKey &key, ProgramItem item,
                                                const Digest &setId) {
    if (item == ProgramItem::Module)
        return nullptr;
    return readProgramItem(*state_, key, item, programItemKey(key, item, setId),
                           programItemTrailer(key, item, setId));
}

void Cache::store(const ProgramKey &key, ProgramItem item, const Digest &setId, std::string bytes) {
    WriterState &s = *state_;
    const CachedKind kind = eco::jit::programItemKind(item);
    const Digest set = item == ProgramItem::Module ? Digest{} : setId;
    const Digest itemKey = programItemKey(key, item, set);
    auto skip = [&](const char *why) {
        s.storeSkipped.fetch_add(1);
        s.report("store-skipped", kindName(kind), &itemKey, key.hex(), "-", why, -1);
    };
    if (bytes.empty())
        return skip("empty");
    if (!environmentUnchanged(s))
        return skip("environment changed");
    std::string trailer = programItemTrailer(key, item, set);
    const uint64_t total = bytes.size() + trailer.size();
    {
        // The size limit does not apply to program items, only the limit on the queue.
        std::lock_guard<std::mutex> lock(s.mu);
        if (s.queuedBytes + total > kQueueBoundBytes)
            return skip("queue full");
    }
    s.markProgramUsed(key);
    Job job;
    job.kind = Job::Store;
    job.ck = kind;
    job.key = itemKey;
    job.head = key.hex();
    job.itemBytes = std::move(bytes);
    job.facts = std::move(trailer);
    job.setDir = s.setRel(key);
    job.rel = s.itemRel(key, item);
    job.bytes = total;
    enqueue(s, std::move(job));
}

namespace {

/// The sink that `Cache::streamModule` returns. It writes a temporary file, leaving room for the header, which needs
/// the digest of everything after it and so is written last.
///
/// The file is deleted when the sink is destroyed, unless `commit` returned a digest. The state it was made with is
/// never freed, so a sink may outlive the `Cache`.
class ModuleSink final : public ProgramItemSink {
public:
    /// Creates a sink for the module item of `key`. `open` must succeed before `write` or `commit` is called.
    ModuleSink(WriterState &s, const ProgramKey &key) : s_(s), key_(key) {}
    ~ModuleSink() override {
        if (fd_ >= 0)
            ::close(fd_);
        if (!committed_ && !tmp_.empty())
            ::unlinkat(s_.dirFd, tmp_.c_str(), 0);
    }

    /// Creates the temporary file. Returns false, with the reason in `errno`, if that fails.
    bool open() {
        tmp_ = s_.tmpDir + "/" + std::to_string(s_.pid) + "-" + randomHex16() + ".tmp";
        fd_ = ::openat(s_.dirFd, tmp_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                       0600);
        if (fd_ < 0) {
            tmp_.clear();
            return false;
        }
        ::fchmod(fd_, 0600);
        const std::array<uint8_t, kHeaderBytes> zero{};
        ok_ = writeAll(fd_, zero.data(), zero.size());   // room for the header
        buf_.reserve(kBuffer);
        return ok_;
    }

    /// Data collects in a buffer, so a failure to write it may show only in a later call.
    bool write(const char *data, size_t size) override {
        if (!ok_)
            return false;
        const llvm::ArrayRef<uint8_t> bytes(reinterpret_cast<const uint8_t *>(data), size);
        setHash_.update(bytes);
        payloadHash_.update(bytes);
        size_ += size;
        if (buf_.size() + size > kBuffer && !flush())
            return false;
        if (size >= kBuffer)
            ok_ = writeAll(fd_, data, size);
        else
            buf_.append(data, size);
        return ok_;
    }

    /// The last checks are made here: an empty item is not stored, nor is any item once a keyed environment variable
    /// has been found to have changed. A digest does not promise that the writer will rename the file, or delete it. If
    /// it does neither, the file is left for the `cleanup` of a later run.
    std::optional<Digest> commit() override {
        const CachedKind kind = eco::jit::programItemKind(ProgramItem::Module);
        const Digest itemKey = programItemKey(key_, ProgramItem::Module, Digest{});
        auto failed = [&](const char *what, int err) -> std::optional<Digest> {
            s_.storeFailed.fetch_add(1);
            s_.report("store-failed", kindName(kind), &itemKey, key_.hex(), "-",
                      std::string(what) + ": " + std::strerror(err), -1);
            return std::nullopt;
        };
        const std::string trailer = programItemTrailer(key_, ProgramItem::Module, Digest{});
        if (!ok_ || !flush() || !writeAll(fd_, trailer.data(), trailer.size()))
            return failed("write", errno);
        payloadHash_.update(llvm::arrayRefFromStringRef(trailer));
        const std::array<uint8_t, kHeaderBytes> header =
            encodeHeaderDigested(kind, itemKey, size_, trailer.size(), payloadHash_.final());
        if (::pwrite(fd_, header.data(), header.size(), 0) != (ssize_t)header.size())
            return failed("write", errno);
        const int fd = fd_;
        fd_ = -1;
        if (::close(fd) != 0)
            return failed("close", errno);
        if (size_ == 0 || !environmentUnchanged(s_)) {
            s_.storeSkipped.fetch_add(1);
            s_.report("store-skipped", kindName(kind), &itemKey, key_.hex(), "-",
                      size_ == 0 ? "empty" : "environment changed", -1);
            return std::nullopt;
        }
        s_.markProgramUsed(key_);
        Job job;
        job.kind = Job::Publish;
        job.ck = kind;
        job.key = itemKey;
        job.head = key_.hex();
        job.setDir = s_.setRel(key_);
        job.rel = s_.itemRel(key_, ProgramItem::Module);
        job.tmp = tmp_;
        committed_ = true;   // from here on the sink does not delete the file
        enqueue(s_, std::move(job));
        return setHash_.final();
    }

private:
    /// The size in bytes at which buffered data is written.
    static constexpr size_t kBuffer = 1 << 20;

    /// Writes the buffered data and empties the buffer. Returns false if this or an earlier write failed.
    bool flush() {
        if (ok_ && !buf_.empty())
            ok_ = writeAll(fd_, buf_.data(), buf_.size());
        buf_.clear();
        return ok_;
    }

    WriterState &s_;
    ProgramKey key_;
    /// The path of the temporary file, relative to the cache's directory, and the data not yet written to it.
    std::string tmp_, buf_;
    int fd_ = -1;   ///< The temporary file, or -1 if it is not open.
    /// Whether no write has failed since `open`, and whether `commit` has given up the file, which the sink
    /// then does not delete.
    bool ok_ = false, committed_ = false;
    uint64_t size_ = 0;   ///< Bytes of the item so far.
    /// Digests of the item's bytes, for the set id, and of those bytes and the trailer, for the header.
    llvm::BLAKE3 setHash_, payloadHash_;
};

} // namespace

std::unique_ptr<ProgramItemSink> Cache::streamModule(const ProgramKey &key) {
    WriterState &s = *state_;
    const Digest itemKey = programItemKey(key, ProgramItem::Module, Digest{});
    if (!environmentUnchanged(s)) {
        s.storeSkipped.fetch_add(1);
        s.report("store-skipped", kindName(eco::jit::programItemKind(ProgramItem::Module)), &itemKey,
                 key.hex(), "-", "environment changed", -1);
        return nullptr;
    }
    auto sink = std::make_unique<ModuleSink>(s, key);
    if (!sink->open()) {
        s.storeFailed.fetch_add(1);
        s.report("store-failed", kindName(eco::jit::programItemKind(ProgramItem::Module)), &itemKey,
                 key.hex(), "-", std::string("create: ") + std::strerror(errno), -1);
        return nullptr;
    }
    return sink;
}

void Cache::loadFailed(const ProgramKey &key, ProgramItem item, llvm::StringRef reason) {
    WriterState &s = *state_;
    const std::string rel = s.itemRel(key, item);
    std::pair<uint64_t, uint64_t> inode{0, 0};
    {
        std::lock_guard<std::mutex> lock(s.usedMu);
        auto it = s.usedItems.find(rel);
        if (it != s.usedItems.end()) {
            inode = it->second;
            s.usedItems.erase(it);
        }
    }
    if (inode.first || inode.second)
        unlinkIfSame(s.dirFd, rel, inode.first, inode.second);
    s.loadFailed.fetch_add(1);
    s.report("load-failed", kindName(eco::jit::programItemKind(item)), nullptr, key.hex(), "start",
             reason, -1);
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
    // The record that the reader found, not the one this run writes.
    WriterState &s = *state_;
    std::shared_ptr<const Record> r;
    {
        std::unique_lock<std::mutex> lock(s.readerMu);
        s.readerCv.wait_for(lock, std::chrono::seconds(2),
                            [&] { return s.readerDone.load(std::memory_order_acquire); });
        r = s.lastRecord;
    }
    std::vector<std::string> heads;
    if (!r || r->engineHex != s.engineHex)
        return heads;
    for (const Record::Line &l : r->entries)
        if (l.kind == kind)
            heads.push_back(unescapeProfileHead(l.head));   // undoes escapeKeyValue
    return heads;
}

std::shared_ptr<const RunProfileRead> Cache::runProfile() {
    WriterState &s = *state_;
    if (s.profileMode == RunProfileMode::Off || !s.readerDone.load(std::memory_order_acquire))
        return nullptr;
    std::lock_guard<std::mutex> lock(s.readerMu);
    return s.runProf;
}

void Cache::noteProfile(ProfileSnapshot snapshot) {
    WriterState &s = *state_;
    if (s.profileMode == RunProfileMode::Off || s.stopping() || s.environmentChanged.load())
        return;
    if (!ensureWriter(s))
        return;
    {
        std::lock_guard<std::mutex> lock(s.mu);
        s.profilePending = std::move(snapshot);
    }
    s.cv.notify_all();   // notify_one might wake a waiting test instead of the writer
}

std::string Cache::profilePath() const {
    if (state_->profileMode == RunProfileMode::Off)
        return "";
    return state_->dir + "/" + state_->profilePath;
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
    c.partHits = s.partHits.load();
    c.partMisses = s.partMisses.load();
    c.partStored = s.partStored.load();
    c.partEvicted = s.partEvicted.load();
    c.pending = s.queuedJobs.load();
    c.storeMicros = s.storeMicros.load();
    c.evictMicros = s.evictMicros.load();
    c.programHits = s.programHits.load();
    c.programMisses = s.programMisses.load();
    c.programStored = s.programStored.load();
    c.programEvicted = s.programEvicted.load();
    c.profileWrites = s.profileWrites.load();
    c.profileWriteFailed = s.profileWriteFailed.load();
    c.profileDropped = s.profileDropped.load();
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
        s->cv.notify_all();   // without the mutex, so as not to wait for it
        const uint64_t n = s->queuedJobs.load(std::memory_order_relaxed);
        pending += n;
        {
            // If the lock is taken, the snapshot is left as it is, since the exit must not wait.
            std::unique_lock<std::mutex> lock(s->mu, std::try_to_lock);
            if (lock.owns_lock() && s->profilePending) {
                s->profilePending.reset();
                s->profileDropped.fetch_add(1);
                s->report("runprof-dropped", "-", nullptr, "", "-", "exit", -1);
            }
        }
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
    evictToCap(*state_, "", ".o", state_->maxBytes, state_->evicted);
    evictToCap(*state_, "/parts", ".l", state_->partsMaxBytes, state_->partEvicted);
    evictPrograms(*state_);
}
void Cache::setTestReaderHold(std::function<void()> hold) {
    std::lock_guard<std::mutex> lock(gReaderHoldMu);
    gReaderHold = std::move(hold);
}
#endif
#if defined(ECO_RUN_CACHE_TESTING) || defined(ECO_RUN_CACHE_SETTLE)
bool Cache::waitIdleForTest(unsigned ms) {
    WriterState &s = *state_;
    std::unique_lock<std::mutex> lock(s.mu);
    return s.cv.wait_for(lock, std::chrono::milliseconds(ms),
                         [&] { return s.queue.empty() && !s.busy && !s.profilePending; });
}
bool Cache::flushProfileForTest(unsigned ms) {
    WriterState &s = *state_;
    if (s.profileMode == RunProfileMode::Off)
        return true;
    std::unique_lock<std::mutex> lock(s.mu);
    s.profileFlushNow = true;
    s.cv.notify_all();
    return s.cv.wait_for(lock, std::chrono::milliseconds(ms),
                         [&] { return !s.profilePending && !s.busy; });
}
#endif

#else   // Windows, where there is no cache

/// Holds nothing on Windows.
struct WriterState {};

// `Cache::open` makes no `Cache` on Windows, so the member functions that need an object exist only for the linker.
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
std::shared_ptr<const RunProfileRead> Cache::runProfile() { return nullptr; }
void Cache::noteProfile(ProfileSnapshot) {}
std::string Cache::profilePath() const { return ""; }
std::optional<LoadedProgramModule> Cache::loadModule(const ProgramKey &) { return std::nullopt; }
std::unique_ptr<llvm::MemoryBuffer> Cache::load(const ProgramKey &, ProgramItem, const Digest &) {
    return nullptr;
}
void Cache::store(const ProgramKey &, ProgramItem, const Digest &, std::string) {}
std::unique_ptr<ProgramItemSink> Cache::streamModule(const ProgramKey &) { return nullptr; }
void Cache::loadFailed(const ProgramKey &, ProgramItem, llvm::StringRef) {}
std::string Cache::programItemPath(const ProgramKey &, ProgramItem) const { return ""; }
std::unique_ptr<llvm::MemoryBuffer> Cache::loadPart(CachedKind, const Digest &) { return nullptr; }
void Cache::storePart(CachedKind, const Digest &, std::string) {}
std::string Cache::partPath(CachedKind, const Digest &) const { return ""; }
Counters Cache::counters() const { return {}; }
std::string Cache::changedSettings() const { return ""; }
uint64_t Cache::processExiting() { return 0; }

#endif

} // namespace eco::run::cache
