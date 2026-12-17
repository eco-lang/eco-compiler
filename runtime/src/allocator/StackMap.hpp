#ifndef ECO_STACKMAP_H
#define ECO_STACKMAP_H

// A collector that moves objects has to find every GC pointer held in a stack frame of compiled
// code, and only the compiler knows where those are. LLVM records them. At each statepoint, a call
// site at which a collection may happen, it writes a stack map record listing where each value
// live across the call is kept, and it emits the records in a `__LLVM_StackMaps` section in the
// LLVM stack map format, version 3. This component indexes such a section so that a stack walk can
// query it.
//
// A record is found by its return address: the function's start address plus the record's
// instruction offset. The table relies on LLVM placing a statepoint's offset just after the call,
// so that this sum is the address the called function returns to, which is what a walker knows
// about each frame.
//
// One section may hold several blobs one after another, each with its own v3 header. The map holds
// a set of sections. `StackMap::parse` and `StackMap::parseInPlace` replace the whole set with one
// section and read nothing of it: `parse` copies the bytes, `parseInPlace` only records where they
// are, and the first `StackMap::lookup` indexes every blob, mapping each return address to where
// its record lies, so a program that never collects never reads its stack maps (HEAP_098). A JIT
// that links code in many units hands each unit's section to `StackMap::addSection`, which indexes
// it on the calling thread before any walk can see it, so no collection pause indexes JIT code; it
// takes the sections back with `StackMap::removeSections` before it frees their memory (HEAP_100).
// A lookup returns a `StackMapRecordRef`, a view of the record where it lies; records are never
// decoded into memory of their own (plans/lazy-stackmap-index.md,
// plans/eco-run-jit-04-multi-section-stackmap.md).
//
// Most frames a walk visits belong to code with no records. `StackMapLookup::find` therefore first
// compares an address with the lowest and highest return addresses indexed over every section, and
// rejects one outside that span without a hash lookup. Inside it, a binary search over the sections'
// spans finds the one section to probe; sections whose spans overlap are all probed.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace Elm {

/**
 * One location in a stack map record: where one value live at the statepoint is kept.
 */
struct StackMapLocation {
    /**
     * How a location finds its value.
     *
     * The numbers are those of the LLVM stack map format and are read from the binary, so they must
     * not be renumbered. The byte read is cast without checking it, so a `kind` may hold a value
     * outside this set.
     */
    enum Kind : uint8_t {
        Register = 1,     // The value is in register `dwarfRegNum`.
        Direct = 2,       // The value is the contents of register `dwarfRegNum` plus `offset`.
        Indirect = 3,     // The value is in memory at the contents of register `dwarfRegNum` plus `offset`.
        Constant = 4,     // The value is `offset` itself.
        ConstantIndex = 5 // The value is in the constant pool, at the index held in `offset`.
    };

    Kind kind;
    // A DWARF register number. The format stores 16 bits, then a reserved 16-bit field that is discarded.
    uint16_t dwarfRegNum;
    int32_t offset;        // See `Kind` for what it means for each kind.
    uint32_t sizeInBytes;
};

/**
 * The stack map record of one statepoint, the locations of the values live across it, read where it
 * lies in the section: nothing is decoded or copied until a field is asked for, and then only that
 * field. A default-constructed ref is null.
 *
 * Valid until its section is removed from the map it came from, the next `parse` or `parseInPlace`
 * of that map, or the map's destruction.
 *
 * A v3 record: patchPointID (u64, +0), instructionOffset (u32, +8), reserved (u16, +12),
 * numLocations (u16, +14), then 12 bytes per location from +16 (see `locationAt`).
 */
class StackMapRecordRef {
public:
    StackMapRecordRef() = default;
    explicit operator bool() const { return rec_ != nullptr; }

    // The ID LLVM recorded for the statepoint. Nothing in the runtime reads it.
    uint64_t patchPointID() const { return load<uint64_t>(rec_, 0); }
    // Bytes from the function's start address to the return address.
    uint32_t instructionOffset() const { return load<uint32_t>(rec_, 8); }
    uint16_t numLocations() const { return load<uint16_t>(rec_, 14); }

    // Location `i`, which must be below `numLocations()`.
    StackMapLocation location(uint16_t i) const { return locationAt(rec_, i); }

    // The first byte of the record in the section.
    const uint8_t* bytes() const { return rec_; }

    // `for (StackMapLocation loc : rec.locations())` visits the locations in order, by value. The range
    // and its iterator hold the record's byte pointer, not the ref, so a range over a temporary ref
    // (`for (auto loc : map.findRecord(ra).locations())`) stays valid. It serves range-for only: it has
    // no iterator traits, so fill a container with a loop.
    class LocationIterator {
    public:
        StackMapLocation operator*() const { return locationAt(rec_, i_); }
        LocationIterator& operator++() {
            ++i_;
            return *this;
        }
        bool operator!=(const LocationIterator& o) const { return i_ != o.i_; }

    private:
        friend class StackMapRecordRef;
        LocationIterator(const uint8_t* rec, uint16_t i) : rec_(rec), i_(i) {}
        const uint8_t* rec_;
        uint16_t i_;
    };
    struct Locations {
        const uint8_t* rec;
        LocationIterator begin() const { return LocationIterator(rec, 0); }
        LocationIterator end() const { return LocationIterator(rec, load<uint16_t>(rec, 14)); }
    };
    Locations locations() const { return Locations{rec_}; }

private:
    friend class StackMapLookup;
    friend class StackMap;  // `buildIndex`'s ECO_GC_DEBUG dump
    explicit StackMapRecordRef(const uint8_t* rec) : rec_(rec) {}

    template <class T>
    static T load(const uint8_t* p, size_t off) {
        T v;
        std::memcpy(&v, p + off, sizeof v);
        return v;
    }

    // Decodes location `i` of the record at `rec` from its 12 bytes: kind is the low byte of the u16
    // at +0 (the high byte is reserved), sizeInBytes the u16 at +2, dwarfRegNum the low 16 bits of the
    // u32 at +4 (the high 16 are reserved), offset the i32 at +8. Inline, so that a caller that reads
    // only some fields loads only those.
    static StackMapLocation locationAt(const uint8_t* rec, uint16_t i) {
        const size_t at = 16 + static_cast<size_t>(i) * 12;
        StackMapLocation loc;
        loc.kind = static_cast<StackMapLocation::Kind>(load<uint16_t>(rec, at) & 0xFF);
        loc.sizeInBytes = load<uint16_t>(rec, at + 2);
        loc.dwarfRegNum = static_cast<uint16_t>(load<uint32_t>(rec, at + 4));
        loc.offset = load<int32_t>(rec, at + 8);
        return loc;
    }

    const uint8_t* rec_ = nullptr;
};

/**
 * The index of one section: from return address to the byte offset of the record in the section. An
 * open-addressing hash table with linear probing, sized by the section's own records.
 */
struct StackMapIndex {
    struct Slot {
        uint64_t returnAddr = 0;
        uint64_t offset = kEmpty;  // Bytes from the section's start to the record; `kEmpty` if unused.
    };
    static constexpr uint64_t kEmpty = ~static_cast<uint64_t>(0);

    std::vector<Slot> slots;                 // Power-of-two size, at most half full; empty if no records.
    uint64_t lo = ~static_cast<uint64_t>(0); // [lo, hi): the span of the indexed return addresses.
    uint64_t hi = 0;
    size_t records = 0;                      // Distinct return addresses indexed.
    size_t functions = 0;                    // Function entries read, over all blobs.
};

// The implementation of the set of sections (StackMap.cpp). Not part of the API.
namespace stackmap_detail {
struct Section;
struct Level;
struct Snapshot;
struct State;

/**
 * A maximal run of a level's sections whose spans overlap, directly or through others. Its first
 * span start is kept apart, in the level's `starts`, so the binary search reads one array.
 */
struct Cluster {
    uint64_t hi;     // One past the highest return address of any member.
    uint32_t first;  // Index of the first member in the level's entries.
    uint32_t count;  // Number of members; 1 unless spans overlap.
};
} // namespace stackmap_detail

/**
 * What a stack walk queries: the sections of the map at the moment `StackMap::lookup()` was called.
 * A walk gets one from `lookup()` once and queries it for each frame.
 *
 * It pins that snapshot of the map for its whole life, so a section removed meanwhile stays readable
 * through it, and `StackMap::removeSection` waits until it is destroyed (HEAP_100). It must be
 * destroyed on the thread that took it: destroying it on another thread prints `[gc] FATAL: a
 * StackMapLookup was destroyed on a thread other than the one that took it (HEAP_100)` and aborts.
 * A thread that holds one must not remove a section (see `StackMap::removeSections`). It is valid
 * until it is destroyed, the next `parse` or `parseInPlace` of that map, or the map's destruction.
 * `find` writes nothing; taking and destroying a lookup update only the snapshot's pin count.
 */
class StackMapLookup {
public:
    // One indexed section with records, as `find` reads it.
    struct Entry {
        uint64_t lo = ~static_cast<uint64_t>(0);  // The section's span [lo, hi).
        uint64_t hi = 0;
        const StackMapIndex::Slot* slots = nullptr;
        size_t mask = 0;                          // Slot count - 1.
        const uint8_t* data = nullptr;            // The section's bytes.
        uint64_t id = 0;                          // The section's id, for the duplicate message.
    };
    // One level of sections, as `find` reads it.
    struct LevelView {
        uint64_t lo = ~static_cast<uint64_t>(0);  // The level's union span [lo, hi).
        uint64_t hi = 0;
        uint32_t nClusters = 0;
        const uint64_t* starts = nullptr;         // Each cluster's lowest return address, ascending.
        const stackmap_detail::Cluster* clusters = nullptr;
        const Entry* entries = nullptr;           // The members, by (lo, id).
    };

    StackMapLookup() = default;
    // Takes `other`'s pin; `other` is left empty, and its `find` finds nothing.
    StackMapLookup(StackMapLookup&& other) noexcept;
    StackMapLookup(const StackMapLookup&) = delete;
    StackMapLookup& operator=(const StackMapLookup&) = delete;
    StackMapLookup& operator=(StackMapLookup&&) = delete;
    // Unpins the snapshot.
    ~StackMapLookup();

    // Returns whether there is no record to find.
    bool empty() const { return snap_ == nullptr; }

    // Returns the record whose return address is `returnAddress`, or a null ref if there is none.
    // The ref points into the section; nothing is decoded. A return address with records in two
    // sections is fatal: it prints `[gc] FATAL: return address ...` and aborts (HEAP_100).
    StackMapRecordRef find(uint64_t returnAddress) const;

private:
    friend class StackMap;

    // Probes the index of one section.
    static StackMapRecordRef probe(const Entry& e, uint64_t returnAddress);
    // Probes every member of cluster `cluster` of `v` whose span holds the address; the id of the
    // section found goes to `foundId`. A second hit is fatal.
    static StackMapRecordRef findInCluster(const LevelView& v, uint32_t cluster, uint64_t returnAddress,
                                           uint64_t* foundId);
    // Finds the record in one level: a binary search over its clusters, then the probe.
    static StackMapRecordRef findInLevel(const LevelView& v, uint64_t returnAddress, uint64_t* foundId);
    // Finds the record in both levels; a hit in both is fatal.
    StackMapRecordRef findInLevels(uint64_t returnAddress) const;

    uint64_t lo_ = ~static_cast<uint64_t>(0);  // Union span of every section: one compare rejects
    uint64_t hi_ = 0;                          // most frames.
    bool levels_ = false;                      // False: exactly one section with records, in single_.
    Entry single_;
    LevelView base_;
    LevelView recent_;
    stackmap_detail::Snapshot* snap_ = nullptr;  // The pinned snapshot; null when empty.
    const void* owner_ = nullptr;  // The taking thread's count of held lookups; null when empty.
};

/**
 * A table from return address to the record of the statepoint there, read from a set of
 * `__LLVM_StackMaps` sections (HEAP_098, HEAP_100).
 *
 * Every change of the set publishes a new immutable snapshot of it; a `StackMapLookup` pins the
 * snapshot it took. So:
 * - `addSection`, `removeSection` and `removeSections` may run on any thread, concurrently with
 *   each other and with lookups. They never wait for a thread that is not inside `lookup()` itself,
 *   except that a removal waits for the lookups that can still see a removed section. It waits
 *   without holding the lock the changes take, so other changes, an add by a thread that holds
 *   such a lookup included, go ahead meanwhile.
 * - `lookup()`, `findRecord()`, `hasRecords()`, `numRecords()`, `numFunctions()`, `numSections()`
 *   and `verifySections()` may be called from several threads at once.
 * - `parse` and `parseInPlace` must not run concurrently with any other use of the same map.
 *
 * A process must not fork while a thread is inside `addSection`, a removal, `parse` or
 * `parseInPlace`, and a forked child must not add or remove sections (HEAP_100).
 */
class StackMap {
public:
    using SectionId = uint64_t;  // 0 is never an id; ids are never reused.

    // How `addSection` holds a section's bytes.
    enum class Ownership : uint8_t {
        Copy,   // A private copy, freed with the section.
        Borrow  // The caller's bytes, which stay valid and unchanged until the section is removed.
    };

    StackMap();
    ~StackMap();
    StackMap(const StackMap&) = delete;
    StackMap& operator=(const StackMap&) = delete;

    // Hands the map a copy of the section held in the `size` bytes at `data`, replacing every
    // section it held, and returns whether the section starts with a v3 blob header (at least 16
    // bytes, version byte 3). Nothing else is read here: the first `lookup()` reads the blobs.
    //
    // `loadBase` is added to every function address in the section. Pass 0 when those addresses
    // are already the ones the code runs at. `data` is copied and not kept, so this suits a section
    // in a buffer its owner frees.
    //
    // The previous sections are dropped even when this returns false, so a failed parse leaves the
    // map empty. It invalidates every `StackMapLookup` and `StackMapRecordRef` obtained before. A
    // host that has added sections never calls it (HEAP_100).
    bool parse(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    // Like `parse`, but borrows the `size` bytes at `data` instead of copying them. They must stay
    // valid and unchanged until the next parse of this map or its destruction. Meant for a section
    // in the loaded image of an executable or shared object (`findStackMapSection`), whose pages
    // are then read only when the first `lookup()` indexes them.
    bool parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    // Adds the section held in the `size` bytes at `data` to the set and returns its id, or 0 with
    // a reason in `*error` (when `error` is not null) and the map unchanged. It is refused when it
    // does not start with a v3 blob header, when the first blob's function table runs past its end,
    // when copying or indexing it runs out of memory, or when a section the map borrows (added with
    // `Ownership::Borrow`, or given to `parseInPlace`) starts at `data`, whatever the two sizes. A
    // copied section is not remembered: its caller may free the buffer at once. It indexes the
    // section on the calling thread before any lookup can see it. `loadBase` is added to every
    // function address, as for `parse`.
    //
    // A JIT calls it with a unit's relocated section after the link and before any code of the
    // unit can be reached, and keeps the id. `Ownership::Borrow` keeps the caller's bytes, which
    // must stay valid and unchanged until the section is removed and the removal has returned;
    // `Ownership::Copy` keeps a private copy. A section without records is accepted and takes part
    // in no lookup. Sections whose return-address spans overlap are legal; one return address with
    // records in two sections is fatal to the walk that meets it (see `verifySections`). May be
    // called from any thread, several at once, also by a thread that holds a `StackMapLookup`; it
    // never waits for a mutator outside `lookup()`, since no change holds the lock it takes while
    // waiting for a walk. A `std::bad_alloc` while the new set is built propagates with the map
    // unchanged, except one from the first add after a parse that no lookup has indexed yet: that
    // add indexes the parsed section under `std::call_once`, with HEAP_098's exposure.
    SectionId addSection(const uint8_t* data, size_t size, Ownership ownership, uint64_t loadBase = 0,
                         std::string* error = nullptr);

    // Removes the section `id` and returns whether it was a section of the map.
    // `removeSections(&id, 1) == 1`.
    bool removeSection(SectionId id);

    // Removes every listed id that is a section of the map, in one change, and returns how many it
    // removed; unknown ids and repeats are skipped. Returns once no lookup can still see a removed
    // section; lookups that cannot see one never delay it. Borrowed bytes may be freed after it
    // returns.
    //
    // The caller guarantees that no frame of the removed sections' code is on any thread's stack
    // and that the code cannot be entered again. The calling thread must hold no `StackMapLookup`
    // of any map: that aborts with `[gc] FATAL: removeSection called by a thread that holds a
    // StackMapLookup (HEAP_100)`. Removing n sections one call each costs O(n^2); a host that frees
    // many units removes them in one call.
    size_t removeSections(const SectionId* ids, size_t count);

    // Returns the number of sections in the set: 1 after a successful parse, plus the sections
    // added since; sections without records count.
    size_t numSections() const;

    // Returns whether no return address has records in two sections; otherwise sets `*error` (when
    // not null) to the first one found, naming the address and both section ids. Never aborts.
    // Indexes a parsed section if needed. True for an empty map.
    bool verifySections(std::string* error = nullptr) const;

    // Returns the lookup a stack walk queries: the current snapshot of the set, pinned until the
    // lookup is destroyed. A walk calls this once and queries the result per frame. Taking it costs
    // a few atomic operations whatever the number of sections; it builds nothing, except that a
    // parsed section is indexed the first time.
    //
    // Thread-safe: callers that arrive while a parsed section is being indexed wait for it. One
    // limit (HEAP_098): with several mutators (test-only, CR-012) on musl or libc++, a child forked
    // while another thread is inside the first build blocks here forever; glibc restarts the build.
    //
    // Indexing reads the blobs from the start, each beginning at the next multiple of 8 bytes from
    // the section's start. It stops at the end of the section, where fewer than 16 bytes remain, or
    // at a blob whose version byte is not 3; what follows is ignored. Records beyond those the
    // blob's function entries account for are dropped. Of two records of one section with the same
    // return address, the later one is kept. The bounds of a blob's tables are checked only by
    // `assert`, so the section must be well formed: a truncated one is read past its end when
    // assertions are off.
    StackMapLookup lookup() const;

    // `lookup().find(returnAddress)`; see `StackMapLookup::find`. For tests and debugging: a stack
    // walk calls `lookup()` once instead.
    StackMapRecordRef findRecord(uint64_t returnAddress) const { return lookup().find(returnAddress); }

    // Returns whether the table holds any record. Indexes a parsed section if needed.
    bool hasRecords() const { return !lookup().empty(); }

    // Returns the number of records over every section. Indexes a parsed section if needed.
    size_t numRecords() const;

    // Returns the number of function entries over every section and blob. Indexes a parsed section
    // if needed.
    size_t numFunctions() const;

private:
    // Builds the index of the `size` bytes at `data` into `out`, which it first empties. `id` names
    // the section in the ECO_GC_DEBUG dump (0 while `addSection` indexes it).
    static void buildIndex(const uint8_t* data, size_t size, uint64_t loadBase, SectionId id,
                           StackMapIndex& out);
    // Builds the section's index once (HEAP_098's pattern).
    static void ensureIndexed(stackmap_detail::Section& s);
    static StackMapLookup::Entry entryOf(const stackmap_detail::Section& s);
    static StackMapLookup::LevelView viewOf(const stackmap_detail::Level& l);
    // Groups the level's entries, sorted by (lo, id), into clusters, and sets its union span.
    static void sweep(stackmap_detail::Level& l);
    // `l` plus the indexed section `s`, whose id is above every id of `l`.
    static std::shared_ptr<const stackmap_detail::Level> withSection(const stackmap_detail::Level& l,
                                                                     std::shared_ptr<stackmap_detail::Section> s);
    // The two levels as one: every id of `base` is below every id of `recent`.
    static std::shared_ptr<const stackmap_detail::Level> merged(const stackmap_detail::Level& base,
                                                                const stackmap_detail::Level& recent);
    // `l` without the sections whose ids are in the ascending vector `ids`.
    static std::shared_ptr<const stackmap_detail::Level> without(const stackmap_detail::Level& l,
                                                                 const std::vector<SectionId>& ids);
    // Pins the current snapshot and returns it, or returns null for an empty map.
    static stackmap_detail::Snapshot* pinCurrent(stackmap_detail::State& st) noexcept;
    // Makes `next` (null: the empty map) the current snapshot, waits until no reader can newly pin
    // the previous one, and frees the retired snapshots nobody pins. Caller holds the writer lock.
    static void publishLocked(stackmap_detail::State& st, std::unique_ptr<stackmap_detail::Snapshot> next);
    // Frees the retired snapshots whose pin count is 0. Caller holds the writer lock.
    static void reclaimLocked(stackmap_detail::State& st);
    // `verifySections` on one pinned snapshot.
    static bool checkDuplicates(const stackmap_detail::Snapshot& s, std::string* error);
    // `parse` and `parseInPlace`.
    bool replaceAll(const uint8_t* data, size_t size, uint64_t loadBase, Ownership ownership);

    std::unique_ptr<stackmap_detail::State> state_;  // Created by the constructor; never null.
};

// Returns the process-wide stack map. It is empty until something parses or adds a section. The
// instance is never destroyed, so a mutator still collecting while the process exits never reads a
// destroyed map.
StackMap& globalStackMap();

} // namespace Elm

#endif // ECO_STACKMAP_H
