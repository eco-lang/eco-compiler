//===- EcoArtifactCacheTest.cpp - The backend artifact store's guarantees ===//
//
// A standalone test of runtime/src/codegen/EcoArtifactCache: every corrupt,
// torn, foreign or old-format entry is a miss and never an unchecked hit;
// publication is safe under concurrent writers, readers, poisoners and
// evictors; eviction is least-recently-used, bounded, and never removes an
// object a live lease holds; and only files the store made are ever removed.
//
// Usage: eco-artifact-cache-test [scratch-dir]
// Exits 0 when every case passes. Each case works in a fresh directory under
// the scratch directory (default: a new directory in the system temporary
// directory), which is removed at the end unless a case failed.
//
//===----------------------------------------------------------------------===//
#include "EcoArtifactCache.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"

#include <rapidcheck.h>

#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = llvm::sys::fs;
namespace path = llvm::sys::path;
using namespace eco::artifact;

namespace {

// ========== Harness ==========

int g_failures = 0;
std::string g_current;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            llvm::errs() << "  FAIL " << g_current << ": " #cond " ("        \
                         << __FILE__ << ":" << __LINE__ << ")\n";              \
        }                                                                      \
    } while (0)

std::string g_scratch;
unsigned g_caseNo = 0;

std::string join(llvm::StringRef a, llvm::StringRef b) {
    llvm::SmallString<256> p(a);
    path::append(p, b);
    return std::string(p);
}

// Returns a fresh empty directory for one case.
std::string freshDir() {
    std::string d = join(g_scratch, "case" + std::to_string(g_caseNo++));
    fs::create_directories(d);
    return d;
}

std::string readAll(const std::string &p) {
    auto b = llvm::MemoryBuffer::getFile(p, false, false);
    return b ? (*b)->getBuffer().str() : std::string("<unreadable>");
}

void writeAll(const std::string &p, llvm::StringRef bytes) {
    std::error_code ec;
    llvm::raw_fd_ostream os(p, ec, fs::OF_None);
    if (ec) {
        llvm::errs() << "  cannot write " << p << ": " << ec.message() << "\n";
        return;
    }
    os << bytes;
}

// Replaces the file at `p` atomically, as a buggy publisher would.
void replaceAll(const std::string &p, llvm::StringRef bytes) {
    std::string t = p + ".test-replace";
    fs::create_directories(path::parent_path(p));
    writeAll(t, bytes);
    fs::rename(t, p);
}

Key keyOf(llvm::StringRef s) { return Key::sha256Of(s); }

// The object bytes the tests publish under `name`.
std::string objectBytes(llvm::StringRef name, size_t size = 1000) {
    std::string out;
    std::mt19937_64 rng(llvm::xxh3_64bits(
        reinterpret_cast<const uint8_t *>(name.data()), name.size()));
    while (out.size() < size)
        out.push_back(static_cast<char>(rng()));
    return out;
}

std::unique_ptr<Store> openStore(const std::string &root,
                                 const std::string &lease = "",
                                 uint64_t maxBytes = 1ull << 30) {
    StoreOptions o;
    o.root = root;
    o.leaseName = lease;
    o.maxBytes = maxBytes;
    o.orphanGrace = std::chrono::seconds(0);
    return Store::open(o);
}

// Publishes `bytes` under `key` through a source file in `dir`.
bool publish(Store &s, const Key &key, llvm::StringRef bytes,
             llvm::StringRef payload, const std::string &dir) {
    std::string src = join(dir, "src-" + key.hex().substr(0, 12) + "-" +
                                    std::to_string(std::hash<std::thread::id>()(
                                        std::this_thread::get_id())));
    writeAll(src, bytes);
    bool ok = s.publishObject(key, src, payload);
    fs::remove(src);
    return ok;
}

bool isHit(const std::variant<ObjectHit, Miss> &r) {
    return std::holds_alternative<ObjectHit>(r);
}
MissReason reasonOf(const std::variant<ObjectHit, Miss> &r) {
    return std::get<Miss>(r).reason;
}

void putU32(std::string &out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void putU64(std::string &out, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

// Builds a record exactly as the store does, but with any version, so that
// old and future formats can be planted.
std::string craftRecord(uint32_t version, uint32_t kind, const Key &key,
                        llvm::StringRef blob, llvm::StringRef payload) {
    std::string out("ECOARTF\x01", 8);
    putU32(out, version);
    putU32(out, kind);
    putU32(out, 64);
    out += key.hex();
    auto h = llvm::xxh3_128bits(reinterpret_cast<const uint8_t *>(blob.data()),
                                blob.size());
    putU64(out, blob.size());
    putU64(out, h.low64);
    putU64(out, h.high64);
    putU64(out, payload.size());
    out += payload;
    auto r = llvm::xxh3_128bits(reinterpret_cast<const uint8_t *>(out.data()),
                                out.size());
    putU64(out, r.low64);
    putU64(out, r.high64);
    return out;
}

void releaseLease(const std::variant<ObjectHit, Miss> &r) {
    if (auto *h = std::get_if<ObjectHit>(&r))
        fs::remove(h->path);
}

// ========== Cases ==========

void testRoundTrip() {
    std::string root = freshDir();
    auto s = openStore(root);
    CHECK(s);
    Key k = keyOf("roundtrip");
    std::string bytes = objectBytes("roundtrip", 4096);
    CHECK(isHit(s->lookupObject(k)) == false);
    CHECK(reasonOf(s->lookupObject(k)) == MissReason::Absent);
    CHECK(publish(*s, k, bytes, "side reports", root));
    auto r = s->lookupObject(k);
    CHECK(isHit(r));
    if (auto *h = std::get_if<ObjectHit>(&r)) {
        CHECK(readAll(h->path) == bytes);
        CHECK(h->payload == "side reports");
        CHECK(llvm::StringRef(h->path).starts_with(s->leaseDir()));
        CHECK(s->keyOfPath(h->path) && *s->keyOfPath(h->path) == k);
    }
    // The empty object and the empty payload are values too.
    Key e = keyOf("empty");
    CHECK(publish(*s, e, "", "", root));
    auto re = s->lookupObject(e);
    CHECK(isHit(re) && std::get<ObjectHit>(re).payload.empty() &&
          readAll(std::get<ObjectHit>(re).path).empty());
}

void testScratchPublishNeedsNoCopy() {
    std::string root = freshDir();
    auto s = openStore(root);
    Key k = keyOf("scratch");
    auto scratch = s->createScratchFile("unit");
    CHECK(scratch.has_value());
    if (!scratch)
        return;
    writeAll(*scratch, objectBytes("scratch"));
    CHECK(s->publishObject(k, *scratch, "p"));
    // The scratch file stays, maps to its key, and pins the entry.
    CHECK(fs::exists(*scratch));
    CHECK(s->keyOfPath(*scratch) && *s->keyOfPath(*scratch) == k);
    fs::file_status st;
    CHECK(!fs::status(s->objectPath(k), st) && st.getLinkCount() == 2);
}

// Flips one byte of the object or truncates it; every variant must miss as
// rejected, remove the entry, and leave the store usable.
void testPoisonedObject() {
    std::string root = freshDir();
    auto s = openStore(root);
    std::string bytes = objectBytes("obj", 512);
    for (int variant = 0; variant < 3; ++variant) {
        Key k = keyOf("obj-poison-" + std::to_string(variant));
        CHECK(publish(*s, k, bytes, "p", root));
        std::string bad = bytes;
        if (variant == 0)
            bad[100] ^= 0x01;
        else if (variant == 1)
            bad.resize(bad.size() - 1);
        else
            bad += '\0';
        replaceAll(s->objectPath(k), bad);
        auto r = s->lookupObject(k);
        CHECK(!isHit(r) && reasonOf(r) == MissReason::Rejected);
        CHECK(!fs::exists(s->objectRecordPath(k)));
        CHECK(!fs::exists(s->objectPath(k)));
        CHECK(reasonOf(s->lookupObject(k)) == MissReason::Absent);
        CHECK(publish(*s, k, bytes, "p", root));
        auto again = s->lookupObject(k);
        CHECK(isHit(again) && readAll(std::get<ObjectHit>(again).path) == bytes);
    }
}

// Every single-byte flip and every truncation of a record is rejected.
void testPoisonedRecordExhaustive() {
    std::string root = freshDir();
    auto s = openStore(root);
    Key k = keyOf("rec");
    std::string bytes = objectBytes("rec", 64);
    CHECK(publish(*s, k, bytes, "payload-for-record", root));
    const std::string good = readAll(s->objectRecordPath(k));
    unsigned rejected = 0, total = 0;
    for (size_t i = 0; i < good.size(); ++i) {
        for (uint8_t x : {0x01, 0x80, 0xff}) {
            std::string bad = good;
            bad[i] = static_cast<char>(bad[i] ^ x);
            CHECK(publish(*s, k, bytes, "payload-for-record", root));
            replaceAll(s->objectRecordPath(k), bad);
            auto r = s->lookupObject(k);
            releaseLease(r);
            ++total;
            rejected += !isHit(r) && reasonOf(r) == MissReason::Rejected;
        }
    }
    for (size_t n = 0; n < good.size(); ++n) {
        CHECK(publish(*s, k, bytes, "payload-for-record", root));
        replaceAll(s->objectRecordPath(k), llvm::StringRef(good).take_front(n));
        auto r = s->lookupObject(k);
        releaseLease(r);
        ++total;
        rejected += !isHit(r) && reasonOf(r) == MissReason::Rejected;
    }
    CHECK(rejected == total);
}

// A record under the wrong key, of the wrong kind, or of another layout
// version is rejected even though its checksum holds.
void testForeignRecords() {
    std::string root = freshDir();
    auto s = openStore(root);
    std::string bytes = objectBytes("foreign");
    Key k = keyOf("foreign");
    Key other = keyOf("other");
    CHECK(publish(*s, k, bytes, "p", root));
    struct Variant {
        uint32_t version, kind;
        Key key;
    };
    for (const Variant &v :
         {Variant{2, 1, k}, Variant{4, 1, k}, Variant{kLayoutVersion, 2, k},
          Variant{kLayoutVersion, 1, other}}) {
        CHECK(publish(*s, k, bytes, "p", root));
        replaceAll(s->objectRecordPath(k),
                   craftRecord(v.version, v.kind, v.key, bytes, "p"));
        auto r = s->lookupObject(k);
        CHECK(!isHit(r) && reasonOf(r) == MissReason::Rejected);
    }
    // The crafted record with the right fields is accepted, which shows the
    // variants above failed for the field they changed.
    CHECK(publish(*s, k, bytes, "p", root));
    replaceAll(s->objectRecordPath(k),
               craftRecord(kLayoutVersion, 1, k, bytes, "p"));
    CHECK(isHit(s->lookupObject(k)));
}

void testTornEntries() {
    std::string root = freshDir();
    auto s = openStore(root);
    std::string bytes = objectBytes("torn");
    // A record whose object vanished.
    Key a = keyOf("torn-a");
    CHECK(publish(*s, a, bytes, "p", root));
    fs::remove(s->objectPath(a));
    CHECK(reasonOf(s->lookupObject(a)) == MissReason::Absent);
    CHECK(!fs::exists(s->objectRecordPath(a)));
    // An object without a record is invisible, and a pass removes it.
    Key b = keyOf("torn-b");
    CHECK(publish(*s, b, bytes, "p", root));
    fs::remove(s->objectRecordPath(b));
    CHECK(reasonOf(s->lookupObject(b)) == MissReason::Absent);
    PruneReport rep = s->prune(true);
    CHECK(rep.orphansRemoved == 1);
    CHECK(!fs::exists(s->objectPath(b)));
}

// The PR #32 flat layout and earlier versioned layouts are misses and are
// removed; files the store did not make are not.
void testOldFormats() {
    std::string root = freshDir();
    std::string h(64, 'a');
    std::vector<std::string> legacy = {
        h + ".o",          h + ".meta",         "m-" + h + ".manifest",
        "s-" + h + "-0.o", h + ".o.tmp.123.4",  "m-" + h + ".manifest.tmp.9",
        h + ".meta.tmp.77.0"};
    std::vector<std::string> foreign = {"notes.txt", "abc.o", h + ".o.bak",
                                        "s-" + h + "-x.o", "m-short.manifest"};
    for (auto &f : legacy)
        writeAll(join(root, f), "legacy");
    for (auto &f : foreign)
        writeAll(join(root, f), "user");
    // An earlier versioned layout with an entry and a stray user file, and
    // a later one that must survive (a newer compiler may be using it).
    std::string v2 = join(join(join(root, "v2"), "obj"), "aa");
    fs::create_directories(v2);
    writeAll(join(v2, h + ".o"), "old");
    writeAll(join(v2, h + ".rec"), "old");
    writeAll(join(join(root, "v2"), "keep-me.txt"), "user");
    std::string v9 = join(join(join(root, "v9"), "obj"), "aa");
    fs::create_directories(v9);
    writeAll(join(v9, h + ".o"), "new");

    auto s = openStore(root);
    // The flat layout's object for this very key is not a hit.
    Key k = *Key::parse(h);
    CHECK(reasonOf(s->lookupObject(k)) == MissReason::Absent);
    PruneReport rep = s->prune(true);
    CHECK(rep.legacyRemoved == legacy.size() + 1);
    for (auto &f : legacy)
        CHECK(!fs::exists(join(root, f)));
    for (auto &f : foreign)
        CHECK(fs::exists(join(root, f)));
    CHECK(!fs::exists(join(v2, h + ".o")));
    CHECK(fs::exists(join(join(root, "v2"), "keep-me.txt")));
    CHECK(fs::exists(join(v9, h + ".o")));
}

void testManifests() {
    std::string root = freshDir();
    auto s = openStore(root);
    std::vector<Key> keys;
    for (int i = 0; i < 4; ++i) {
        keys.push_back(keyOf("m-obj-" + std::to_string(i)));
        CHECK(publish(*s, keys.back(), objectBytes("m" + std::to_string(i)),
                      "r" + std::to_string(i), root));
    }
    Key m = keyOf("manifest");
    CHECK(s->publishManifest(m, keys, "split"));
    auto r = s->lookupManifest(m);
    CHECK(std::holds_alternative<ManifestHit>(r));
    if (auto *h = std::get_if<ManifestHit>(&r)) {
        CHECK(h->keys == keys);
        CHECK(h->payload == "split");
        CHECK(h->objects.size() == 4);
        for (size_t i = 0; i < h->objects.size(); ++i) {
            CHECK(readAll(h->objects[i].path) ==
                  objectBytes("m" + std::to_string(i)));
            CHECK(h->objects[i].payload == "r" + std::to_string(i));
            fs::remove(h->objects[i].path);
        }
    }
    // One poisoned object makes the whole manifest a miss and removes it.
    replaceAll(s->objectPath(keys[2]), "garbage");
    auto r2 = s->lookupManifest(m);
    CHECK(std::holds_alternative<Miss>(r2));
    CHECK(!fs::exists(s->manifestRecordPath(m)));
    // A manifest naming a missing object misses too, and leaks no leases.
    CHECK(s->publishManifest(m, keys, "split"));
    size_t leasesBefore = 0;
    std::error_code ec;
    for (fs::directory_iterator it(s->leaseDir(), ec), e; !ec && it != e;
         it.increment(ec))
        ++leasesBefore;
    CHECK(std::holds_alternative<Miss>(s->lookupManifest(m)));
    size_t leasesAfter = 0;
    for (fs::directory_iterator it(s->leaseDir(), ec), e; !ec && it != e;
         it.increment(ec))
        ++leasesAfter;
    CHECK(leasesAfter == leasesBefore);
    // A poisoned manifest record is rejected.
    CHECK(publish(*s, keys[2], objectBytes("m2"), "r2", root));
    CHECK(s->publishManifest(m, keys, "split"));
    std::string rec = readAll(s->manifestRecordPath(m));
    rec[rec.size() / 2] ^= 0x10;
    replaceAll(s->manifestRecordPath(m), rec);
    auto r3 = s->lookupManifest(m);
    CHECK(std::holds_alternative<Miss>(r3) &&
          std::get<Miss>(r3).reason == MissReason::Rejected);
    // Purge removes a good one.
    CHECK(s->publishManifest(m, keys, "split"));
    s->purgeManifest(m);
    CHECK(std::get<Miss>(s->lookupManifest(m)).reason == MissReason::Absent);
}

// Sets the record's LRU clock to `t` seconds after the epoch.
void setLastUse(const std::string &recPath, int64_t t) {
    int fd = -1;
    if (fs::openFileForReadWrite(recPath, fd, fs::CD_OpenExisting, fs::OF_None))
        return;
    (void)fs::setLastAccessAndModificationTime(
        fd, llvm::sys::TimePoint<>(std::chrono::seconds(t)));
    llvm::sys::Process::SafelyCloseFileDescriptor(fd);
}

void testEvictionLruAndInUse() {
    std::string root = freshDir();
    // Ten entries of about 1100 bytes each; a budget for about five.
    auto s = openStore(root, "", 5600);
    std::vector<Key> keys;
    for (int i = 0; i < 10; ++i) {
        keys.push_back(keyOf("lru-" + std::to_string(i)));
        CHECK(publish(*s, keys.back(), objectBytes("lru" + std::to_string(i)),
                      "", root));
        setLastUse(s->objectRecordPath(keys.back()), 1000000 + i);
    }
    // Entry 0 is the oldest but in use: a live lease holds it.
    auto held = s->lookupObject(keys[0]);
    CHECK(isHit(held));
    setLastUse(s->objectRecordPath(keys[0]), 1000000);
    // A hit refreshes the clock: entry 1 becomes the newest.
    auto refreshed = s->lookupObject(keys[1]);
    releaseLease(refreshed);
    PruneReport rep = s->prune(true);
    CHECK(rep.ran);
    CHECK(rep.bytesAfter <= 5600 - 560);
    CHECK(rep.skippedInUse >= 1);
    CHECK(fs::exists(s->objectRecordPath(keys[0])));
    CHECK(fs::exists(s->objectRecordPath(keys[1])));
    CHECK(!fs::exists(s->objectRecordPath(keys[2])));
    CHECK(fs::exists(s->objectRecordPath(keys[9])));
    // The held lease still reads the verified bytes.
    CHECK(readAll(std::get<ObjectHit>(held).path) == objectBytes("lru0"));
    // Released, it can go.
    releaseLease(held);
    auto s2 = openStore(root, "", 1);
    PruneReport rep2 = s2->prune(true);
    CHECK(rep2.bytesAfter == 0);
    CHECK(!fs::exists(s->objectRecordPath(keys[0])));
    // The interval gates an unforced pass.
    CHECK(!s2->prune(false).ran);
}

// Eviction after a lookup has leased an entry cannot change what the lookup
// returned: the private link keeps the verified inode.
void testEvictionDuringUse() {
    std::string root = freshDir();
    auto a = openStore(root, "1-0-aaaa");
    Key k = keyOf("busy");
    CHECK(publish(*a, k, objectBytes("busy"), "", root));
    auto hit = a->lookupObject(k);
    CHECK(isHit(hit));
    // A buggy evictor (or the user) deletes the entry outright.
    fs::remove(a->objectRecordPath(k));
    fs::remove(a->objectPath(k));
    CHECK(readAll(std::get<ObjectHit>(hit).path) == objectBytes("busy"));
}

void testLeaseLifetime() {
    std::string root = freshDir();
    std::string leases = join(join(root, kLayoutDir), "leases");
    std::string mine;
    {
        auto s = openStore(root);
        Key k = keyOf("lease");
        CHECK(publish(*s, k, objectBytes("lease"), "", root));
        CHECK(isHit(s->lookupObject(k)));
        mine = s->leaseDir();
        CHECK(fs::exists(mine));
    }
    // Destroying the store releases its leases.
    CHECK(!fs::exists(mine));
    // A dead process's lease is removed; a live one's and an unknown name
    // are kept. Pid 2^31-2 is far above any default pid_max.
    std::string dead = join(leases, "2147483646-0-dead");
    std::string live = join(
        leases, std::to_string(llvm::sys::Process::getProcessId()) + "-0-live");
    std::string odd = join(leases, "not-a-lease-name-at-all");
    for (auto &d : {dead, live, odd}) {
        fs::create_directories(d);
        writeAll(join(d, "0.o"), "x");
    }
    CHECK(!leaseOwnerAlive("2147483646-0-dead"));
    CHECK(leaseOwnerAlive(path::filename(live)));
    auto s = openStore(root);
    PruneReport rep = s->prune(true);
    CHECK(rep.leasesRemoved == 1);
    CHECK(!fs::exists(dead));
    CHECK(fs::exists(live));
    CHECK(fs::exists(odd));
}

// Racing stores (separate lease names behave like separate processes)
// publish, look up, poison and evict the same small key set. No hit may ever
// return bytes other than those published under its key.
void testConcurrency() {
    std::string root = freshDir();
    constexpr int kThreads = 12, kOps = 400, kKeys = 24;
    std::atomic<unsigned> wrong{0}, hits{0}, rejected{0}, publishes{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t)
        ts.emplace_back([&, t] {
            auto s = openStore(root,
                               std::to_string(llvm::sys::Process::getProcessId()) +
                                   "-0-t" + std::to_string(t),
                               /*maxBytes=*/12 * 1100);
            std::mt19937 rng(t);
            std::string dir = join(root, "src" + std::to_string(t));
            fs::create_directories(dir);
            for (int op = 0; op < kOps; ++op) {
                int k = rng() % kKeys;
                Key key = keyOf("c" + std::to_string(k));
                std::string want = objectBytes("c" + std::to_string(k));
                switch (rng() % 10) {
                case 0:
                case 1:
                case 2:
                    publishes += publish(*s, key, want, "p" + std::to_string(k),
                                         dir);
                    break;
                case 3: // A bad publisher renames garbage over a half.
                    replaceAll(rng() % 2 ? s->objectPath(key)
                                         : s->objectRecordPath(key),
                               "garbage" + std::to_string(op));
                    break;
                case 4:
                    s->prune(true);
                    break;
                default: {
                    auto r = s->lookupObject(key);
                    if (auto *h = std::get_if<ObjectHit>(&r)) {
                        ++hits;
                        if (readAll(h->path) != want ||
                            h->payload != "p" + std::to_string(k))
                            ++wrong;
                        fs::remove(h->path);
                    } else if (std::get<Miss>(r).reason ==
                               MissReason::Rejected) {
                        ++rejected;
                    }
                }
                }
            }
        });
    for (auto &t : ts)
        t.join();
    CHECK(wrong == 0);
    CHECK(hits > 0);
    CHECK(rejected > 0);
    CHECK(publishes > 0);
    // Every store is gone, so every lease directory is too.
    std::string leases = join(join(root, kLayoutDir), "leases");
    std::error_code ec;
    unsigned left = 0;
    for (fs::directory_iterator it(leases, ec), e; !ec && it != e;
         it.increment(ec))
        ++left;
    CHECK(left == 0);
    llvm::outs() << "    concurrency: hits=" << hits.load()
                 << " rejected=" << rejected.load()
                 << " publishes=" << publishes.load() << "\n";
}

// A store root that cannot be created disables the cache instead of failing.
void testUnusableRoot() {
    std::string root = freshDir();
    std::string file = join(root, "a-file");
    writeAll(file, "x");
    CHECK(Store::open({join(file, "store")}) == nullptr);
    CHECK(Store::open({""}) == nullptr);
}

void testKeys() {
    CHECK(!Key::parse(""));
    CHECK(!Key::parse(std::string(63, 'a')));
    CHECK(!Key::parse(std::string(64, 'A')));
    CHECK(!Key::parse(std::string(63, 'a') + "/"));
    CHECK(Key::parse(std::string(64, '0')));
    CHECK(keyOf("x").hex().size() == 64);
    CHECK(!(keyOf("x") == keyOf("y")));
}

void testPayloadCodecProperties() {
    bool roundTrip = rc::check(
        "string lists round-trip",
        [](const std::vector<std::vector<std::string>> &lists) {
            auto bytes = encodeStringLists(lists);
            auto back = decodeStringLists(bytes, lists.size());
            RC_ASSERT(back.has_value());
            RC_ASSERT(*back == lists);
            // A different list count or a truncation never decodes.
            RC_ASSERT(!decodeStringLists(bytes, lists.size() + 1));
            if (!bytes.empty())
                RC_ASSERT(!decodeStringLists(
                    llvm::StringRef(bytes).drop_back(), lists.size()));
        });
    CHECK(roundTrip);
    bool total = rc::check("arbitrary bytes decode or fail, never crash",
                           [](const std::string &bytes, uint8_t n) {
                               (void)decodeStringLists(bytes, n % 8);
                           });
    CHECK(total);
}

// Arbitrary in-place corruption of either half never yields a wrong hit.
void testCorruptionProperty() {
    std::string root = freshDir();
    auto s = openStore(root);
    bool ok = rc::check(
        "corrupt entries are never wrong hits",
        [&](const std::string &content, const std::string &payload,
            bool hitObject, size_t offset, uint8_t mask, bool truncate) {
            Key k = keyOf("prop" + content + "\x01" + payload);
            RC_ASSERT(publish(*s, k, content, payload, root));
            std::string target =
                hitObject ? s->objectPath(k) : s->objectRecordPath(k);
            std::string bytes = readAll(target);
            if (truncate && !bytes.empty())
                bytes.resize(offset % bytes.size());
            else if (!bytes.empty() && mask != 0)
                bytes[offset % bytes.size()] ^= static_cast<char>(mask);
            const bool changed = bytes != readAll(target);
            replaceAll(target, bytes);
            auto r = s->lookupObject(k);
            if (auto *h = std::get_if<ObjectHit>(&r)) {
                RC_ASSERT(!changed);
                RC_ASSERT(readAll(h->path) == content);
                RC_ASSERT(h->payload == payload);
                fs::remove(h->path);
            } else {
                RC_ASSERT(changed);
            }
        });
    CHECK(ok);
}

} // namespace

int main(int argc, char **argv) {
    if (argc > 1) {
        g_scratch = argv[1];
        fs::create_directories(g_scratch);
    } else {
        llvm::SmallString<256> d;
        if (fs::createUniqueDirectory("eco-artifact-cache-test", d)) {
            llvm::errs() << "cannot create a scratch directory\n";
            return 2;
        }
        g_scratch = std::string(d);
    }
    struct Case {
        const char *name;
        void (*run)();
    };
    const Case cases[] = {
        {"keys", testKeys},
        {"round trip", testRoundTrip},
        {"scratch publish", testScratchPublishNeedsNoCopy},
        {"poisoned object", testPoisonedObject},
        {"poisoned record (exhaustive)", testPoisonedRecordExhaustive},
        {"foreign records", testForeignRecords},
        {"torn entries", testTornEntries},
        {"old formats", testOldFormats},
        {"manifests", testManifests},
        {"eviction: LRU and in-use", testEvictionLruAndInUse},
        {"eviction during use", testEvictionDuringUse},
        {"lease lifetime", testLeaseLifetime},
        {"concurrency", testConcurrency},
        {"unusable root", testUnusableRoot},
        {"payload codec properties", testPayloadCodecProperties},
        {"corruption property", testCorruptionProperty},
    };
    for (const Case &c : cases) {
        g_current = c.name;
        int before = g_failures;
        c.run();
        llvm::outs() << (g_failures == before ? "  ok   " : "  FAIL ") << c.name
                     << "\n";
        llvm::outs().flush();
    }
    if (g_failures == 0) {
        fs::remove_directories(g_scratch);
        llvm::outs() << "eco-artifact-cache-test: all passed\n";
        return 0;
    }
    llvm::outs() << "eco-artifact-cache-test: " << g_failures
                 << " check(s) failed; scratch kept at " << g_scratch << "\n";
    return 1;
}
