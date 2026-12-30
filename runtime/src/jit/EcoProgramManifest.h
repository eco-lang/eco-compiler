//===- EcoProgramManifest.h - The unit manifest of a program set -----------===//
//
// eco-run keeps compiled objects in a cache between runs, and finds each by its entry key, a digest of everything that
// decided the object's bytes. Computing that key means first building the MLIR module of the code to be compiled and
// digesting it, which is wasted work when the object turns out to be in the cache. The manifest remembers the keys that
// were computed before, so that a later run of the same program can ask the cache for an object without that work.
//
// The engine compiles a program in units, as `EcoUnitCache.h` describes. An object's entry key is computed from its
// kind, from the build of eco-run, the machine it compiles for and those of its settings that the cache's keys cover,
// from the unit's code, and from the request, which is the set of names and options given to the compiler with that
// code. The manifest belongs to one program set (see `EcoProgramCache.h`). Within a set all of these but the request
// are, for one object, the same in every run, as a unit number stands for the same code. So if the request is the
// same as before too, the entry key is the same. Each entry of the manifest therefore records, for one object, a
// digest of the request and the entry key that was computed for it. A key is given out only for a request with the
// recorded digest.
//
// A key from the manifest does not promise that the cache still holds the object. If it does not, the key can still
// serve to store the newly compiled one. The manifest itself fetches no object.
//
// The request for a unit's tier-1 object can carry feedback: what was observed of the unit's calls while the program
// ran. It can differ from run to run, and the request then differs with it. A tier-1 entry therefore also records which
// feedback its request had. The text of a request names feedback only by its digest, so a run whose own request finds
// nothing can put what was recorded in place of its own feedback and ask again. That finds the recorded key only if the
// rest of the request is as it was, because the digest of the whole request must still match.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_MANIFEST_H
#define ECO_PROGRAM_MANIFEST_H

#include "EcoUnitCache.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace eco::jit {

/// Which feedback the request for a tier-1 object carried: none, or the feedback with a given digest.
struct ManifestHotFeedback {
    bool present = false;
    Digest digest{};   ///< The value of `UnitFeedback::digest` as bytes. It means nothing unless `present` is true.
    /// Returns whether both stand for no feedback, or both for feedback with the same digest.
    bool operator==(const ManifestHotFeedback &o) const {
        return present == o.present && (!present || digest == o.digest);
    }
};

/// A table of the entry keys computed for the objects of one program set, each with the digest of the request it was
/// computed for.
///
/// An object is named by its kind and a number. For the kinds `CodeUnit` and `HotUnit` the number is the unit's. For
/// `DataUnit` it is the index of one of the slices into which the data unit's definitions are divided. There is at most
/// one entry for each kind and number, and it can come from an earlier run or from this one.
///
/// A new manifest is empty. It does not know which program set it is for, so the caller must use it with one set only.
/// The member functions may be called from several threads at once.
class ProgramManifest {
public:
    /// Returns whether a manifest can have entries of kind `kind`, which is so for the three kinds of objects of units.
    static bool holds(CachedKind kind) {
        return kind == CachedKind::CodeUnit || kind == CachedKind::DataUnit ||
               kind == CachedKind::HotUnit;
    }

    /// The feedback recorded with a tier-1 entry.
    using HotFeedback = ManifestHotFeedback;

    /// Returns the entry key recorded for object `id` of kind `kind`, or `std::nullopt` if there is no entry for it or
    /// its request digest is not `request`. The call is not counted in `hits` or `misses`.
    std::optional<Digest> find(CachedKind kind, uint32_t id, const Digest &request) const;
    /// Records `entry` as the entry key of object `id` of kind `kind` for a request with digest `request`, in place of
    /// any earlier entry of that object. Does nothing if `holds(kind)` is false.
    ///
    /// `feedback` says which feedback the request carried. It is ignored unless `kind` is `HotUnit`, and
    /// `std::nullopt` there is recorded as no feedback.
    void record(CachedKind kind, uint32_t id, const Digest &request, const Digest &entry,
                std::optional<HotFeedback> feedback = std::nullopt);
    /// Returns the feedback recorded with the tier-1 entry of unit `id`, or `std::nullopt` if there is no such entry.
    /// An entry whose request had no feedback gives a value whose `present` is false.
    std::optional<HotFeedback> hotFeedback(uint32_t id) const;

    /// Returns a number that grows when `record` adds or changes an entry and each time `decode` succeeds. A
    /// caller that stores the manifest can compare it with an earlier value to see whether to store again.
    uint64_t generation() const;
    /// Returns the number of entries.
    size_t size() const;

    /// Returns the entries as bytes that `decode` reads. The entries are in order of kind and then number, so equal
    /// manifests give equal bytes. The counts of hits, misses and keys are not included.
    std::string encode() const;
    /// Replaces all entries with those in `bytes`, which must be in the form that `encode` writes.
    ///
    /// Returns an error and changes nothing if `bytes` is not well formed: for example if it is cut short, has bytes
    /// left over, is in another version of the format or has two entries for one object. A digest that was damaged
    /// is not noticed.
    llvm::Error decode(llvm::StringRef bytes);

    // Counts for the report of a run. The caller of `find` does the counting, because only the caller learns whether a
    // key led to a usable object.

    /// Counts one request for which a key found here led to a usable object.
    void noteHit() const;
    /// Counts one lookup through the manifest that gave no usable object, because no key was found or the cache gave no
    /// usable object under it. It does not mean that the cache lacks the object: a key computed afterwards may find it.
    void noteMiss() const;
    /// Returns how often `noteHit` was called.
    uint64_t hits() const;
    /// Returns how often `noteMiss` was called.
    uint64_t misses() const;

    /// Counts, kept by the caller, of keys that were found here but under which the cache gave no object.
    ///
    /// `reused` counts the keys that were then taken over for the object to be compiled, without being computed. As a
    /// check, a test host can have such keys computed all the same: `keysChecked` counts those, and `keysDiffer` the
    /// ones among them that came out different.
    std::atomic<uint64_t> reused{0}, keysChecked{0}, keysDiffer{0};

private:
    /// What is recorded for one object: the digest of its request, and its entry key.
    struct Entry {
        Digest request{}, entry{};
        HotFeedback feedback;   ///< Always "none" for kinds other than `HotUnit`.
    };
    /// Returns the key of `map_` for object `id` of kind `kind`. Its numeric order is by kind, then by number.
    static uint64_t slot(CachedKind kind, uint32_t id) { return ((uint64_t)kind << 32) | id; }

    /// Guards all the members below. It is mutable so that `const` functions can lock it.
    mutable std::mutex mu_;
    std::unordered_map<uint64_t, Entry> map_;
    uint64_t generation_ = 0;
    /// Mutable because counting a lookup does not change what the manifest records.
    mutable uint64_t hits_ = 0, misses_ = 0;
};

/// Returns the request digest that a manifest records for a request, which is the BLAKE3 digest of `requestLines`.
/// `requestLines` must be the text that `appendUnitRequestKey`, in EcoUnitLoweringKey.h, writes for the request.
Digest manifestRequestDigest(llvm::StringRef requestLines);

} // namespace eco::jit

#endif // ECO_PROGRAM_MANIFEST_H
