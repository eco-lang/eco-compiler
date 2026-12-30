//===- EcoProgramCache.h - The loader's view of eco-run's program cache ----===//
//
// Before eco-run can run a program it parses the program's MLIR, runs the whole-program passes over it and works out
// facts about the result. A program cache keeps results of that work, so that a later run of the same program can read
// them instead. The loader is the component that prepares a program to be run, and its entry point is `loadProgram`, in
// EcoProgramLoader.h. This header is the interface through which the loader uses the cache.
//
// What is kept for one program is divided into items, each a string of bytes. The main one is the module item, which
// holds the frozen module: the program's MLIR as it is once this preparation has finished changing it. Each other item
// belongs to one frozen module and is of use only with it. Two of them, `ProgramItem::TierFacts` and
// `ProgramItem::Manifest`, are not results of the preparation.
//
// Two values keep items from being used where they do not belong. The program key identifies the input and everything
// else that decides what the preparation gives. A changed program, or another build of eco-run, therefore has another
// key, and the old items are simply not found. The set id is the digest of the module item's bytes. A module item and
// the items stored with its set id are a program set, and an item is found only by the set id it was stored with.
//
// A run first asks for the module item. Without it nothing else of the set can be used. If the manifest is missing, the
// run starts with an empty one, and what earlier runs recorded in it is lost. Any other item that is missing is worked
// out again if it is needed. A run can do without the cache, so an implementation must report a problem with finding or
// reading an item as a miss.
//
// `Cache`, in EcoRunCache.h, implements the interface beside the cache of single objects that EcoUnitCache.h
// describes, in the same directory, so there is no program cache without that one. An item is one file there. A program
// key has at most one file for each item, and so at most one complete set:
//
//   <cache directory>/v1/<build id>/prog/<program key>/<item name>.p
//
// The file has the format of an object's entry. When it is read, its digests, its owner and its permissions are checked
// as an object's are. The size limit of the cache does not count items. The sets are trimmed by their number
// instead, as `kProgramSetsMax` describes.
//
// The library that implements the cache uses LLVM's Support library and neither MLIR nor the Elm runtime, so this
// header must not need them either.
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

/// The items of a program set.
///
/// `Module` is the frozen module. `Plan` is the unit plan, which says how the program's functions are divided into the
/// units that the JIT compiles separately. `Facts` and `TierFacts` are split facts, which are what is needed to
/// cut a unit out of the frozen module: `Facts` for the optimisation level at which the run first compiles a unit, and
/// `TierFacts` for the higher level at which it compiles busy units again. `Externs` is the external names, roughly
/// the symbols that the program uses but does not define. `Manifest` records the keys that runs have computed for the
/// program's compiled units in the cache of single objects, which may hold no entry for some of them.
///
/// The numbers decide the `CachedKind` of an item, which is written to disk, and its place in `ProgramItemVersions`, so
/// they must not be changed.
enum class ProgramItem : uint32_t { Module = 0, Plan, Facts, TierFacts, Externs, Manifest };
/// The number of enumerators of `ProgramItem`. Nothing checks that the two agree.
inline constexpr unsigned kProgramItemCount = 6;

/// The format versions of the items, one for each `ProgramItem`, in the order of the enumeration.
using ProgramItemVersions = std::array<uint32_t, kProgramItemCount>;
/// The versions of the formats that this build writes and reads.
///
/// Whoever changes the bytes of an item's format must raise its version here. All the versions are part of every
/// program key, so sets stored with other versions are no longer found.
inline constexpr ProgramItemVersions kProgramItemVersions = {1, 1, 2, 2, 1, 2};

/// The number of program sets to which a cache directory is trimmed, the least recently used going first. The sets of
/// every build of eco-run in the directory count together.
///
/// A directory can hold more. The trimming to this number is done in the background, at most once in a run and only
/// if the run has stored an item, and it keeps a set that the run has used whatever the number. The sets of another
/// build of eco-run can also be deleted when there are no more than this, once that build has not been used for a
/// while.
inline constexpr unsigned kProgramSetsMax = 4;

/// Returns the name of `item`, as it is used in file names, in the text of keys and in the names of buffers.
///
/// The string is a literal, so it stays valid. A value that is not an enumerator gives "module".
inline const char *programItemName(ProgramItem item) {
    // There is no default case, so that a compiler can warn about an item that has no name here.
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

/// Returns the kind that marks the file of `item`. The kinds of items are numbered from `CachedKind::ProgramModule`
/// on, in the order of `ProgramItem`.
inline CachedKind programItemKind(ProgramItem item) {
    return (CachedKind)((uint32_t)CachedKind::ProgramModule + (uint32_t)item);
}

/// The key of one program's items: a digest, and the text it was computed from.
///
/// `computeProgramKey`, in EcoRunCache.h, makes one from the engine key, the digest and the length of the input's
/// bytes, and the item versions. The engine key covers the build of eco-run, the processor and the settings that affect
/// compiled code. The input's path and modification time are not part of the key.
///
/// The members are plain data, and nothing checks that `digest` is the digest of `text`.
struct ProgramKey {
    Digest digest{};
    std::string text;
    /// Returns `digest` as 64 lowercase hexadecimal digits.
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

/// A module item read from the cache, with the set id that finds the other items of its set.
struct LoadedProgramModule {
    std::unique_ptr<llvm::MemoryBuffer> bytes; ///< An implementation of `ProgramCache` must not return this null.
    Digest setId{};                            ///< The digest of `bytes`.
};

/// A module item on its way into the cache, written piece by piece.
///
/// The module item can be large. A sink lets an implementation write it to a file as it is produced, so that the whole
/// item need not be held in memory. `ProgramCache::streamModule` makes one.
///
/// The caller writes all the bytes in order, then calls `commit` once, and after that may only destroy the sink. If the
/// sink is destroyed without a successful `commit`, the item is not stored, and an implementation must remove what it
/// has written. A sink must not be used by two threads at once, and must not outlive the cache that made it.
class ProgramItemSink {
public:
    virtual ~ProgramItemSink() = default;
    /// Appends the `size` bytes at `data` to the item. `data` must not be null unless `size` is 0. The bytes are not
    /// needed after the call.
    ///
    /// Returns false if this write or an earlier one is known to have failed. The caller may ignore that and go on
    /// writing, so an implementation must accept further calls, and its `commit` must then return `std::nullopt`. An
    /// implementation may buffer the bytes, so true does not mean that they have been written.
    virtual bool write(const char *data, size_t size) = 0;
    /// Finishes the item, hands it over to be stored, and returns its set id, under which the other items of the set
    /// can then be stored.
    ///
    /// Returns `std::nullopt` if the item will not be stored, because a write failed, the item is empty, or the cache
    /// declines it for a reason that `ProgramCache::store` gives. A set id does not promise that the item is stored: an
    /// implementation may make it visible in the background, after this call has returned, and the process may exit
    /// first.
    virtual std::optional<Digest> commit() = 0;
};

/// A store of program sets that outlasts a run, as the loader uses it.
///
/// Items are loaded on the thread that loads the program and stored from a thread of their own, and failed loads are
/// also reported from other threads. An implementation must therefore be safe to call from several threads at once. It
/// must not end the run because of a problem with the store, and `store` and `commit` must not wait for work that is
/// done in the background.
///
/// The loader, and the JIT engine and threads it starts, keep plain pointers to the cache and do not own it, so the
/// cache must outlive them.
class ProgramCache {
public:
    virtual ~ProgramCache() = default;

    /// Returns the module item of `key`, or `std::nullopt` if there is none or it cannot be used. The whole set is then
    /// a miss, because only the module item gives the set id.
    ///
    /// An implementation must return only bytes that were stored under `key`, undamaged. It may delete an item that it
    /// rejects. If it limits the number of sets, it should count a hit as a use of the set.
    virtual std::optional<LoadedProgramModule> loadModule(const ProgramKey &key) = 0;
    /// Returns `item` of the set `setId` of `key`, or null if there is none or it cannot be used. `item` must not be
    /// `Module`, which `loadModule` reads.
    ///
    /// An implementation must return only bytes that were stored under `key` as this item of this set, undamaged. It
    /// may delete an item that it rejects, one of another set included.
    virtual std::unique_ptr<llvm::MemoryBuffer> load(const ProgramKey &key, ProgramItem item,
                                                     const Digest &setId) = 0;
    /// Hands over `bytes`, which must not be empty, to be stored as `item` of the set `setId` of `key`. This may
    /// replace an `item` stored before under `key`, one of another set included. For `Module`, `setId` is ignored,
    /// because the set id is the digest of `bytes`.
    ///
    /// The item is not promised to be stored, and the caller is not told. An implementation may write it in the
    /// background, after this call has returned, and the process may exit first. It may also decline the item, for
    /// example because too much is waiting to be written. An implementation whose keys cover environment variables, as
    /// those of `computeProgramKey` do, must decline it if one of these has changed since the key was made, because the
    /// item may then not belong to `key`.
    virtual void store(const ProgramKey &key, ProgramItem item, const Digest &setId,
                       std::string bytes) = 0;
    /// Returns a sink that stores the module item of `key`, or null if the cache declines the item, for a reason that
    /// `store` gives, or cannot begin to write it.
    ///
    /// The thread that writes to the sink may do the writing to disk itself, so unlike `store` this can take time.
    virtual std::unique_ptr<ProgramItemSink> streamModule(const ProgramKey &key) = 0;
    /// Reports that `item` of `key`, which `load` or `loadModule` returned, could not be used, for example because it
    /// did not decode or did not fit the module. `reason` is a text for the cache's reports.
    ///
    /// An implementation should delete the item, so that it is not returned again, but not an item that has been stored
    /// in its place since it was loaded.
    virtual void loadFailed(const ProgramKey &key, ProgramItem item, llvm::StringRef reason) = 0;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_CACHE_H
