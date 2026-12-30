#ifndef ECO_STACKMAP_H
#define ECO_STACKMAP_H

// A collector that moves objects has to find every heap pointer held in a stack frame of compiled
// code, and only the compiler knows where those are. This component answers, for a frame's return
// address, where the compiler put them.
//
// LLVM records the places. At each statepoint, a call at which a collection may happen, it writes a
// stack map record listing the location of each value it tracks across the call: a register, a stack
// slot or a constant. The records are emitted in a `__LLVM_StackMaps` section, in version 3 of the
// LLVM stack map format. A section is one or more blobs one after another, each with a header of its
// own.
//
// A record is found by its return address, which is the start address of its function plus the
// record's instruction offset. This relies on LLVM placing a statepoint's offset just after the
// call, so that the sum is the address the called function returns to, which is what a stack walker
// knows about each frame.
//
// `StackMap` holds a set of sections, because code may arrive in pieces. There are two ways to fill
// it, and they differ in when a section is indexed, that is, when the table from return address to
// record is built:
//
// - `StackMap::parse` and `StackMap::parseInPlace` replace the whole set with one section. They check
//   its first header and do not index it. The first query that needs the index builds it, or the
//   first `StackMap::addSection` to add a section after the parse if that comes earlier.
// - `StackMap::addSection` adds one section to the set, and indexes it before any lookup can see it.
//   `StackMap::removeSections` takes sections out again, so that their code can be freed.
//
// A stack walk takes one `StackMapLookup`, which is the set as it was at that moment, and asks it for
// each frame's record. Sections may be added and removed meanwhile. The lookup pins what it sees, and
// a removal waits for the lookups that can still see a removed section. The answer is a
// `StackMapRecordRef`, a view of the record where it lies in the section.
//
// Many frames of a walk may belong to code without records. `StackMapLookup::find` therefore first
// compares the address with the lowest and highest return addresses of all the sections, and only an
// address between them costs a search.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace Elm {

/// Where one value recorded at a statepoint is kept.
struct StackMapLocation {
    /// How a location finds its value.
    ///
    /// The numbers are those of the LLVM stack map format and must not be changed. The byte read from
    /// a section is cast without a check, so a `kind` may hold a number that is not listed here.
    enum Kind : uint8_t {
        Register = 1,     ///< The value is in register `dwarfRegNum`.
        Direct = 2,       ///< The value is the contents of register `dwarfRegNum` plus `offset`.
        Indirect = 3,     ///< The value is in memory at the contents of register `dwarfRegNum` plus `offset`.
        Constant = 4,     ///< The value is `offset` itself.
        ConstantIndex = 5 ///< The value is in the blob's constant pool, at the index held in `offset`.
    };

    Kind kind;
    uint16_t dwarfRegNum;  ///< The register's number in the DWARF numbering of the target.
    int32_t offset;        ///< What it means depends on `kind`.
    uint32_t sizeInBytes;
};

/// A view of the stack map record of one statepoint, read where it lies in its section.
///
/// A ref does not own the record. It is valid until its section is removed from the map it came from,
/// the next `parse` or `parseInPlace` of that map, or the map's destruction. While a `StackMapLookup`
/// that sees the section is held, a removal has not finished, so the ref is still valid.
///
/// A default-constructed ref is null, and so is the answer to a query that finds nothing. Only the
/// conversion to `bool` and `bytes` may be used on a null ref.
class StackMapRecordRef {
public:
    /// Creates a null ref.
    StackMapRecordRef() = default;
    /// Returns whether the ref refers to a record.
    explicit operator bool() const { return rec_ != nullptr; }

    /// Returns the ID that LLVM recorded for the statepoint.
    uint64_t patchPointID() const { return load<uint64_t>(rec_, 0); }
    /// Returns the number of bytes from the function's start address to the return address.
    uint32_t instructionOffset() const { return load<uint32_t>(rec_, 8); }
    /// Returns the number of locations in the record.
    uint16_t numLocations() const { return load<uint16_t>(rec_, 14); }

    /// Returns location `i`, which must be less than `numLocations()`. This is not checked.
    StackMapLocation location(uint16_t i) const { return locationAt(rec_, i); }

    /// Returns the address of the record's first byte in the section, or null for a null ref. It is
    /// valid for as long as the ref is.
    const uint8_t* bytes() const { return rec_; }

    /// A position in the locations of a record.
    ///
    /// It refers to the record itself and not to the ref it came from, so it is valid for as long as
    /// that ref would be. It supports what a range-based `for` needs and has no iterator traits, so it
    /// does not meet the requirements of standard algorithms and container constructors.
    class LocationIterator {
    public:
        /// Returns the location at this position, by value. The position must not be the end.
        StackMapLocation operator*() const { return locationAt(rec_, i_); }
        /// Advances to the next location.
        LocationIterator& operator++() {
            ++i_;
            return *this;
        }
        /// Returns whether the two positions differ. Both must be in the same record.
        bool operator!=(const LocationIterator& o) const { return i_ != o.i_; }

    private:
        friend class StackMapRecordRef;
        /// Creates the position of location `i` in the record at `rec`.
        LocationIterator(const uint8_t* rec, uint16_t i) : rec_(rec), i_(i) {}
        const uint8_t* rec_;  ///< The record, in its section. Not owned.
        uint16_t i_;
    };
    /// The locations of one record, in order, for use in a range-based `for`.
    ///
    /// It refers to the record itself and not to the ref it came from, so a loop over the locations of
    /// a temporary ref is sound. It is valid for as long as that ref would be.
    struct Locations {
        const uint8_t* rec;  ///< The record's first byte. Not null.
        /// Returns the position of the first location.
        LocationIterator begin() const { return LocationIterator(rec, 0); }
        /// Returns the position after the last location.
        LocationIterator end() const { return LocationIterator(rec, load<uint16_t>(rec, 14)); }
    };
    /// Returns the record's locations, to loop over.
    Locations locations() const { return Locations{rec_}; }

private:
    friend class StackMapLookup;
    friend class StackMap;  // `buildIndex`'s ECO_GC_DEBUG dump
    /// Creates a ref to the record at `rec`.
    explicit StackMapRecordRef(const uint8_t* rec) : rec_(rec) {}

    /// Reads a `T` in host byte order from `off` bytes after `p`, which need not be aligned.
    template <class T>
    static T load(const uint8_t* p, size_t off) {
        T v;
        std::memcpy(&v, p + off, sizeof v);
        return v;
    }

    /// Decodes location `i` of the record at `rec`.
    ///
    /// A record begins with 16 bytes: patch point ID (u64 at +0), instruction offset (u32 at +8), a
    /// reserved u16 and the number of locations (u16 at +14). Each location then takes 12 bytes: kind
    /// (the low byte of the u16 at +0), size (u16 at +2), DWARF register (the low 16 bits of the u32
    /// at +4) and offset (i32 at +8). The other bits are reserved and are dropped.
    static StackMapLocation locationAt(const uint8_t* rec, uint16_t i) {
        const size_t at = 16 + static_cast<size_t>(i) * 12;
        StackMapLocation loc;
        loc.kind = static_cast<StackMapLocation::Kind>(load<uint16_t>(rec, at) & 0xFF);
        loc.sizeInBytes = load<uint16_t>(rec, at + 2);
        loc.dwarfRegNum = static_cast<uint16_t>(load<uint32_t>(rec, at + 4));
        loc.offset = load<int32_t>(rec, at + 8);
        return loc;
    }

    const uint8_t* rec_ = nullptr;  ///< The record's first byte, in its section. Not owned; null for a null ref.
};

/// The index of one section: a table from return address to the place of the record in the section.
///
/// It is an open-addressing hash table with linear probing. `StackMap` builds it and keeps the rules
/// given at the members; nothing enforces them.
struct StackMapIndex {
    /// One entry of the table, used or unused.
    struct Slot {
        uint64_t returnAddr = 0;
        uint64_t offset = kEmpty;  ///< Bytes from the section's start to the record; `kEmpty` if unused.
    };
    /// The `Slot::offset` that marks an unused slot. No record can lie at this offset.
    static constexpr uint64_t kEmpty = ~static_cast<uint64_t>(0);

    std::vector<Slot> slots;                 ///< A power of two of them, at most half used, or none at all.
    uint64_t lo = ~static_cast<uint64_t>(0); ///< The lowest return address indexed. Above `hi` if there is none.
    uint64_t hi = 0;                         ///< One past the highest return address indexed.
    size_t records = 0;                      ///< Distinct return addresses indexed.
    size_t functions = 0;                    ///< Function entries read, over all blobs.
};

// The implementation of the set of sections. Not part of the API.
namespace stackmap_detail {
struct Section;
struct Level;
struct Snapshot;
struct State;

/// A run of sections whose spans of return addresses overlap, directly or through one another.
///
/// It describes neighbours in an array of sections sorted by the start of their spans. Clusters do not
/// overlap, so a binary search finds the only one that can hold an address. The start of a cluster's
/// span is kept apart, in `LevelView::starts`, so that the search reads one dense array.
struct Cluster {
    uint64_t hi;     ///< One past the highest return address of any member.
    uint32_t first;  ///< The index of the first member in the array.
    uint32_t count;  ///< The number of members. 1 for a section that overlaps no other.
};
} // namespace stackmap_detail

/// What a stack walk queries: the sections of a `StackMap` as they were when `StackMap::lookup` was
/// called.
///
/// A lookup pins that state of the map until it is destroyed. A section removed meanwhile stays
/// readable through it, and the removal does not return before then. An empty lookup, which finds
/// nothing, pins nothing. It is what `lookup` returns for a map without records, what the default
/// constructor makes, and what moving from a lookup leaves behind.
///
/// Three rules bind the holder of a lookup that is not empty:
///
/// - It must be destroyed on the thread that took it, even if it has been moved. Destroying it on
///   another aborts the process if the thread that took it is still running. If that thread has
///   ended, the mistake may go unnoticed and leave the other thread's count of lookups wrong.
/// - The thread must not remove a section while it holds one. `StackMap::removeSections` aborts.
/// - It must be destroyed before the map, and must not be queried after the next `parse` or
///   `parseInPlace` of the map.
class StackMapLookup {
public:
    /// One section that has records, in the form `find` reads. The pointers are into the section and
    /// its index, neither of which it owns. They are valid while that section exists, and are null in
    /// a default-constructed entry.
    struct Entry {
        uint64_t lo = ~static_cast<uint64_t>(0);  ///< The section's lowest return address.
        uint64_t hi = 0;                          ///< One past its highest.
        const StackMapIndex::Slot* slots = nullptr;
        size_t mask = 0;                          ///< The number of slots less 1.
        const uint8_t* data = nullptr;            ///< The section's first byte.
        uint64_t id = 0;                          ///< The section's `StackMap::SectionId`.
    };
    /// A searchable group of sections, in the form `find` reads. The pointers are to arrays that the
    /// pinned state of the map owns. They are null in a default-constructed view, and may be null in a
    /// view without clusters.
    struct LevelView {
        uint64_t lo = ~static_cast<uint64_t>(0);  ///< The lowest return address of any section.
        uint64_t hi = 0;                          ///< One past the highest.
        uint32_t nClusters = 0;
        const uint64_t* starts = nullptr;         ///< Each cluster's lowest return address, ascending.
        const stackmap_detail::Cluster* clusters = nullptr;
        const Entry* entries = nullptr;           ///< The clusters' members, by `lo` and then `id`.
    };

    /// Creates an empty lookup.
    StackMapLookup() = default;
    /// Takes over the pin of `other` and leaves `other` empty. The thread that took the lookup is still
    /// the one that must destroy it.
    StackMapLookup(StackMapLookup&& other) noexcept;
    StackMapLookup(const StackMapLookup&) = delete;
    StackMapLookup& operator=(const StackMapLookup&) = delete;
    StackMapLookup& operator=(StackMapLookup&&) = delete;
    ~StackMapLookup();

    /// Returns whether there is no record to find.
    bool empty() const { return snap_ == nullptr; }

    /// Returns the record whose return address is `returnAddress`, or a null ref if there is none.
    ///
    /// If two sections have a record for that address, it prints a message naming both and aborts.
    /// It writes nothing that another thread can see.
    StackMapRecordRef find(uint64_t returnAddress) const;

private:
    friend class StackMap;

    /// Returns the record for `returnAddress` in the section `e`, or a null ref.
    static StackMapRecordRef probe(const Entry& e, uint64_t returnAddress);
    /// Returns the record for `returnAddress` in the cluster of `v` with index `cluster`, or a null
    /// ref. Sets `*foundId`, which must not be null, to the id of its section if there is one. Aborts
    /// if two members have a record for the address.
    static StackMapRecordRef findInCluster(const LevelView& v, uint32_t cluster, uint64_t returnAddress,
                                           uint64_t* foundId);
    /// Returns the record for `returnAddress` in `v`, or a null ref. `*foundId`, which must not be
    /// null, is the id of the record's section if there is one, and is otherwise not meaningful.
    /// Aborts if two sections of `v` have a record for the address.
    static StackMapRecordRef findInLevel(const LevelView& v, uint64_t returnAddress, uint64_t* foundId);
    /// Returns the record for `returnAddress` in `base_` or `recent_`, or a null ref. Aborts if two
    /// sections have a record for the address.
    StackMapRecordRef findInLevels(uint64_t returnAddress) const;

    // The span of all the sections, [lo_, hi_). Empty, with lo_ above hi_, in an empty lookup.
    uint64_t lo_ = ~static_cast<uint64_t>(0);
    uint64_t hi_ = 0;

    // The sections with records: `single_` if there is just one, otherwise both levels.
    bool levels_ = false;  ///< Whether `base_` and `recent_` are used, and not `single_`.
    Entry single_;
    LevelView base_;
    LevelView recent_;

    // The pin.
    stackmap_detail::Snapshot* snap_ = nullptr;  ///< The pinned state, which the map owns. Null when empty.
    /// Identifies the thread that took the lookup, while that thread runs. Only compared. Null when empty.
    const void* owner_ = nullptr;
};

/// A table from return address to the record of the statepoint there, over a set of
/// `__LLVM_StackMaps` sections.
///
/// A map is an object with identity and cannot be copied or moved. It must outlive every
/// `StackMapLookup` taken from it that is not empty.
///
/// Threads may share a map under these rules:
///
/// - The `const` functions may be called from several threads at once.
/// - `addSection`, `removeSection` and `removeSections` may also run on any thread, at the same time as
///   each other and as the `const` functions. A change does not wait for lookups to be destroyed,
///   except that a removal waits for those that can still see a section it removed. Other changes
///   go ahead during that wait.
/// - `parse` and `parseInPlace` must not run at the same time as any other use of the map.
///
/// A process must not fork while another thread is changing the map, and a forked child must not add or
/// remove sections, or call `parse` or `parseInPlace`. A thread that the child does not have may still
/// hold the map's lock there, or be counted as a reader, and the child would wait for it for ever. A
/// child forked while another thread is indexing a parsed section may wait for ever in its first query.
class StackMap {
public:
    /// The number that identifies a section within one map.
    ///
    /// 0 is never the id of a section, and a map does not use an id twice. This is another name for
    /// `uint64_t`, so the compiler does not catch an id used with the wrong map.
    using SectionId = uint64_t;

    /// How `addSection` holds a section's bytes.
    enum class Ownership : uint8_t {
        Copy,   ///< The map makes a copy. The caller may free its bytes as soon as the call returns.
        Borrow  ///< The map reads the caller's bytes, which must outlast the section.
    };

    /// Creates a map with no sections.
    StackMap();
    ~StackMap();
    StackMap(const StackMap&) = delete;
    StackMap& operator=(const StackMap&) = delete;

    /// Replaces every section of the map with a copy of the `size` bytes at `data`, and returns whether
    /// they start with a version 3 header. If they do not, or `data` is null, the map is left empty.
    ///
    /// Nothing beyond the first header is checked. The rest is read when a later call indexes the
    /// section (see `lookup` and `addSection`), and it must be well formed.
    ///
    /// `loadBase` is added to every function address in the section. Pass 0 when those addresses are
    /// already the ones the code runs at.
    ///
    /// Throws `std::bad_alloc` if memory runs out.
    ///
    /// Records and lookups obtained from the map before must not be read afterwards.
    bool parse(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    /// Like `parse`, but reads the `size` bytes at `data` in place instead of copying them. They must
    /// stay valid and unchanged until the next `parse` or `parseInPlace` of this map, or its
    /// destruction. It too throws `std::bad_alloc` if memory runs out.
    bool parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    /// Adds the section held in the `size` bytes at `data` to the set and returns its id. The section is
    /// indexed on the calling thread, before any lookup can see it.
    ///
    /// The section must be added before any code it describes can be entered. A lookup taken before
    /// the add finds no record for the frames of that code.
    ///
    /// `loadBase` is added to every function address, as for `parse`. With `Ownership::Borrow` the
    /// bytes must stay valid and unchanged until the call that removes the section has returned, the
    /// next `parse` or `parseInPlace`, or the map's destruction.
    ///
    /// Returns 0, with a reason in `*error` if `error` is not null and with the set unchanged, when:
    ///
    /// - `data` is null, or the bytes do not start with a version 3 header;
    /// - the function table of the first blob runs past the end;
    /// - a section that the map borrows starts at `data`, whatever the two sizes;
    /// - memory runs out while the section is copied or indexed.
    ///
    /// The bounds of the other tables are checked only by `assert`, so they must be well formed. If
    /// memory runs out later, while the new set is built, `std::bad_alloc` is thrown and the set is
    /// unchanged. The first add after a parse also indexes the parsed section if no query has, and what
    /// `lookup` says about running out of memory then applies.
    ///
    /// The return addresses of two sections may interleave, but one address with records in two
    /// sections makes `StackMapLookup::find` abort when it is asked for that address. Adding does not
    /// check for this; `verifySections` does. A section without records is accepted.
    ///
    /// A thread that holds a `StackMapLookup` may call this. That lookup does not see the new section.
    SectionId addSection(const uint8_t* data, size_t size, Ownership ownership, uint64_t loadBase = 0,
                         std::string* error = nullptr);

    /// Removes the section `id` as `removeSections` does, and returns whether it was in the set.
    bool removeSection(SectionId id);

    /// Removes the sections whose ids are the `count` values at `ids`, in one change, and returns how
    /// many it removed. Ids that are not in the set, and repeats, are skipped. `ids` may be null only if
    /// `count` is 0.
    ///
    /// Blocks until no lookup can still see a section that this call removed. After that, borrowed
    /// bytes of those sections may be freed. Once a lookup that cannot see those sections has been
    /// taken, holding it does not delay this call.
    ///
    /// No frame of the removed sections' code may be on any thread's stack, and the code must not be
    /// entered again, since a walk would find no record for it. Every `StackMapLookup` that the calling
    /// thread took, of any map, must have been destroyed, unless it was empty; otherwise the process
    /// aborts. If memory runs out, `std::bad_alloc` is thrown and the set is unchanged.
    ///
    /// A call may copy part of the set's bookkeeping, so remove many sections with one call.
    size_t removeSections(const SectionId* ids, size_t count);

    /// Returns the number of sections in the set, those without records included.
    size_t numSections() const;

    /// Returns whether no return address has records in two sections. If one has, sets `*error`, when
    /// `error` is not null, to a message naming the address and both section ids.
    ///
    /// It may go through every record of the set. It indexes a parsed section first if needed, as
    /// `lookup` does.
    bool verifySections(std::string* error = nullptr) const;

    /// Returns a lookup over the sections now in the set, for one stack walk to query for each frame.
    ///
    /// The cost does not depend on the number of sections, except that this indexes a parsed section
    /// that is not yet indexed. Other threads that need the index meanwhile wait for it. If memory runs
    /// out while indexing, `std::bad_alloc` is thrown and a later call may index again; in a process that
    /// mixes C++ unwinders it may crash instead.
    ///
    /// Indexing, here and in `addSection`, reads the section's blobs in order, each starting at the
    /// next multiple of 8 bytes from the section's start. It ends where fewer than 16 bytes remain or
    /// where the version byte is not 3, and ignores what follows. Records beyond those that a blob's
    /// function entries account for are dropped. Of two records in one section with the same return
    /// address, the later is kept. The bounds of a blob's tables are checked only by `assert`, so with
    /// assertions off a blob whose tables are cut short may be read past the section's end.
    StackMapLookup lookup() const;

    /// Returns what `StackMapLookup::find` returns for `returnAddress` on a new lookup. It takes a lookup
    /// each time, so to ask for several addresses call `lookup` once instead. That lookup is destroyed
    /// before this returns, so it does not keep the ref valid while another thread removes the section.
    StackMapRecordRef findRecord(uint64_t returnAddress) const { return lookup().find(returnAddress); }

    /// Returns whether the set holds any record. Indexes a parsed section if needed, as `lookup` does.
    bool hasRecords() const { return !lookup().empty(); }

    /// Returns the number of records that can be found, counted section by section: each section
    /// contributes its distinct return addresses. Indexes a parsed section if needed, as `lookup` does.
    size_t numRecords() const;

    /// Returns the number of function entries over all sections and their blobs. Indexes a parsed
    /// section if needed, as `lookup` does.
    size_t numFunctions() const;

private:
    /// Replaces `out` with the index of the `size` bytes at `data`, by the rules `lookup` gives. `id` only
    /// names the section in the ECO_GC_DEBUG dump; `addSection` passes 0, since it has no id yet.
    static void buildIndex(const uint8_t* data, size_t size, uint64_t loadBase, SectionId id,
                           StackMapIndex& out);
    /// Builds the index of `s` unless it is already built. Threads that call this at the same time wait
    /// for one of them to build it.
    static void ensureIndexed(stackmap_detail::Section& s);
    /// Returns the form of the indexed section `s` that a lookup reads. It points into `s`.
    static StackMapLookup::Entry entryOf(const stackmap_detail::Section& s);
    /// Returns the form of `l` that a lookup reads. It points into `l`.
    static StackMapLookup::LevelView viewOf(const stackmap_detail::Level& l);
    /// Computes the clusters and the span of `l` from its entries, which must be sorted.
    static void sweep(stackmap_detail::Level& l);
    /// Returns a level with the sections of `l` and the indexed section `s`, whose id must be above
    /// every id of `l`.
    static std::shared_ptr<const stackmap_detail::Level> withSection(const stackmap_detail::Level& l,
                                                                     std::shared_ptr<stackmap_detail::Section> s);
    /// Returns a level with the sections of both levels. Every id of `base` must be below every id of
    /// `recent`.
    static std::shared_ptr<const stackmap_detail::Level> merged(const stackmap_detail::Level& base,
                                                                const stackmap_detail::Level& recent);
    /// Returns a level with the sections of `l` whose ids are not in `ids`, which must be ascending.
    static std::shared_ptr<const stackmap_detail::Level> without(const stackmap_detail::Level& l,
                                                                 const std::vector<SectionId>& ids);
    /// Pins the current snapshot and returns it, or returns null for a map with no sections. The caller
    /// must unpin it.
    static stackmap_detail::Snapshot* pinCurrent(stackmap_detail::State& st) noexcept;
    /// Makes `next` the current snapshot, null meaning no sections, and frees the replaced snapshots
    /// that nobody pins. When it returns, no thread can newly pin a replaced one. The caller must hold
    /// the writer lock.
    static void publishLocked(stackmap_detail::State& st, std::unique_ptr<stackmap_detail::Snapshot> next);
    /// Frees the replaced snapshots that nobody pins. The caller must hold the writer lock, and no
    /// thread may be able to newly pin one of them.
    static void reclaimLocked(stackmap_detail::State& st);
    /// Does the work of `verifySections` on `s`, which the caller must have pinned and indexed.
    static bool checkDuplicates(const stackmap_detail::Snapshot& s, std::string* error);
    /// Does the work of `parse`, with `Ownership::Copy`, and of `parseInPlace`, with
    /// `Ownership::Borrow`.
    bool replaceAll(const uint8_t* data, size_t size, uint64_t loadBase, Ownership ownership);

    std::unique_ptr<stackmap_detail::State> state_;
};

/// Returns the process-wide stack map. It has no sections until something parses or adds one.
///
/// It is never destroyed, so a thread that is still collecting while the process exits can go on
/// reading it.
StackMap& globalStackMap();

} // namespace Elm

#endif // ECO_STACKMAP_H
