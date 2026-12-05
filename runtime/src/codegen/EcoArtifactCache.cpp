//===- EcoArtifactCache.cpp - Verified content-addressed backend artifact store //
//
// See EcoArtifactCache.h for the layout, the record format and the
// publication, lease and eviction protocols.
//
//===----------------------------------------------------------------------===//
#include "EcoArtifactCache.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <random>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <sys/types.h>
#endif

namespace fs = llvm::sys::fs;
namespace path = llvm::sys::path;
using llvm::StringRef;

namespace eco::artifact {

namespace {

// The first eight bytes of every record.
constexpr char kRecordMagic[8] = {'E', 'C', 'O', 'A', 'R', 'T', 'F', '\x01'};

// What a record describes.
enum class Kind : uint32_t {
    Object = 1,   // A `.o` with side reports.
    Manifest = 2, // An ordered list of object keys.
};

// The hard ceiling on a record's size, against absurd lengths in a corrupt
// file. Payloads are a few MB at most even for the compiler itself.
constexpr uint64_t kMaxRecordBytes = 1ull << 30;

// A 128-bit checksum.
struct Digest {
    uint64_t lo = 0, hi = 0;
    bool operator==(const Digest &o) const { return lo == o.lo && hi == o.hi; }
};

Digest digestOf(StringRef bytes) {
    llvm::XXH128_hash_t h = llvm::xxh3_128bits(
        reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
    return {h.low64, h.high64};
}

void putU32(std::string &out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void putU64(std::string &out, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

/**
 * A bounds-checked little-endian reader. Every read past the end fails and
 * leaves the reader failed.
 */
class Reader {
public:
    explicit Reader(StringRef bytes) : bytes_(bytes) {}
    bool u32(uint32_t &v) {
        if (!take(4))
            return false;
        v = 0;
        for (int i = 3; i >= 0; --i)
            v = (v << 8) | static_cast<uint8_t>(bytes_[pos_ - 4 + i]);
        return true;
    }
    bool u64(uint64_t &v) {
        if (!take(8))
            return false;
        v = 0;
        for (int i = 7; i >= 0; --i)
            v = (v << 8) | static_cast<uint8_t>(bytes_[pos_ - 8 + i]);
        return true;
    }
    bool bytes(uint64_t n, StringRef &out) {
        if (!take(n))
            return false;
        out = bytes_.substr(pos_ - n, n);
        return true;
    }
    size_t pos() const { return pos_; }
    bool atEnd() const { return pos_ == bytes_.size(); }

private:
    bool take(uint64_t n) {
        if (failed_ || n > bytes_.size() - pos_) {
            failed_ = true;
            return false;
        }
        pos_ += n;
        return true;
    }
    StringRef bytes_;
    size_t pos_ = 0;
    bool failed_ = false;
};

/**
 * The decoded contents of a record file.
 */
struct Record {
    Kind kind = Kind::Object;
    std::string key;
    uint64_t blobSize = 0;
    Digest blobDigest;
    std::string payload;
};

std::string encodeRecord(const Record &r) {
    std::string out(kRecordMagic, sizeof(kRecordMagic));
    putU32(out, kLayoutVersion);
    putU32(out, static_cast<uint32_t>(r.kind));
    putU32(out, static_cast<uint32_t>(r.key.size()));
    out += r.key;
    putU64(out, r.blobSize);
    putU64(out, r.blobDigest.lo);
    putU64(out, r.blobDigest.hi);
    putU64(out, r.payload.size());
    out += r.payload;
    Digest d = digestOf(out);
    putU64(out, d.lo);
    putU64(out, d.hi);
    return out;
}

// Decodes `bytes` as a record of `kind` under `key`; returns a reason on
// any mismatch.
std::variant<Record, std::string> decodeRecord(StringRef bytes, Kind kind,
                                               const Key &key) {
    if (bytes.size() < sizeof(kRecordMagic) + 16)
        return std::string("record truncated");
    if (bytes.size() > kMaxRecordBytes)
        return std::string("record too large");
    StringRef body = bytes.drop_back(16);
    Reader tail(bytes.take_back(16));
    Digest want;
    tail.u64(want.lo);
    tail.u64(want.hi);
    if (!(digestOf(body) == want))
        return std::string("record checksum mismatch");
    if (!body.starts_with(StringRef(kRecordMagic, sizeof(kRecordMagic))))
        return std::string("bad record magic");
    Reader r(body.drop_front(sizeof(kRecordMagic)));
    uint32_t version = 0, k = 0, keyLen = 0;
    if (!r.u32(version) || version != kLayoutVersion)
        return std::string("record version mismatch");
    if (!r.u32(k) || k != static_cast<uint32_t>(kind))
        return std::string("record kind mismatch");
    StringRef keyBytes;
    if (!r.u32(keyLen) || !r.bytes(keyLen, keyBytes) || keyBytes != key.hex())
        return std::string("record key mismatch");
    Record rec;
    rec.kind = kind;
    rec.key = keyBytes.str();
    uint64_t payloadLen = 0;
    StringRef payload;
    if (!r.u64(rec.blobSize) || !r.u64(rec.blobDigest.lo) ||
        !r.u64(rec.blobDigest.hi) || !r.u64(payloadLen) ||
        !r.bytes(payloadLen, payload) || !r.atEnd())
        return std::string("record malformed");
    rec.payload = payload.str();
    return rec;
}

// Reads the whole file at `p`. Distinguishes absence from other failures.
std::variant<std::unique_ptr<llvm::MemoryBuffer>, std::error_code>
readFile(const std::string &p) {
    auto buf = llvm::MemoryBuffer::getFile(p, /*IsText=*/false,
                                           /*RequiresNullTerminator=*/false);
    if (!buf)
        return buf.getError();
    return std::move(*buf);
}

bool isNoEntry(std::error_code ec) {
    return ec == std::errc::no_such_file_or_directory;
}

// Writes `bytes` to the new file `p`. Returns false (removing it) on error.
bool writeNewFile(const std::string &p, StringRef bytes) {
    std::error_code ec;
    {
        llvm::raw_fd_ostream os(p, ec, fs::OF_None);
        if (ec)
            return false;
        os << bytes;
        os.close();
        if (os.has_error()) {
            os.clear_error();
            fs::remove(p);
            return false;
        }
    }
    return true;
}

// Sets the modification time of `p` to now, the LRU clock.
void touch(const std::string &p) {
    int fd = -1;
    if (fs::openFileForReadWrite(p, fd, fs::CD_OpenExisting, fs::OF_None))
        return;
    (void)fs::setLastAccessAndModificationTime(
        fd, std::chrono::system_clock::now());
    llvm::sys::Process::SafelyCloseFileDescriptor(fd);
}

bool isLowerHex(StringRef s) {
    return llvm::all_of(s, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

// Whether `name` is `<64 hex><suffix>`.
bool isKeyName(StringRef name, StringRef suffix) {
    if (!name.consume_back(suffix))
        return false;
    return name.size() == 64 && isLowerHex(name);
}

bool isDigits(StringRef s) {
    return !s.empty() && llvm::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

// Whether `name` is a file the PR #32 flat layout wrote into the store root:
// `<64 hex>.o`, `<64 hex>.meta`, `m-<64 hex>.manifest`, `s-<64 hex>-<n>.o`,
// or one of their temporaries with a `.tmp.<pid>[.<n>]` suffix.
bool isLegacyName(StringRef name) {
    size_t t = name.find(".tmp.");
    if (t != StringRef::npos) {
        StringRef rest = name.substr(t + 5);
        auto [a, b] = rest.split('.');
        if (!isDigits(a) || (!b.empty() && !isDigits(b)))
            return false;
        name = name.substr(0, t);
    }
    if (isKeyName(name, ".o") || isKeyName(name, ".meta"))
        return true;
    if (name.consume_front("m-"))
        return isKeyName(name, ".manifest");
    if (name.consume_front("s-") && name.consume_back(".o")) {
        auto [h, n] = name.split('-');
        return h.size() == 64 && isLowerHex(h) && isDigits(n);
    }
    return false;
}

// This process's lease name: `<pid>-<start>-<nonce>`, where `start` is the
// process start time where the platform gives one cheaply (else 0) and
// `nonce` separates stores opened by one process.
uint64_t processStartTime(uint64_t pid);

std::string defaultLeaseName() {
    uint64_t pid = static_cast<uint64_t>(llvm::sys::Process::getProcessId());
    std::random_device rd;
    uint64_t nonce = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    return std::to_string(pid) + "-" + std::to_string(processStartTime(pid)) +
           "-" + llvm::utohexstr(nonce, /*LowerCase=*/true);
}

#if defined(__linux__)
// Field 22 of /proc/<pid>/stat, the start time in clock ticks since boot.
uint64_t processStartTime(uint64_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
    std::string s((std::istreambuf_iterator<char>(in)),
                  std::istreambuf_iterator<char>());
    size_t close = s.rfind(')');
    if (close == std::string::npos)
        return 0;
    llvm::SmallVector<StringRef, 32> fields;
    StringRef(s).substr(close + 2).split(fields, ' ');
    // After the command come field 3 (state) onwards; field 22 is index 19.
    uint64_t v = 0;
    if (fields.size() > 19 && !fields[19].getAsInteger(10, v))
        return v;
    return 0;
}
#else
uint64_t processStartTime(uint64_t) { return 0; }
#endif

bool pidAlive(uint64_t pid) {
#if defined(_WIN32)
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                             static_cast<DWORD>(pid));
    if (!h)
        return ::GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    bool alive = ::GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    ::CloseHandle(h);
    return alive;
#else
    if (pid == 0 || pid > static_cast<uint64_t>(INT32_MAX))
        return true;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

// Removes every regular file directly in `dir`, then `dir` itself.
void removeFlatDir(const std::string &dir) {
    std::error_code ec;
    std::vector<std::string> files;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec))
        files.push_back(it->path());
    for (auto &f : files)
        fs::remove(f);
    fs::remove(dir);
}

// Lists the entries of `dir` (names only).
std::vector<std::string> listDir(const std::string &dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec))
        out.push_back(path::filename(it->path()).str());
    std::sort(out.begin(), out.end());
    return out;
}

std::string join(StringRef a, StringRef b) {
    llvm::SmallString<256> p(a);
    path::append(p, b);
    return std::string(p);
}

} // namespace

// ========== Key ==========

std::optional<Key> Key::parse(StringRef hex) {
    if (hex.size() != 64 || !isLowerHex(hex))
        return std::nullopt;
    return Key(hex.str());
}

Key Key::sha256Of(StringRef bytes) {
    llvm::SHA256 h;
    h.update(bytes);
    return Key(llvm::toHex(h.final(), /*LowerCase=*/true));
}

const char *missReasonName(MissReason r) {
    switch (r) {
    case MissReason::Absent:
        return "absent";
    case MissReason::Rejected:
        return "rejected";
    case MissReason::IoError:
        return "io-error";
    }
    return "?";
}

// ========== Codec ==========

std::string encodeStringLists(llvm::ArrayRef<std::vector<std::string>> lists) {
    std::string out;
    putU32(out, static_cast<uint32_t>(lists.size()));
    for (const auto &l : lists) {
        putU32(out, static_cast<uint32_t>(l.size()));
        for (const auto &s : l) {
            putU32(out, static_cast<uint32_t>(s.size()));
            out += s;
        }
    }
    return out;
}

std::optional<std::vector<std::vector<std::string>>>
decodeStringLists(StringRef bytes, size_t expectedLists) {
    Reader r(bytes);
    uint32_t n = 0;
    if (!r.u32(n) || n != expectedLists)
        return std::nullopt;
    std::vector<std::vector<std::string>> out(n);
    for (auto &l : out) {
        uint32_t m = 0;
        // Each string needs at least four bytes, which bounds `m` before
        // anything is reserved.
        if (!r.u32(m) || m > (bytes.size() - r.pos()) / 4)
            return std::nullopt;
        l.reserve(m);
        for (uint32_t i = 0; i < m; ++i) {
            uint32_t len = 0;
            StringRef s;
            if (!r.u32(len) || !r.bytes(len, s))
                return std::nullopt;
            l.push_back(s.str());
        }
    }
    if (!r.atEnd())
        return std::nullopt;
    return out;
}

// ========== Process identity ==========

bool leaseOwnerAlive(StringRef leaseName) {
    llvm::SmallVector<StringRef, 3> parts;
    leaseName.split(parts, '-');
    uint64_t pid = 0, start = 0;
    if (parts.size() != 3 || parts[0].getAsInteger(10, pid) ||
        parts[1].getAsInteger(10, start))
        return true;
    if (!pidAlive(pid))
        return false;
    // A reused pid shows a different start time where one is known.
    if (start != 0) {
        uint64_t now = processStartTime(pid);
        if (now != 0 && now != start)
            return false;
    }
    return true;
}

// ========== Store ==========

Store::Store(StoreOptions opts) : opts_(std::move(opts)) {
    layoutRoot_ = join(opts_.root, kLayoutDir);
    if (opts_.leaseName.empty())
        opts_.leaseName = defaultLeaseName();
    leaseDir_ = join(join(layoutRoot_, "leases"), opts_.leaseName);
}

std::unique_ptr<Store> Store::open(StoreOptions opts) {
    if (opts.root.empty())
        return nullptr;
    std::unique_ptr<Store> s(new Store(std::move(opts)));
    for (const char *d : {"obj", "man", "leases"})
        if (fs::create_directories(join(s->layoutRoot_, d)))
            return nullptr;
    return s;
}

Store::~Store() {
    if (leaseOk_)
        removeFlatDir(leaseDir_);
}

std::string Store::leaseDir() {
    std::call_once(leaseOnce_, [&] {
        leaseOk_ = !fs::create_directories(leaseDir_);
    });
    return leaseOk_ ? leaseDir_ : std::string();
}

std::optional<std::string> Store::privateName(StringRef suffix) {
    std::string dir = leaseDir();
    // Recreated if something removed it; an eviction pass removes only the
    // lease directories of dead processes, but a user may clear the store.
    if (dir.empty() || fs::create_directories(dir))
        return std::nullopt;
    return join(dir, std::to_string(nextName_.fetch_add(1)) + suffix.str());
}

std::string Store::objectPath(const Key &key) const {
    return join(join(join(layoutRoot_, "obj"), key.hex().substr(0, 2)),
                key.hex() + ".o");
}
std::string Store::objectRecordPath(const Key &key) const {
    return join(join(join(layoutRoot_, "obj"), key.hex().substr(0, 2)),
                key.hex() + ".rec");
}
std::string Store::manifestRecordPath(const Key &key) const {
    return join(join(join(layoutRoot_, "man"), key.hex().substr(0, 2)),
                key.hex() + ".rec");
}

void Store::remember(const std::string &p, const Key &key) {
    std::lock_guard<std::mutex> g(pathsMutex_);
    pathKeys_.insert_or_assign(p, key);
}

std::optional<Key> Store::keyOfPath(StringRef p) const {
    std::lock_guard<std::mutex> g(pathsMutex_);
    auto it = pathKeys_.find(p.str());
    if (it == pathKeys_.end())
        return std::nullopt;
    return it->second;
}

void Store::poison(const std::string &recPath, const std::string &objPath) {
    // Uncommit first: once the record is gone the object is invisible.
    if (auto dead = privateName(".dead")) {
        if (!fs::rename(recPath, *dead))
            fs::remove(*dead);
    } else {
        fs::remove(recPath);
    }
    if (!objPath.empty())
        fs::remove(objPath);
}

std::optional<std::string> Store::createScratchFile(StringRef stem) {
    auto p = privateName("." + stem.str() + ".o");
    if (!p)
        return std::nullopt;
    if (!writeNewFile(*p, ""))
        return std::nullopt;
    return p;
}

std::variant<ObjectHit, Miss> Store::lookupObject(const Key &key) {
    const std::string recPath = objectRecordPath(key);
    const std::string objPath = objectPath(key);

    auto recOr = readFile(recPath);
    if (auto *ec = std::get_if<std::error_code>(&recOr)) {
        if (isNoEntry(*ec)) {
            ++counters_.absent;
            return Miss{MissReason::Absent, ""};
        }
        ++counters_.ioErrors;
        return Miss{MissReason::IoError, "read record: " + ec->message()};
    }
    auto &recBuf = std::get<std::unique_ptr<llvm::MemoryBuffer>>(recOr);
    auto decoded = decodeRecord(recBuf->getBuffer(), Kind::Object, key);
    if (auto *why = std::get_if<std::string>(&decoded)) {
        poison(recPath, "");
        ++counters_.rejected;
        return Miss{MissReason::Rejected, *why};
    }
    Record rec = std::move(std::get<Record>(decoded));

    // Lease first, then verify what the lease pins.
    auto lease = privateName(".o");
    if (!lease) {
        ++counters_.ioErrors;
        return Miss{MissReason::IoError, "no lease directory"};
    }
    if (auto ec = fs::create_hard_link(objPath, *lease)) {
        if (isNoEntry(ec)) {
            // A record without its object is a torn entry.
            poison(recPath, "");
            ++counters_.absent;
            return Miss{MissReason::Absent, ""};
        }
        if (auto cec = fs::copy_file(objPath, *lease)) {
            fs::remove(*lease);
            if (isNoEntry(cec)) {
                ++counters_.absent;
                return Miss{MissReason::Absent, ""};
            }
            ++counters_.ioErrors;
            return Miss{MissReason::IoError, "lease object: " + cec.message()};
        }
    }
    auto objOr = readFile(*lease);
    if (auto *ec = std::get_if<std::error_code>(&objOr)) {
        fs::remove(*lease);
        ++counters_.ioErrors;
        return Miss{MissReason::IoError, "read object: " + ec->message()};
    }
    StringRef obj =
        std::get<std::unique_ptr<llvm::MemoryBuffer>>(objOr)->getBuffer();
    if (obj.size() != rec.blobSize || !(digestOf(obj) == rec.blobDigest)) {
        fs::remove(*lease);
        poison(recPath, objPath);
        ++counters_.rejected;
        return Miss{MissReason::Rejected, obj.size() != rec.blobSize
                                              ? "object size mismatch"
                                              : "object checksum mismatch"};
    }
    touch(recPath);
    remember(*lease, key);
    ++counters_.hits;
    return ObjectHit{*lease, std::move(rec.payload)};
}

bool Store::publishObject(const Key &key, StringRef objectPathIn,
                          StringRef payload) {
    auto fail = [&](std::initializer_list<std::string> temps) {
        for (const auto &t : temps)
            if (!t.empty())
                fs::remove(t);
        ++counters_.publishFailures;
        return false;
    };
    const std::string src = objectPathIn.str();
    auto srcOr = readFile(src);
    if (std::holds_alternative<std::error_code>(srcOr))
        return fail({});
    StringRef bytes =
        std::get<std::unique_ptr<llvm::MemoryBuffer>>(srcOr)->getBuffer();
    Record rec;
    rec.kind = Kind::Object;
    rec.key = key.hex();
    rec.blobSize = bytes.size();
    rec.blobDigest = digestOf(bytes);
    rec.payload = payload.str();

    const std::string objPath = objectPath(key);
    const std::string recPath = objectRecordPath(key);
    if (fs::create_directories(path::parent_path(objPath)))
        return fail({});
    auto tmpObj = privateName(".pub.o");
    auto tmpRec = privateName(".pub.rec");
    if (!tmpObj || !tmpRec)
        return fail({});
    const std::string ldir = leaseDir();
    const bool isStoreOwned =
        !ldir.empty() && StringRef(src).starts_with(ldir) &&
        src.size() > ldir.size() &&
        (src[ldir.size()] == '/' || src[ldir.size()] == '\\');
    if (isStoreOwned) {
        if (fs::create_hard_link(src, *tmpObj) && fs::copy_file(src, *tmpObj))
            return fail({*tmpObj});
    } else {
        if (fs::copy_file(src, *tmpObj))
            return fail({*tmpObj});
    }
    if (fs::rename(*tmpObj, objPath))
        return fail({*tmpObj});
    if (!writeNewFile(*tmpRec, encodeRecord(rec)))
        return fail({});
    if (fs::rename(*tmpRec, recPath))
        return fail({*tmpRec});
    if (isStoreOwned)
        remember(src, key);
    ++counters_.published;
    return true;
}

std::variant<ManifestHit, Miss> Store::lookupManifest(const Key &key) {
    const std::string recPath = manifestRecordPath(key);
    auto recOr = readFile(recPath);
    if (auto *ec = std::get_if<std::error_code>(&recOr)) {
        if (isNoEntry(*ec))
            return Miss{MissReason::Absent, ""};
        return Miss{MissReason::IoError, "read manifest: " + ec->message()};
    }
    auto decoded =
        decodeRecord(std::get<std::unique_ptr<llvm::MemoryBuffer>>(recOr)
                         ->getBuffer(),
                     Kind::Manifest, key);
    if (auto *why = std::get_if<std::string>(&decoded)) {
        poison(recPath, "");
        return Miss{MissReason::Rejected, *why};
    }
    Record rec = std::move(std::get<Record>(decoded));
    auto lists = decodeStringLists(rec.payload, 2);
    if (!lists || (*lists)[1].size() != 1 || (*lists)[0].empty()) {
        poison(recPath, "");
        return Miss{MissReason::Rejected, "manifest payload malformed"};
    }
    const auto &hexes = (*lists)[0];
    const size_t n = hexes.size();
    std::vector<Key> parsedKeys;
    parsedKeys.reserve(n);
    for (const auto &hex : hexes) {
        auto k = Key::parse(hex);
        if (!k) {
            poison(recPath, "");
            return Miss{MissReason::Rejected, "manifest names a bad key"};
        }
        parsedKeys.push_back(*k);
    }

    std::vector<std::variant<ObjectHit, Miss>> results(n, Miss{MissReason::Absent, ""});
    std::atomic<bool> failed{false};

    // Verify and lease large manifests in parallel while preserving published order.
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const unsigned numWorkers = (n >= 16 && hw > 1) ? std::min<unsigned>(hw, static_cast<unsigned>(n)) : 1u;

    if (numWorkers == 1u) {
        for (size_t i = 0; i < n; ++i) {
            results[i] = lookupObject(parsedKeys[i]);
            if (std::holds_alternative<Miss>(results[i])) {
                failed.store(true, std::memory_order_relaxed);
                break;
            }
        }
    } else {
        std::atomic<size_t> nextIdx{0};
        std::vector<std::thread> workers;
        workers.reserve(numWorkers);
        for (unsigned w = 0; w < numWorkers; ++w) {
            workers.emplace_back([&] {
                while (!failed.load(std::memory_order_relaxed)) {
                    size_t i = nextIdx.fetch_add(1, std::memory_order_relaxed);
                    if (i >= n)
                        break;
                    auto r = lookupObject(parsedKeys[i]);
                    if (std::holds_alternative<Miss>(r))
                        failed.store(true, std::memory_order_relaxed);
                    results[i] = std::move(r);
                }
            });
        }
        for (auto &t : workers)
            t.join();
    }

    if (failed.load(std::memory_order_relaxed)) {
        // Clean up any leased objects and report the first miss in published order.
        const Miss *firstMiss = nullptr;
        size_t firstMissIdx = 0;
        for (size_t i = 0; i < n; ++i) {
            if (auto *o = std::get_if<ObjectHit>(&results[i])) {
                fs::remove(o->path);
            } else if (!firstMiss) {
                firstMiss = std::get_if<Miss>(&results[i]);
                firstMissIdx = i;
            }
        }
        const MissReason reason = firstMiss ? firstMiss->reason : MissReason::Absent;
        const std::string detail = firstMiss ? firstMiss->detail : "";
        // An unsatisfiable manifest is useless until republished; an
        // I/O error may be transient, so it is kept.
        if (reason != MissReason::IoError)
            poison(recPath, "");
        return Miss{reason == MissReason::IoError ? MissReason::IoError
                                                  : MissReason::Absent,
                    "object " + hexes[firstMissIdx] + ": " +
                        std::string(missReasonName(reason)) +
                        (detail.empty() ? "" : " (" + detail + ")")};
    }

    ManifestHit hit;
    hit.payload = std::move((*lists)[1][0]);
    hit.keys = std::move(parsedKeys);
    hit.objects.reserve(n);
    for (size_t i = 0; i < n; ++i)
        hit.objects.push_back(std::move(std::get<ObjectHit>(results[i])));
    touch(recPath);
    return hit;
}

bool Store::publishManifest(const Key &key, llvm::ArrayRef<Key> objects,
                            StringRef payload) {
    if (objects.empty())
        return false;
    std::vector<std::string> hexes;
    hexes.reserve(objects.size());
    for (const auto &k : objects)
        hexes.push_back(k.hex());
    Record rec;
    rec.kind = Kind::Manifest;
    rec.key = key.hex();
    rec.payload = encodeStringLists({hexes, {payload.str()}});
    const std::string recPath = manifestRecordPath(key);
    if (fs::create_directories(path::parent_path(recPath)))
        return false;
    auto tmp = privateName(".man.rec");
    if (!tmp || !writeNewFile(*tmp, encodeRecord(rec)))
        return false;
    if (fs::rename(*tmp, recPath)) {
        fs::remove(*tmp);
        return false;
    }
    return true;
}

void Store::purgeManifest(const Key &key) {
    poison(manifestRecordPath(key), "");
}

// ========== Eviction ==========

namespace {

/**
 * One committed entry found by an eviction pass.
 */
struct Entry {
    std::string recPath;
    std::string objPath; // Empty for manifests.
    uint64_t bytes = 0;
    llvm::sys::TimePoint<> lastUse;
};

// Removes, from a store layout of any version at `dir`, exactly the files and
// directories the store makes, then the directory if it is empty.
void removeLayout(const std::string &dir) {
    for (const char *kind : {"obj", "man"}) {
        std::string kdir = join(dir, kind);
        for (const auto &shard : listDir(kdir)) {
            if (shard.size() != 2 || !isLowerHex(shard))
                continue;
            std::string sdir = join(kdir, shard);
            for (const auto &f : listDir(sdir))
                if (isKeyName(f, ".o") || isKeyName(f, ".rec"))
                    fs::remove(join(sdir, f));
            fs::remove(sdir);
        }
        fs::remove(kdir);
    }
    std::string ldir = join(dir, "leases");
    for (const auto &l : listDir(ldir))
        removeFlatDir(join(ldir, l));
    fs::remove(ldir);
    fs::remove(join(dir, "last-prune"));
    fs::remove(dir);
}

} // namespace

PruneReport Store::prune(bool force) {
    PruneReport rep;
    const auto now = std::chrono::system_clock::now();
    const std::string stamp = join(layoutRoot_, "last-prune");
    if (!force) {
        fs::file_status st;
        if (!fs::status(stamp, st) &&
            now - st.getLastModificationTime() < opts_.pruneInterval)
            return rep;
    }
    // Claim the pass before scanning so concurrent builds mostly skip it.
    if (!fs::exists(stamp))
        writeNewFile(stamp, "");
    touch(stamp);
    rep.ran = true;

    // Dead processes' leases.
    const std::string leases = join(layoutRoot_, "leases");
    for (const auto &l : listDir(leases))
        if (l != opts_.leaseName && !leaseOwnerAlive(l)) {
            removeFlatDir(join(leases, l));
            ++rep.leasesRemoved;
        }

    // The PR #32 flat layout and earlier versioned layouts, once they are
    // older than the grace period: a compiler of the old version may still
    // be sharing the directory and linking what it just looked up.
    auto oldEnough = [&](const std::string &p) {
        fs::file_status st;
        return !fs::status(p, st) &&
               now - st.getLastModificationTime() > opts_.orphanGrace;
    };
    for (const auto &name : listDir(opts_.root)) {
        std::string p = join(opts_.root, name);
        if (isLegacyName(name)) {
            if (oldEnough(p) && !fs::remove(p))
                ++rep.legacyRemoved;
        } else if (name.size() > 1 && name[0] == 'v' &&
                   isDigits(StringRef(name).drop_front())) {
            unsigned v = 0;
            if (!StringRef(name).drop_front().getAsInteger(10, v) &&
                v < kLayoutVersion && fs::is_directory(p) && oldEnough(p)) {
                removeLayout(p);
                ++rep.legacyRemoved;
            }
        }
    }

    // Committed entries, and torn halves past the grace period.
    std::vector<Entry> entries;
    auto statOf = [](const std::string &p, fs::file_status &st) {
        return !fs::status(p, st, /*follow=*/false);
    };
    for (const char *kind : {"obj", "man"}) {
        const bool isObj = StringRef(kind) == "obj";
        std::string kdir = join(layoutRoot_, kind);
        for (const auto &shard : listDir(kdir)) {
            if (shard.size() != 2 || !isLowerHex(shard))
                continue;
            std::string sdir = join(kdir, shard);
            for (const auto &f : listDir(sdir)) {
                std::string p = join(sdir, f);
                fs::file_status st;
                if (isKeyName(f, ".rec")) {
                    if (!statOf(p, st))
                        continue;
                    Entry e;
                    e.recPath = p;
                    e.bytes = st.getSize();
                    e.lastUse = st.getLastModificationTime();
                    if (isObj) {
                        e.objPath = p.substr(0, p.size() - 4) + ".o";
                        fs::file_status ost;
                        if (!statOf(e.objPath, ost)) {
                            if (now - e.lastUse > opts_.orphanGrace &&
                                !fs::remove(p))
                                ++rep.orphansRemoved;
                            continue;
                        }
                        e.bytes += ost.getSize();
                    }
                    entries.push_back(std::move(e));
                } else if (isObj && isKeyName(f, ".o")) {
                    std::string rec = p.substr(0, p.size() - 2) + ".rec";
                    if (!fs::exists(rec) && statOf(p, st) &&
                        now - st.getLastModificationTime() > opts_.orphanGrace &&
                        st.getLinkCount() <= 1 && !fs::remove(p))
                        ++rep.orphansRemoved;
                }
            }
        }
    }

    for (const auto &e : entries)
        rep.bytesBefore += e.bytes;
    rep.bytesAfter = rep.bytesBefore;
    if (rep.bytesBefore <= opts_.maxBytes)
        return rep;

    // Least recently used first; ties by path so the order is total.
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.lastUse != b.lastUse)
            return a.lastUse < b.lastUse;
        return a.recPath < b.recPath;
    });
    const uint64_t target = opts_.maxBytes - opts_.maxBytes / 10;
    for (const auto &e : entries) {
        if (rep.bytesAfter <= target)
            break;
        if (!e.objPath.empty()) {
            fs::file_status ost;
            if (statOf(e.objPath, ost) && ost.getLinkCount() > 1) {
                ++rep.skippedInUse;
                continue;
            }
        }
        // Uncommit, then drop the object.
        if (fs::remove(e.recPath))
            continue;
        if (!e.objPath.empty())
            fs::remove(e.objPath);
        rep.bytesAfter -= std::min(rep.bytesAfter, e.bytes);
        ++rep.evicted;
    }
    return rep;
}

} // namespace eco::artifact
