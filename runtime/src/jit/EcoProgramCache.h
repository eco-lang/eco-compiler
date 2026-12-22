//===- EcoProgramCache.h - eco-run's program-level start-up cache --------===//
//
// The program level of eco-run's cache (plans/eco-run-tiering-12-lazy-cached-startup.md, Part A;
// JITC_005). Beside the per-unit objects (EcoUnitCache.h), a cache directory holds, per *program
// key*, the prepared set of one input: the module after the pipeline, the unit plan, the base and
// tier split facts, the external names and the manifest of unit entries.
//
//   <D>/v1/<build-id hex>/prog/<program key hex>/<item>.p
//
// - The program key (A1) is BLAKE3 of a text built from the engine key, the BLAKE3 of the input's
//   bytes, their count and the item format versions only (check-run-cache-env.py, rule 6). It
//   exists only while the unit cache is open.
// - Every item file is an entry of the unit cache's format (128-byte header, payload digest), of
//   a `CachedKind` reserved for items. The header's key is the *item key*: BLAKE3 of the program
//   key, the item and its version, and, for every item but `module`, the *set id* (BLAKE3 of the
//   module item's bytes), so an item of another set is never used with a module.
// - Loads verify like unit lookups (no symlink, no blocking, the user's file, not group or other
//   writable, both digests); a rejected file is a miss and is removed while its name still refers
//   to the inode checked. Items are outside the unit cap; at most `kProgramSetsMax` sets are kept
//   per cache directory, least recently used first, never one this run used.
// - Stores go through the unit cache's writer: queued, never awaited at exit (JITC_003), and only
//   while the keyed environment is the engine key's.
//
// LLVM Support only.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_CACHE_H
#define ECO_PROGRAM_CACHE_H

#include "EcoUnitCache.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace eco::jit {

/**
 * One item of a program set (A2). The order is the load order: `Module` first (it gives the set
 * id), then the others.
 */
enum class ProgramItem : uint32_t { Module = 0, Plan, Facts, TierFacts, Externs, Manifest };
inline constexpr unsigned kProgramItemCount = 6;

// The format version of each item, in `ProgramItem` order. Changing an item's layout raises its
// version, which changes every program key (A1). Facts and tier facts 2: the local-global node
// bit (tiering 12, A5). Manifest 2: a tier-1 entry records its request's feedback (U21).
using ProgramItemVersions = std::array<uint32_t, kProgramItemCount>;
inline constexpr ProgramItemVersions kProgramItemVersions = {1, 1, 2, 2, 1, 2};

// At most this many program sets per cache directory, every build tree counted (A3).
inline constexpr unsigned kProgramSetsMax = 4;

// The name of an item in file names, the key text and reports. No default: a new item must be
// named here.
inline const char *programItemName(ProgramItem item) {
    switch (item) {
    case ProgramItem::Module: return "module";
    case ProgramItem::Plan: return "plan";
    case ProgramItem::Facts: return "facts";
    case ProgramItem::TierFacts: return "tierfacts";
    case ProgramItem::Externs: return "externs";
    case ProgramItem::Manifest: return "manifest";
    }
    return "module";
}

// The entry kind of an item's file (ProgramModule = 16 to ProgramManifest = 21).
inline CachedKind programItemKind(ProgramItem item) {
    return (CachedKind)((uint32_t)CachedKind::ProgramModule + (uint32_t)item);
}

/**
 * A program key (A1): its text and digest.
 */
struct ProgramKey {
    Digest digest{};
    std::string text;
    // Lowercase hex of `digest`.
    std::string hex() const {
        static const char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (uint8_t b : digest) {
            out += kHex[b >> 4];
            out += kHex[b & 15];
        }
        return out;
    }
};

/**
 * A loaded module item: its bytes (owned) and the set id they give.
 */
struct LoadedProgramModule {
    std::unique_ptr<llvm::MemoryBuffer> bytes;
    Digest setId{};
};

/**
 * A module item being written straight into the cache's temporary file (coordinator ruling R-B36):
 * no in-memory copy of the item. Used by one thread. Destroyed without `commit`, the file is
 * removed.
 */
class ProgramItemSink {
public:
    virtual ~ProgramItemSink() = default;
    // Appends payload bytes; false once a write failed (later writes are ignored).
    virtual bool write(const char *data, size_t size) = 0;
    // Finishes the file (trailer, header) and hands it to the cache's writer, which publishes it
    // by rename like any store (skipped while the keyed environment differs, dropped at exit).
    // Returns the set id (BLAKE3 of the payload), or nothing when the file failed or was skipped.
    virtual std::optional<Digest> commit() = 0;
};

/**
 * The program level of a cache, as the loader uses it. Every call is safe from any thread.
 */
class ProgramCache {
public:
    virtual ~ProgramCache() = default;

    // The module item of `key`, or nothing (absent, rejected: then the whole set is a miss).
    // A hit refreshes the set directory's mtime (the LRU order of sets).
    virtual std::optional<LoadedProgramModule> loadModule(const ProgramKey &key) = 0;
    // Item `item` (not `Module`) of the set `setId` of `key`, or null (absent, rejected, of
    // another set: a rejected or foreign file is removed).
    virtual std::unique_ptr<llvm::MemoryBuffer> load(const ProgramKey &key, ProgramItem item,
                                                     const Digest &setId) = 0;
    // Queues `bytes` (not empty) as item `item` of set `setId` (ignored for `Module`, whose set
    // id is its own digest). Skipped while the keyed environment differs from the engine key's
    // or the writer's queue is full; dropped at exit.
    virtual void store(const ProgramKey &key, ProgramItem item, const Digest &setId,
                       std::string bytes) = 0;
    // The module item of `key`, written through a sink into a temporary file of the cache (the
    // calling thread writes the file; the writer publishes it). Null when the store is skipped.
    virtual std::unique_ptr<ProgramItemSink> streamModule(const ProgramKey &key) = 0;
    // An item that loaded but did not decode: removes its file (only the inode `load` checked)
    // and reports `reason`.
    virtual void loadFailed(const ProgramKey &key, ProgramItem item, llvm::StringRef reason) = 0;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_CACHE_H
