//===- EcoArtifactCache.h - Verified content-addressed backend artifact store ===//
//
// The L5 store of design_docs/incremental-builds/11-reuse-mechanics.md §6:
// per-unit object files with their workers' side reports, and whole-input
// manifests naming the ordered objects of one backend run.
//
// Every artifact is addressed by a *key*, a SHA-256 the caller computes over
// everything the artifact depends on. The store never interprets keys; it
// only guarantees that what it returns under a key is byte for byte what was
// published under it.
//
// Layout, under the store root (`ECO_OBJ_CACHE_DIR`):
//
//   v3/obj/<k0k1>/<key>.o     the object, linkable as it is
//   v3/obj/<k0k1>/<key>.rec   its record (below), the commit point
//   v3/man/<k0k1>/<key>.rec   a manifest record
//   v3/leases/<lease>/        one process's private hard links and scratch files
//   v3/last-prune             the time of the last eviction pass
//
// A *record* holds a magic number, the layout version, the kind, the key, the
// size and XXH3-128 of the companion object (if any), an opaque payload, and
// an XXH3-128 of everything before it. A lookup hits only if the record
// parses, every field matches, the record checksum holds, and the object's
// size and checksum equal the recorded ones. Anything else is a miss, and an
// entry that fails verification is removed (it is *poisoned*), so a bad entry
// is never an unchecked hit and never fails a build.
//
// Publication is lock-free (Eco's file lock kernels are no-ops): the object is
// hard-linked (or copied) into a private name and renamed into place, then the
// record is written to a private name and renamed into place. An object
// without a record is invisible. Concurrent publishers of one key race only on
// atomic renames; any mix of their files is either consistent or rejected by
// the checksums.
//
// A hit is *leased*: the object is hard-linked into this process's lease
// directory and verified there, and the caller links that private path. The
// private link pins the inode, so eviction or poisoning of the shared entry
// cannot change or remove what the caller verified and is about to read. An
// object with more than one link is in use and is never evicted. Lease
// directories are removed when the store is destroyed, and those of dead
// processes by the next eviction pass. Where hard links are unsupported, the
// object is copied instead, which is slower but equally safe.
//
// Eviction is size-bounded LRU on the records' modification times, which a
// hit refreshes. It runs at most once per prune interval, skips objects in
// use, removes unreferenced halves of torn entries after a grace period,
// removes earlier layout versions and the files of the PR #32 flat layout
// once they are older than that grace period too (an old compiler may share
// the directory), and never touches a file whose name the store did not
// make.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_ARTIFACT_CACHE_H
#define ECO_ARTIFACT_CACHE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace eco::artifact {

// The directory name of the current layout under the store root. Bump it
// (and `kLayoutVersion`) whenever the record or payload format changes; the
// pruner removes every earlier layout.
inline constexpr const char *kLayoutDir = "v3";
inline constexpr uint32_t kLayoutVersion = 3;

/**
 * A 256-bit content key, kept as 64 lowercase hex digits. Only `parse` and
 * `sha256Of` make one, so a `Key` is always well formed and safe to use as a
 * file name.
 */
class Key {
public:
    // Returns the key spelled by `hex`, or nothing unless it is exactly 64
    // lowercase hex digits.
    static std::optional<Key> parse(llvm::StringRef hex);
    // Returns the SHA-256 of `bytes`.
    static Key sha256Of(llvm::StringRef bytes);

    // The 64 hex digits.
    const std::string &hex() const { return hex_; }
    bool operator==(const Key &o) const { return hex_ == o.hex_; }
    bool operator<(const Key &o) const { return hex_ < o.hex_; }

private:
    explicit Key(std::string hex) : hex_(std::move(hex)) {}
    std::string hex_;
};

/**
 * Why a lookup missed.
 */
enum class MissReason {
    Absent,   // No committed entry (or one half of it vanished concurrently).
    Rejected, // The entry failed verification and was removed.
    IoError,  // The entry could not be read or leased; it was left alone.
};

// Returns a short lowercase name for `r`, for reports.
const char *missReasonName(MissReason r);

/**
 * A missed lookup.
 */
struct Miss {
    MissReason reason;
    std::string detail; // What failed, for reports; empty when absent.
};

/**
 * A verified object. `path` is this process's private link to the object,
 * valid until the caller removes it or the store is destroyed; `payload` is
 * the published side data.
 */
struct ObjectHit {
    std::string path;
    std::string payload;
};

/**
 * A verified manifest: the objects in published order, each verified and
 * leased like an `ObjectHit`, plus the manifest's own payload.
 */
struct ManifestHit {
    std::vector<Key> keys;
    std::vector<ObjectHit> objects;
    std::string payload;
};

/**
 * The store's tuning. None of it affects what a lookup returns, only how
 * long entries are kept.
 */
struct StoreOptions {
    std::string root;                    // The store root; created on demand.
    uint64_t maxBytes = 4ull << 30;      // Eviction brings the size under this.
    std::chrono::seconds pruneInterval{600}; // Minimum time between passes.
    std::chrono::seconds orphanGrace{3600};  // Age before torn halves go.
    // Test hook: the lease directory's name, normally derived from this
    // process's identity. Two stores with different names in one process
    // behave like two processes.
    std::string leaseName;
};

/**
 * What an eviction pass did, for reports and tests.
 */
struct PruneReport {
    bool ran = false;            // False when the interval had not elapsed.
    uint64_t bytesBefore = 0;    // Committed bytes found.
    uint64_t bytesAfter = 0;     // Committed bytes left.
    unsigned evicted = 0;        // Entries evicted for size.
    unsigned skippedInUse = 0;   // Over-budget entries kept because leased.
    unsigned orphansRemoved = 0; // Torn halves removed.
    unsigned leasesRemoved = 0;  // Dead processes' lease directories removed.
    unsigned legacyRemoved = 0;  // Old-layout files removed.
};

/**
 * Counters over one store's lifetime.
 */
struct StoreCounters {
    std::atomic<unsigned> hits{0}, absent{0}, rejected{0}, ioErrors{0},
        published{0}, publishFailures{0};
};

/**
 * One process's handle on a store root. Thread-safe: every method may be
 * called concurrently.
 */
class Store {
public:
    // Opens the store at `opts.root`, creating the layout directories.
    // Returns null if they cannot be created; callers then run uncached.
    static std::unique_ptr<Store> open(StoreOptions opts);
    // Removes this store's lease directory and everything in it.
    ~Store();
    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;

    // ========== Objects ==========

    // Looks up the object under `key`, verifies it, and leases it.
    std::variant<ObjectHit, Miss> lookupObject(const Key &key);

    // Returns a new empty file in this process's lease directory, on the
    // store's file system, for a worker to write an object into; publishing
    // it then needs no copy. The caller removes it when done with it.
    std::optional<std::string> createScratchFile(llvm::StringRef stem);

    // Publishes the object at `objectPath` with `payload` under `key`.
    // `objectPath` is left in place. Returns false, after cleaning up, if
    // anything failed; the cache then simply lacks the entry.
    bool publishObject(const Key &key, llvm::StringRef objectPath,
                       llvm::StringRef payload);

    // ========== Manifests ==========

    // Looks up the manifest under `key` and leases every object it names.
    // Misses (and removes the manifest) if any object misses.
    std::variant<ManifestHit, Miss> lookupManifest(const Key &key);

    // Publishes a manifest naming `objects`, in order, with `payload`. The
    // objects must already be published.
    bool publishManifest(const Key &key, llvm::ArrayRef<Key> objects,
                         llvm::StringRef payload);

    // Removes the manifest under `key`, for a caller whose link of a hit
    // failed and that is about to rebuild cold.
    void purgeManifest(const Key &key);

    // ========== Leased paths ==========

    // Returns the key of the object a path returned by this store holds (a
    // lease from a hit, or a scratch file since published), if any.
    std::optional<Key> keyOfPath(llvm::StringRef path) const;

    // ========== Eviction ==========

    // Runs an eviction pass if `force` or the prune interval has elapsed.
    PruneReport prune(bool force = false);

    // ========== Introspection ==========

    const StoreOptions &options() const { return opts_; }
    const StoreCounters &counters() const { return counters_; }
    // This process's lease directory (created on first use).
    std::string leaseDir();
    // The paths an entry under `key` uses, for tests.
    std::string objectPath(const Key &key) const;
    std::string objectRecordPath(const Key &key) const;
    std::string manifestRecordPath(const Key &key) const;

private:
    explicit Store(StoreOptions opts);
    std::optional<std::string> privateName(llvm::StringRef suffix);
    void remember(const std::string &path, const Key &key);
    void poison(const std::string &recPath, const std::string &objPath);

    StoreOptions opts_;
    std::string layoutRoot_;
    std::string leaseDir_;
    std::once_flag leaseOnce_;
    bool leaseOk_ = false;
    std::atomic<uint64_t> nextName_{0};
    mutable std::mutex pathsMutex_;
    std::unordered_map<std::string, Key> pathKeys_;
    StoreCounters counters_;
};

// ========== Payload codec ==========

// Encodes lists of strings as a self-delimiting little-endian blob: a u32
// count of lists, then per list a u32 count, then per string a u32 length
// and its bytes.
std::string encodeStringLists(
    llvm::ArrayRef<std::vector<std::string>> lists);

// Decodes `encodeStringLists`'s output, or returns nothing if `bytes` is not
// exactly one well-formed encoding of `expectedLists` lists.
std::optional<std::vector<std::vector<std::string>>>
decodeStringLists(llvm::StringRef bytes, size_t expectedLists);

// ========== Process identity ==========

// Returns whether the process a lease directory named `leaseName` belongs to
// is still running. Unknown formats count as alive, so they are kept.
bool leaseOwnerAlive(llvm::StringRef leaseName);

} // namespace eco::artifact

#endif // ECO_ARTIFACT_CACHE_H
