// How the set of sections can change while lookups read it.
//
// Every change publishes an immutable `Snapshot` through `State::current`, or null if it leaves no
// sections, and a reader uses what it found there. A snapshot has one of two forms. After a parse it
// is the one parsed section, which may not be indexed yet. After an add it is two `Level`s, sorted
// groups of sections that are all indexed already: a `base` of any size, which consecutive snapshots
// may share, and a small `recent` level, which each add copies. When `recent` outgrows `kRecentMax`
// it is merged into `base`. An add therefore does not copy the whole set each time.
//
// A level sorts its sections that have records by the start of their spans and groups those that
// overlap into clusters. A lookup in a level is one binary search over the clusters, then one hash
// probe for each member of the cluster whose span holds the address.
//
// A replaced snapshot may still be in use, so a reader pins the one it uses. Between loading
// `current` and incrementing the pin count a reader is not yet visible in that count.
// `State::entering` covers this window. After each publish the writer waits until it reads 0, and from
// then on no reader can newly pin a replaced snapshot, so a pin count of 0 means that it can be freed.
//
// Memory orders. The reader does: `entering` +1 (seq_cst), `current` load (seq_cst), `pins` +1
// (relaxed, ordered by the next release), `entering` -1 (release), and at the end `pins` -1 (release).
// The writer does: `current` store (seq_cst), `entering` load (seq_cst), `pins` load (acquire). A
// snapshot is complete before the store that publishes it, apart from the index of a parsed section,
// which has its own flag.

#include "StackMap.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>

namespace Elm {

//===----------------------------------------------------------------------===//
// Binary reader helper
//===----------------------------------------------------------------------===//

namespace {

/// A cursor that reads fixed-width integers, in host byte order, from a byte buffer it does not own.
///
/// The buffer must outlive the reader. Reads and skips check their bounds only by `assert`, so with
/// assertions off, reading past the end is undefined.
class BinaryReader {
public:
    /// Creates a reader positioned at the start of the `size` bytes at `data`.
    BinaryReader(const uint8_t* data, size_t size)
        : data_(data), size_(size), pos_(0) {}

    /// Returns whether `n` more bytes can be read.
    bool hasRemaining(size_t n) const { return pos_ + n <= size_; }

    /// Reads one byte and advances past it.
    uint8_t readU8() {
        assert(hasRemaining(1));
        return data_[pos_++];
    }

    /// Reads a 16-bit unsigned integer and advances past it.
    uint16_t readU16() {
        assert(hasRemaining(2));
        uint16_t val;
        std::memcpy(&val, data_ + pos_, 2);
        pos_ += 2;
        return val;
    }

    /// Reads a 32-bit unsigned integer and advances past it.
    uint32_t readU32() {
        assert(hasRemaining(4));
        uint32_t val;
        std::memcpy(&val, data_ + pos_, 4);
        pos_ += 4;
        return val;
    }

    /// Reads a 32-bit signed integer and advances past it.
    int32_t readI32() {
        assert(hasRemaining(4));
        int32_t val;
        std::memcpy(&val, data_ + pos_, 4);
        pos_ += 4;
        return val;
    }

    /// Reads a 64-bit unsigned integer and advances past it.
    uint64_t readU64() {
        assert(hasRemaining(8));
        uint64_t val;
        std::memcpy(&val, data_ + pos_, 8);
        pos_ += 8;
        return val;
    }

    /// Advances past `n` bytes.
    void skip(size_t n) {
        assert(hasRemaining(n));
        pos_ += n;
    }

    /// Advances to the next multiple of `alignment` bytes from the start, unless already at one. It
    /// does not check bounds, so it may leave the reader past the end.
    void alignTo(size_t alignment) {
        size_t rem = pos_ % alignment;
        if (rem != 0)
            pos_ += alignment - rem;
    }

    /// Returns the number of bytes read or skipped so far.
    size_t position() const { return pos_; }

private:
    const uint8_t* data_;  ///< The buffer. Not owned; must outlive the reader.
    size_t size_;
    size_t pos_;
};

} // anonymous namespace

//===----------------------------------------------------------------------===//
// StackMap parsing (LLVM Stack Map format v3)
//
// Header:
//   uint8  version (3)
//   uint8  reserved
//   uint16 reserved
//   uint32 numFunctions
//   uint32 numConstants
//   uint32 numRecords
//
// Function entries (numFunctions):
//   uint64 address
//   uint64 stackSize
//   uint64 recordCount
//
// Constants (numConstants):
//   uint64 value
//
// Records (numRecords):
//   uint64 patchPointID
//   uint32 instructionOffset
//   uint16 reserved
//   uint16 numLocations
//   Location entries (numLocations, 12 bytes each in v3):
//     uint16 kind (byte 0 is kind, byte 1 reserved)
//     uint16 sizeInBytes
//     uint16 dwarfRegNum
//     uint16 reserved
//     int32  offset/smallConstant
//   padding (align to 8)
//   uint16 padding
//   uint16 numLiveOuts
//   LiveOut entries (numLiveOuts):
//     uint16 dwarfRegNum
//     uint8  reserved
//     uint8  sizeInBytes
//   padding (align to 8)
//===----------------------------------------------------------------------===//

namespace {

/// Returns a hash of `x` whose low bits depend on all of its bits, as a table indexed by the low bits
/// needs. It is the finalizer of SplitMix64.
inline uint64_t hashAddr(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

/// Grows the table of `ix` if needed, so that `n` records fill it at most half. Its contents, span and
/// counts do not change.
///
/// The smallest table has 8 slots, because a set may hold many sections with few records each.
void reserveFor(StackMapIndex& ix, size_t n) {
    if (n * 2 <= ix.slots.size())
        return;
    size_t cap = 8;
    while (cap < n * 2)
        cap *= 2;
    std::vector<StackMapIndex::Slot> grown(cap);
    const size_t mask = cap - 1;
    for (const StackMapIndex::Slot& slot : ix.slots) {
        if (slot.offset == StackMapIndex::kEmpty)
            continue;
        size_t pos = static_cast<size_t>(hashAddr(slot.returnAddr)) & mask;
        while (grown[pos].offset != StackMapIndex::kEmpty)
            pos = (pos + 1) & mask;
        grown[pos] = slot;
    }
    ix.slots.swap(grown);
}

/// Enters the record at byte `offset` of the section under the return address `ra`, replacing an earlier
/// record with the same address.
///
/// The table must have room (see `reserveFor`). `ra` must not be 2^64 - 1, for which the end of the
/// span would wrap to 0; this is checked only by `assert`.
void insertRecord(StackMapIndex& ix, uint64_t ra, uint64_t offset) {
    assert(ra != ~static_cast<uint64_t>(0));
    const size_t mask = ix.slots.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(ra)) & mask;
    while (ix.slots[pos].offset != StackMapIndex::kEmpty) {
        if (ix.slots[pos].returnAddr == ra) {
            ix.slots[pos].offset = offset;
            return;
        }
        pos = (pos + 1) & mask;
    }
    ix.slots[pos].returnAddr = ra;
    ix.slots[pos].offset = offset;
    ++ix.records;
    if (ra < ix.lo)
        ix.lo = ra;
    if (ra >= ix.hi)
        ix.hi = ra + 1;
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// The set of sections
//===----------------------------------------------------------------------===//

namespace stackmap_detail {

/// One section of a map, with its index.
///
/// It does not change once a snapshot names it, except that the index of a parsed section is built
/// later, by `StackMap::ensureIndexed`.
struct Section {
    StackMap::SectionId id = 0;
    std::vector<uint8_t> owned;            ///< The map's copy of the bytes. Empty when they are borrowed.
    const uint8_t* data = nullptr;         ///< The bytes: `owned.data()`, or the caller's when borrowed.
    const uint8_t* callerData = nullptr;   ///< The caller's pointer. Never read through: a copy's may dangle.
    size_t size = 0;
    uint64_t loadBase = 0;
    std::atomic<bool> ready{false};        ///< Whether `index` is complete.
    std::once_flag once;                   ///< Guards the building of a parsed section's index.
    StackMapIndex index;
};

/// A searchable group of indexed sections, not changed once a snapshot holds it.
///
/// Levels share their sections, so a changed copy of a level does not copy any section.
struct Level {
    std::vector<std::shared_ptr<Section>> sections;  ///< Every section, by ascending id.
    std::vector<StackMapLookup::Entry> entries;      ///< The sections with records, by `lo` and then `id`.
    std::vector<uint64_t> starts;                    ///< Each cluster's lowest return address, ascending.
    std::vector<Cluster> clusters;
    uint64_t lo = ~static_cast<uint64_t>(0);         ///< The lowest return address of any section.
    uint64_t hi = 0;                                 ///< One past the highest.
    size_t records = 0;
    size_t functions = 0;
};

/// The sections of a map at one moment, if it has any.
///
/// Either `single` is set, and is the one parsed section, or `base` and `recent` both are. Only the pin
/// count changes after the snapshot is published.
struct Snapshot {
    std::shared_ptr<Section> single;
    std::shared_ptr<const Level> base;
    std::shared_ptr<const Level> recent;   ///< At most `kRecentMax` sections, with ids above those in `base`.
    std::atomic<uint64_t> pins{0};         ///< The lookups, and calls in progress, that use this snapshot.
};

/// Everything a map holds.
///
/// `writer` guards every member but the two atomics, which readers use without it. Those two are
/// aligned apart from the rest, so that a writer at work on the other members does not take the cache
/// line that every lookup touches, where a line is 64 bytes.
struct State {
    alignas(64) std::atomic<Snapshot*> current{nullptr};  ///< The same snapshot as `live`, for readers.
    std::atomic<uint64_t> entering{0};               ///< Readers between loading `current` and pinning it.
    alignas(64) std::mutex writer;                   ///< Held to change the map, but not while a removal waits.
    std::unique_ptr<Snapshot> live;                  ///< The current snapshot. Null for a map with no sections.
    std::vector<std::unique_ptr<Snapshot>> retired;  ///< Replaced snapshots that may still be pinned.
    /// The id and size of each borrowed section, by the address of its bytes.
    std::unordered_map<const uint8_t*, std::pair<StackMap::SectionId, size_t>> byCallerData;
    StackMap::SectionId nextId = 1;
};

/// The most sections that a snapshot's `recent` level holds; an add that would exceed it merges the
/// level into `base`. A larger number makes each add copy more, and a smaller one makes the merges,
/// which copy all of `base`, more frequent.
constexpr size_t kRecentMax = 256;

} // namespace stackmap_detail

namespace {

using stackmap_detail::Level;
using stackmap_detail::Section;
using stackmap_detail::Snapshot;
using stackmap_detail::State;

/// The number of lookups that this thread took and that are not yet destroyed, over all maps. Empty
/// lookups are not counted.
///
/// A removal on a thread that holds one could wait for itself, so it aborts if this is not 0. The
/// address of the variable also identifies the thread that took a lookup, but only while that thread
/// runs: a later thread may have its variable at the same address.
thread_local uint32_t t_lookupsHeld = 0;

/// A pin on a snapshot, given up on destruction unless `release` has handed it on.
class PinGuard {
public:
    /// Takes over the caller's pin on `s`. A null `s` makes a guard that holds nothing.
    explicit PinGuard(Snapshot* s) : s_(s) {}
    PinGuard(const PinGuard&) = delete;
    PinGuard& operator=(const PinGuard&) = delete;
    ~PinGuard() {
        if (s_)
            s_->pins.fetch_sub(1, std::memory_order_release);
    }
    /// Returns the snapshot and leaves the guard holding nothing. The caller must unpin it.
    Snapshot* release() {
        Snapshot* s = s_;
        s_ = nullptr;
        return s;
    }

private:
    Snapshot* s_;  ///< The pinned snapshot, which its map owns. Null when the guard holds nothing.
};

/// Returns a level with no sections. It is never destroyed, so maps may use it while the process exits.
const std::shared_ptr<const Level>& emptyLevel() {
    static const auto* const kEmpty = new std::shared_ptr<const Level>(std::make_shared<const Level>());
    return *kEmpty;
}

/// Returns whether `a` comes before `b` in a level: by the start of the span, then by id.
bool entryBefore(const StackMapLookup::Entry& a, const StackMapLookup::Entry& b) {
    return a.lo != b.lo ? a.lo < b.lo : a.id < b.id;
}

/// Returns a pointer to the section of `l` with id `id`, or null if there is none. It points into `l`.
const std::shared_ptr<Section>* sectionWithId(const Level& l, StackMap::SectionId id) {
    auto it = std::lower_bound(l.sections.begin(), l.sections.end(), id,
                               [](const std::shared_ptr<Section>& s, StackMap::SectionId v) { return s->id < v; });
    return it != l.sections.end() && (*it)->id == id ? &*it : nullptr;
}

/// Returns `ra` in hexadecimal, with a `0x` prefix.
std::string hexAddress(uint64_t ra) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(ra));
    return buf;
}

/// Returns the message that the return address `ra` has records in both section `a` and section `b`.
std::string duplicateMessage(uint64_t ra, uint64_t a, uint64_t b) {
    if (a > b)
        std::swap(a, b);
    return "return address " + hexAddress(ra) + " has stack map records in sections " + std::to_string(a) +
           " and " + std::to_string(b);
}

/// Prints that `ra` has records in both section `a` and section `b`, and aborts.
[[noreturn]] void fatalDuplicate(uint64_t ra, uint64_t a, uint64_t b) {
    std::fprintf(stderr, "[gc] FATAL: %s (HEAP_100)\n", duplicateMessage(ra, a, b).c_str());
    std::abort();
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// Indexes, levels and snapshots
//===----------------------------------------------------------------------===//

StackMap::StackMap() : state_(std::make_unique<State>()) {}
StackMap::~StackMap() = default;

void StackMap::ensureIndexed(Section& s) {
    // Once the index is built this load is all the work. It pairs with the release store below, so a
    // thread that reads true sees the whole index. `std::call_once` alone may do more than one load
    // even when the work is done.
    if (s.ready.load(std::memory_order_acquire))
        return;
    // A throw leaves the flag unset, so the next call builds the index again.
    std::call_once(s.once, [&s] {
        buildIndex(s.data, s.size, s.loadBase, s.id, s.index);
        s.ready.store(true, std::memory_order_release);
    });
}

StackMapLookup::Entry StackMap::entryOf(const Section& s) {
    StackMapLookup::Entry e;
    e.lo = s.index.lo;
    e.hi = s.index.hi;
    e.slots = s.index.slots.data();
    e.mask = s.index.slots.empty() ? 0 : s.index.slots.size() - 1;
    e.data = s.data;
    e.id = s.id;
    return e;
}

StackMapLookup::LevelView StackMap::viewOf(const Level& l) {
    StackMapLookup::LevelView v;
    v.lo = l.lo;
    v.hi = l.hi;
    v.nClusters = static_cast<uint32_t>(l.clusters.size());
    v.starts = l.starts.data();
    v.clusters = l.clusters.data();
    v.entries = l.entries.data();
    return v;
}

void StackMap::sweep(Level& l) {
    l.starts.clear();
    l.clusters.clear();
    l.lo = ~static_cast<uint64_t>(0);
    l.hi = 0;
    const size_t n = l.entries.size();
    size_t i = 0;
    while (i < n) {
        const size_t first = i;
        uint64_t hi = l.entries[i].hi;
        ++i;
        while (i < n && l.entries[i].lo < hi) {
            hi = std::max(hi, l.entries[i].hi);
            ++i;
        }
        l.starts.push_back(l.entries[first].lo);
        l.clusters.push_back(stackmap_detail::Cluster{hi, static_cast<uint32_t>(first), static_cast<uint32_t>(i - first)});
        l.hi = std::max(l.hi, hi);
    }
    if (!l.starts.empty())
        l.lo = l.starts.front();
}

std::shared_ptr<const Level> StackMap::withSection(const Level& l, std::shared_ptr<Section> s) {
    auto out = std::make_shared<Level>();
    out->sections.reserve(l.sections.size() + 1);
    out->sections.assign(l.sections.begin(), l.sections.end());
    out->records = l.records + s->index.records;
    out->functions = l.functions + s->index.functions;
    if (s->index.records == 0) {
        out->entries = l.entries;
    } else {
        const StackMapLookup::Entry e = entryOf(*s);
        out->entries.reserve(l.entries.size() + 1);
        auto at = std::lower_bound(l.entries.begin(), l.entries.end(), e, entryBefore);
        out->entries.insert(out->entries.end(), l.entries.begin(), at);
        out->entries.push_back(e);
        out->entries.insert(out->entries.end(), at, l.entries.end());
    }
    out->sections.push_back(std::move(s));
    sweep(*out);
    return out;
}

std::shared_ptr<const Level> StackMap::merged(const Level& base, const Level& recent) {
    auto out = std::make_shared<Level>();
    out->sections.reserve(base.sections.size() + recent.sections.size());
    out->sections.assign(base.sections.begin(), base.sections.end());
    out->sections.insert(out->sections.end(), recent.sections.begin(), recent.sections.end());
    out->entries.resize(base.entries.size() + recent.entries.size());
    std::merge(base.entries.begin(), base.entries.end(), recent.entries.begin(), recent.entries.end(),
               out->entries.begin(), entryBefore);
    out->records = base.records + recent.records;
    out->functions = base.functions + recent.functions;
    sweep(*out);
    return out;
}

std::shared_ptr<const Level> StackMap::without(const Level& l, const std::vector<SectionId>& ids) {
    auto gone = [&ids](uint64_t id) { return std::binary_search(ids.begin(), ids.end(), id); };
    auto out = std::make_shared<Level>();
    for (const std::shared_ptr<Section>& s : l.sections) {
        if (gone(s->id))
            continue;
        out->sections.push_back(s);
        out->records += s->index.records;
        out->functions += s->index.functions;
    }
    for (const StackMapLookup::Entry& e : l.entries)
        if (!gone(e.id))
            out->entries.push_back(e);
    sweep(*out);
    return out;
}

Snapshot* StackMap::pinCurrent(State& st) noexcept {
    st.entering.fetch_add(1, std::memory_order_seq_cst);
    Snapshot* s = st.current.load(std::memory_order_seq_cst);
    if (s)
        s->pins.fetch_add(1, std::memory_order_relaxed);  // ordered by the release below
    st.entering.fetch_sub(1, std::memory_order_release);
    return s;
}

void StackMap::publishLocked(State& st, std::unique_ptr<Snapshot> next) {
    // The one allocation, made first, so that a `std::bad_alloc` leaves the snapshots as they were.
    st.retired.reserve(st.retired.size() + 1);
    if (st.live)
        st.retired.push_back(std::move(st.live));
    st.live = std::move(next);
    st.current.store(st.live.get(), std::memory_order_seq_cst);
    // A reader that loaded a replaced pointer incremented `entering` before that load, and is counted
    // there until it has pinned the snapshot. Once this reads 0, each such pin is visible, and no
    // reader can newly pin a replaced snapshot.
    //
    // One counter serves all readers, so this waits for a moment when none of them is in the window.
    // Several threads that take lookups back to back can delay that moment, and this holds the writer
    // lock meanwhile.
    while (st.entering.load(std::memory_order_seq_cst) != 0)
        std::this_thread::yield();
    reclaimLocked(st);
}

void StackMap::reclaimLocked(State& st) {
    st.retired.erase(std::remove_if(st.retired.begin(), st.retired.end(),
                                    [](const std::unique_ptr<Snapshot>& s) {
                                        return s->pins.load(std::memory_order_acquire) == 0;
                                    }),
                     st.retired.end());
}

bool StackMap::replaceAll(const uint8_t* data, size_t size, uint64_t loadBase, Ownership ownership) {
    State& st = *state_;
    std::lock_guard<std::mutex> g(st.writer);
    std::unique_ptr<Snapshot> next;
    // Built aside, so that a `std::bad_alloc` while building it leaves the map's own as it was.
    decltype(st.byCallerData) byCallerData;
    const bool ok = data && size >= 16 && data[0] == 3;
    if (ok) {
        auto sec = std::make_shared<Section>();
        sec->id = st.nextId;
        sec->callerData = data;
        if (ownership == Ownership::Copy) {
            sec->owned.assign(data, data + size);
            sec->data = sec->owned.data();
        } else {
            sec->data = data;
            // So that `addSection` refuses these bytes, as it refuses those of a borrowed added section.
            byCallerData.emplace(data, std::make_pair(sec->id, size));
        }
        sec->size = size;
        sec->loadBase = loadBase;
        next = std::make_unique<Snapshot>();
        next->single = std::move(sec);
        ++st.nextId;
    }
    st.byCallerData.swap(byCallerData);
    // This frees the replaced snapshots, except one pinned by a lookup that was kept, unused, across
    // the parse. A later change frees that one, once the lookup is destroyed.
    publishLocked(st, std::move(next));
    return ok;
}

bool StackMap::parse(const uint8_t* data, size_t size, uint64_t loadBase) {
    return replaceAll(data, size, loadBase, Ownership::Copy);
}

bool StackMap::parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase) {
    return replaceAll(data, size, loadBase, Ownership::Borrow);
}

void StackMap::buildIndex(const uint8_t* data, size_t size, uint64_t loadBase, SectionId id,
                          StackMapIndex& ix) {
    // Start from empty. `call_once` runs this again after an exception, and some C libraries also run
    // it again in a child forked while another thread was in here. Either may have left a partial index.
    (void)id;  // read only by the ECO_GC_DEBUG dump
    ix = StackMapIndex{};
    BinaryReader reader(data, size);
#if ECO_GC_DEBUG
    size_t debugCount = 0;  // Records dumped so far; the first 20 are.
#endif

    // A function entry of the blob being read.
    struct Function {
        uint64_t address;      // The start address in the blob plus `loadBase`.
        uint64_t recordCount;  // How many records it owns, following those of the entries before it.
    };
    std::vector<Function> functions;

    while (reader.hasRemaining(16)) {
        // Blobs start at multiples of 8 bytes, so there may be padding between them.
        reader.alignTo(8);
        if (!reader.hasRemaining(16))
            break;

        uint8_t version = reader.readU8();
        // Zero padding at the end of the section also ends the loop here.
        if (version != 3)
            break;

        reader.skip(1); // reserved
        reader.skip(2); // reserved

        uint32_t numFunctions = reader.readU32();
        uint32_t numConstants = reader.readU32();
        uint32_t numRecords = reader.readU32();

        // An upper bound: duplicates and dropped records leave the table emptier.
        reserveFor(ix, ix.records + numRecords);

        functions.resize(numFunctions);
        for (uint32_t i = 0; i < numFunctions; i++) {
            functions[i].address = reader.readU64() + loadBase;
            reader.skip(8); // stackSize
            functions[i].recordCount = reader.readU64();
        }
        ix.functions += numFunctions;

        // The constant pool is not indexed. No function here returns its values.
        reader.skip(static_cast<size_t>(numConstants) * 8);

        // Each function entry owns the next `recordCount` records, in order. The inner
        // loop passes over entries with no records.
        uint32_t funcIdx = 0;
        uint64_t recordsForFunc = 0;

        for (uint32_t i = 0; i < numRecords; i++) {
            while (funcIdx < numFunctions && recordsForFunc >= functions[funcIdx].recordCount) {
                recordsForFunc = 0;
                funcIdx++;
            }

            const size_t recordOffset = reader.position();
            reader.skip(8); // patchPointID
            uint32_t instructionOffset = reader.readU32();
            reader.skip(2); // reserved
            uint16_t numLocations = reader.readU16();

            // The locations, 12 bytes each, then padding to 8 bytes.
            reader.skip(static_cast<size_t>(numLocations) * 12);
            reader.alignTo(8);

            // 2 bytes of padding, the number of live-outs, the live-outs, 4 bytes each, and padding to 8.
            reader.skip(2);
            uint16_t numLiveOuts = reader.readU16();
            reader.skip(static_cast<size_t>(numLiveOuts) * 4);
            reader.alignTo(8);

            // Without a function entry there is no address for the record, so it is dropped.
            if (funcIdx < numFunctions) {
                const uint64_t returnAddr = functions[funcIdx].address + instructionOffset;
                insertRecord(ix, returnAddr, recordOffset);
#if ECO_GC_DEBUG
                if (debugCount < 20) {
                    const StackMapRecordRef rec(data + recordOffset);
                    fprintf(stderr, "[stackmap-parse] section %llu record %u: func=0x%lx instOff=%u -> key=0x%lx numLocs=%u\n",
                            (unsigned long long)id, i, (unsigned long)functions[funcIdx].address, rec.instructionOffset(),
                            (unsigned long)returnAddr, (unsigned)rec.numLocations());
                    for (uint16_t j = 0; j < rec.numLocations() && j < 16; j++) {
                        const StackMapLocation loc = rec.location(j);
                        const char* kindName = loc.kind == 1 ? "Register" :
                                               loc.kind == 2 ? "Direct" :
                                               loc.kind == 3 ? "Indirect" :
                                               loc.kind == 4 ? "Constant" :
                                               loc.kind == 5 ? "ConstIdx" : "???";
                        fprintf(stderr, "[stackmap-parse] section %llu   loc[%u] %s reg=%u off=%d size=%u\n",
                                (unsigned long long)id, (unsigned)j, kindName, (unsigned)loc.dwarfRegNum,
                                (int)loc.offset, (unsigned)loc.sizeInBytes);
                    }
                    debugCount++;
                }
#endif
            }

            recordsForFunc++;
        }
    }

#if ECO_GC_DEBUG
    {
        size_t totalLocs = 0, nRegister = 0, nDirect = 0, nIndirect = 0, nConst = 0, nConstIdx = 0, nOther = 0;
        size_t zeroLocRecords = 0;
        for (const StackMapIndex::Slot& slot : ix.slots) {
            if (slot.offset == StackMapIndex::kEmpty)
                continue;
            const StackMapRecordRef rec(data + slot.offset);
            if (rec.numLocations() == 0)
                zeroLocRecords++;
            for (const StackMapLocation loc : rec.locations()) {
                totalLocs++;
                // Cast to integer so `default` remains reachable for values read from the binary that
                // fall outside the enum.
                switch (static_cast<unsigned>(loc.kind)) {
                    case StackMapLocation::Register:      nRegister++; break;
                    case StackMapLocation::Direct:        nDirect++; break;
                    case StackMapLocation::Indirect:      nIndirect++; break;
                    case StackMapLocation::Constant:      nConst++; break;
                    case StackMapLocation::ConstantIndex: nConstIdx++; break;
                    default:                              nOther++; break;
                }
            }
        }
        fprintf(stderr,
                "[stackmap-summary] section %llu: %zu records (%zu with 0 locs), %zu total locations\n"
                "  Register=%zu Direct=%zu Indirect=%zu Constant=%zu ConstIndex=%zu Other=%zu\n",
                (unsigned long long)id, ix.records, zeroLocRecords, totalLocs,
                nRegister, nDirect, nIndirect, nConst, nConstIdx, nOther);
    }
#endif
}

//===----------------------------------------------------------------------===//
// Lookups
//===----------------------------------------------------------------------===//

StackMapLookup StackMap::lookup() const {
    Snapshot* s = pinCurrent(*state_);
    if (!s)
        return {};
    PinGuard guard(s);  // so that an empty result, or a throw while indexing, unpins
    StackMapLookup l;
    if (s->single) {
        ensureIndexed(*s->single);
        const StackMapIndex& ix = s->single->index;
        if (ix.records == 0)
            return {};
        l.single_ = entryOf(*s->single);
        l.lo_ = ix.lo;
        l.hi_ = ix.hi;
    } else {
        const Level& b = *s->base;
        const Level& r = *s->recent;
        const size_t withRecords = b.entries.size() + r.entries.size();
        if (withRecords == 0)
            return {};
        if (withRecords == 1) {
            l.single_ = b.entries.empty() ? r.entries[0] : b.entries[0];
            l.lo_ = l.single_.lo;
            l.hi_ = l.single_.hi;
        } else {
            l.levels_ = true;
            l.base_ = viewOf(b);
            l.recent_ = viewOf(r);
            l.lo_ = std::min(b.lo, r.lo);
            l.hi_ = std::max(b.hi, r.hi);
        }
    }
    l.snap_ = guard.release();
    l.owner_ = &t_lookupsHeld;
    ++t_lookupsHeld;
    return l;
}

StackMapLookup::StackMapLookup(StackMapLookup&& other) noexcept
    : lo_(other.lo_), hi_(other.hi_), levels_(other.levels_), single_(other.single_), base_(other.base_),
      recent_(other.recent_), snap_(other.snap_), owner_(other.owner_) {
    // `find` tests the span first, and an empty one rejects every address, so the moved-from lookup
    // does not read the snapshot it gave away.
    other.lo_ = ~static_cast<uint64_t>(0);
    other.hi_ = 0;
    other.levels_ = false;
    other.snap_ = nullptr;
    other.owner_ = nullptr;
}

StackMapLookup::~StackMapLookup() {
    if (snap_) {
        if (owner_ != &t_lookupsHeld) {
            std::fprintf(stderr, "[gc] FATAL: a StackMapLookup was destroyed on a thread other than the one "
                                 "that took it (HEAP_100)\n");
            std::abort();
        }
        snap_->pins.fetch_sub(1, std::memory_order_release);
        --t_lookupsHeld;
    }
}

StackMapRecordRef StackMapLookup::probe(const Entry& e, uint64_t returnAddress) {
    size_t pos = static_cast<size_t>(hashAddr(returnAddress)) & e.mask;
    while (e.slots[pos].offset != StackMapIndex::kEmpty) {
        if (e.slots[pos].returnAddr == returnAddress)
            return StackMapRecordRef(e.data + e.slots[pos].offset);
        pos = (pos + 1) & e.mask;
    }
    return {};
}

StackMapRecordRef StackMapLookup::find(uint64_t returnAddress) const {
    // Also rejects every address when the lookup is empty (lo_ > hi_).
    if (returnAddress < lo_ || returnAddress >= hi_)
        return {};
    if (!levels_)
        return probe(single_, returnAddress);
    return findInLevels(returnAddress);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
StackMapRecordRef StackMapLookup::findInCluster(const LevelView& v, uint32_t cluster, uint64_t returnAddress,
                                                uint64_t* foundId) {
    const stackmap_detail::Cluster& c = v.clusters[cluster];
    StackMapRecordRef found;
    for (uint32_t i = c.first; i < c.first + c.count; ++i) {
        const Entry& e = v.entries[i];
        if (e.lo > returnAddress)
            break;  // members are sorted by lo
        if (returnAddress >= e.hi)
            continue;
        const StackMapRecordRef r = probe(e, returnAddress);
        if (!r)
            continue;
        if (found)
            fatalDuplicate(returnAddress, *foundId, e.id);
        found = r;
        *foundId = e.id;
    }
    return found;
}

namespace {

/// Returns `ifAtMost` if `v` is at most `limit`, and `otherwise` if not. When GCC or Clang compiles it
/// for x86-64, it does so without a branch.
///
/// A compiler may turn the plain conditional expression into a branch. In a binary search that branch
/// would be hard to predict, which is why the conditional move is written out.
inline uint64_t selectIfAtMost(uint64_t v, uint64_t limit, uint64_t ifAtMost, uint64_t otherwise) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    __asm__("cmpq %[limit], %[v]\n\tcmovbeq %[yes], %[r]"
            : [r] "+r"(otherwise)
            : [v] "r"(v), [limit] "r"(limit), [yes] "r"(ifAtMost)
            : "cc");
    return otherwise;
#else
    return v <= limit ? ifAtMost : otherwise;
#endif
}

} // anonymous namespace

StackMapRecordRef StackMapLookup::findInLevel(const LevelView& v, uint64_t returnAddress, uint64_t* foundId) {
    if (returnAddress < v.lo || returnAddress >= v.hi)
        return {};
    // Find the last cluster that starts at or below the address. There is one, because `v.starts[0]`
    // is `v.lo`.
    uint64_t ci64 = 0;
    uint32_t len = v.nClusters;
    while (len > 1) {
        const uint32_t half = len / 2;
        ci64 = selectIfAtMost(v.starts[ci64 + half], returnAddress, ci64 + half, ci64);
        len -= half;
    }
    const uint32_t ci = static_cast<uint32_t>(ci64);
    const stackmap_detail::Cluster& c = v.clusters[ci];
    if (returnAddress >= c.hi)
        return {};  // in a gap between two clusters
    if (c.count == 1) {
        *foundId = v.entries[c.first].id;
        return probe(v.entries[c.first], returnAddress);
    }
    return findInCluster(v, ci, returnAddress, foundId);
}

StackMapRecordRef StackMapLookup::findInLevels(uint64_t returnAddress) const {
    uint64_t baseId = 0;
    const StackMapRecordRef inBase = findInLevel(base_, returnAddress, &baseId);
    uint64_t recentId = 0;
    const StackMapRecordRef inRecent = findInLevel(recent_, returnAddress, &recentId);
    if (inBase && inRecent)
        fatalDuplicate(returnAddress, baseId, recentId);
    return inBase ? inBase : inRecent;
}

//===----------------------------------------------------------------------===//
// Adding and removing sections
//===----------------------------------------------------------------------===//

StackMap::SectionId StackMap::addSection(const uint8_t* data, size_t size, Ownership ownership, uint64_t loadBase,
                                         std::string* error) {
    auto fail = [error](std::string why) -> SectionId {
        if (error)
            *error = std::move(why);
        return 0;
    };
    if (!data || size < 16 || data[0] != 3)
        return fail("not an LLVM stack map v3 section (fewer than 16 bytes, or version byte not 3)");
    uint32_t nf;
    std::memcpy(&nf, data + 4, 4);
    if (16 + static_cast<uint64_t>(nf) * 24 > size)
        return fail("the first blob's function table runs past the end of the section");

    std::shared_ptr<Section> sec;
    try {
        sec = std::make_shared<Section>();
        if (ownership == Ownership::Copy)
            sec->owned.assign(data, data + size);
    } catch (const std::bad_alloc&) {
        return fail("out of memory copying the section");
    }
    sec->callerData = data;
    sec->data = ownership == Ownership::Copy ? sec->owned.data() : data;
    sec->size = size;
    sec->loadBase = loadBase;
    try {
        // Not through `ensureIndexed`: no other thread can see the section yet, so it needs no
        // `call_once`. An exception thrown through `call_once` may have to cross a frame of the C
        // library, and a process that mixes unwinders may crash there.
        buildIndex(sec->data, sec->size, sec->loadBase, 0, sec->index);
        sec->ready.store(true, std::memory_order_release);
    } catch (const std::bad_alloc&) {
        return fail("out of memory indexing the section");
    }

    State& st = *state_;
    std::lock_guard<std::mutex> g(st.writer);
    // The size does not matter: bytes at the address of a borrowed section are the same bytes, or fewer
    // or more of them, and with the same load base their records would be in two sections.
    if (auto it = st.byCallerData.find(data); it != st.byCallerData.end())
        return fail("these bytes are already stack map section " + std::to_string(it->second.first));
    std::shared_ptr<const Level> base = emptyLevel();
    std::shared_ptr<const Level> recent = emptyLevel();
    std::shared_ptr<Section> parsed;
    if (st.live && st.live->single) {
        // The parsed section becomes the only member of the base level.
        parsed = st.live->single;
        // This indexes the section if no query has yet. It runs under `call_once`, unlike the build
        // above, so in a process that mixes unwinders running out of memory here may crash instead of
        // throwing `std::bad_alloc`.
        ensureIndexed(*parsed);
        base = withSection(*base, parsed);
    } else if (st.live) {
        base = st.live->base;
        recent = st.live->recent;
    }
    const SectionId id = st.nextId;
    sec->id = id;
    recent = withSection(*recent, sec);
    if (recent->sections.size() > stackmap_detail::kRecentMax) {
        base = merged(*base, *recent);
        recent = emptyLevel();
    }
    auto next = std::make_unique<Snapshot>();
    next->base = std::move(base);
    next->recent = std::move(recent);
    // Only borrowed bytes are remembered. They stay valid until the section is removed, so nothing else
    // can be at their address. The buffer of a copied section may be freed at once, and another section
    // may then be built at the same address.
    st.retired.reserve(st.retired.size() + 1);  // so that `publishLocked` cannot throw
    if (ownership == Ownership::Borrow)
        st.byCallerData.emplace(data, std::make_pair(id, size));
    // Nothing below throws.
    ++st.nextId;
    publishLocked(st, std::move(next));
    return id;
}

bool StackMap::removeSection(SectionId id) {
    return removeSections(&id, 1) == 1;
}

size_t StackMap::removeSections(const SectionId* ids, size_t count) {
    if (t_lookupsHeld != 0) {
        std::fprintf(stderr, "[gc] FATAL: removeSection called by a thread that holds a StackMapLookup (HEAP_100)\n");
        std::abort();
    }
    std::vector<SectionId> wanted(ids, ids + count);
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());

    State& st = *state_;
    std::vector<SectionId> removed;  // ascending
    // Whether any of the sections was in the set. If so, the set without them has been published.
    const bool any = [&] {
        std::lock_guard<std::mutex> g(st.writer);
        if (!st.live)
            return false;
        Snapshot& cur = *st.live;
        std::vector<std::pair<const uint8_t*, SectionId>> removedKeys;
        bool inBase = false;
        bool inRecent = false;
        for (SectionId id : wanted) {
            if (cur.single) {
                if (cur.single->id == id) {
                    removed.push_back(id);
                    removedKeys.emplace_back(cur.single->callerData, id);
                }
            } else if (const auto* s = sectionWithId(*cur.base, id)) {
                removed.push_back(id);
                removedKeys.emplace_back((*s)->callerData, id);
                inBase = true;
            } else if (const auto* s = sectionWithId(*cur.recent, id)) {
                removed.push_back(id);
                removedKeys.emplace_back((*s)->callerData, id);
                inRecent = true;
            }
        }
        if (removed.empty())
            return false;

        std::unique_ptr<Snapshot> next;
        if (!cur.single) {
            std::shared_ptr<const Level> base = inBase ? without(*cur.base, removed) : cur.base;
            std::shared_ptr<const Level> recent = inRecent ? without(*cur.recent, removed) : cur.recent;
            if (!base->sections.empty() || !recent->sections.empty()) {
                next = std::make_unique<Snapshot>();
                next->base = std::move(base);
                next->recent = std::move(recent);
            }
        }
        publishLocked(st, std::move(next));
        for (const auto& [key, id] : removedKeys) {
            // The id is compared because the key of a copied section may by now belong to a borrowed one.
            auto it = st.byCallerData.find(key);
            if (it != st.byCallerData.end() && it->second.first == id)
                st.byCallerData.erase(it);
        }
        return true;
    }();
    if (!any)
        return 0;

    // Wait for the lookups pinned on a snapshot that names a removed section. The writer lock is taken
    // only to read the retired list and never across the wait, so a thread that holds such a lookup can
    // still add a section and then destroy its lookup. A snapshot that names a removed section stays in
    // the list while it is pinned, because only an unpinned one is freed. No later snapshot names a
    // removed section, because ids are never reused.
    auto names = [&removed](const Snapshot& s) {
        auto gone = [&removed](SectionId id) { return std::binary_search(removed.begin(), removed.end(), id); };
        if (s.single)
            return gone(s.single->id);
        for (const Level* l : {s.base.get(), s.recent.get()})
            for (const std::shared_ptr<Section>& sec : l->sections)
                if (gone(sec->id))
                    return true;
        return false;
    };
    for (;;) {
        {
            std::lock_guard<std::mutex> g(st.writer);
            bool busy = false;
            for (const std::unique_ptr<Snapshot>& r : st.retired) {
                if (r->pins.load(std::memory_order_acquire) != 0 && names(*r)) {
                    busy = true;
                    break;
                }
            }
            if (!busy) {
                reclaimLocked(st);
                return removed.size();
            }
        }
        std::this_thread::yield();
    }
}

//===----------------------------------------------------------------------===//
// Counts and checks
//===----------------------------------------------------------------------===//

size_t StackMap::numSections() const {
    Snapshot* s = pinCurrent(*state_);
    if (!s)
        return 0;
    PinGuard guard(s);
    if (s->single)
        return 1;
    return s->base->sections.size() + s->recent->sections.size();
}

size_t StackMap::numRecords() const {
    Snapshot* s = pinCurrent(*state_);
    if (!s)
        return 0;
    PinGuard guard(s);
    if (s->single) {
        ensureIndexed(*s->single);
        return s->single->index.records;
    }
    return s->base->records + s->recent->records;
}

size_t StackMap::numFunctions() const {
    Snapshot* s = pinCurrent(*state_);
    if (!s)
        return 0;
    PinGuard guard(s);
    if (s->single) {
        ensureIndexed(*s->single);
        return s->single->index.functions;
    }
    return s->base->functions + s->recent->functions;
}

bool StackMap::verifySections(std::string* error) const {
    Snapshot* s = pinCurrent(*state_);
    if (!s)
        return true;
    PinGuard guard(s);
    if (s->single)
        ensureIndexed(*s->single);
    return checkDuplicates(*s, error);
}

bool StackMap::checkDuplicates(const Snapshot& s, std::string* error) {
    if (s.single)
        return true;  // one section cannot clash with another
    auto report = [error](uint64_t ra, uint64_t a, uint64_t b) {
        if (error)
            *error = duplicateMessage(ra, a, b);
        return false;
    };
    // Within each level: only members of one cluster can share an address.
    for (const Level* l : {s.base.get(), s.recent.get()}) {
        for (const stackmap_detail::Cluster& c : l->clusters) {
            if (c.count < 2)
                continue;
            for (uint32_t i = c.first; i < c.first + c.count; ++i) {
                const StackMapLookup::Entry& e = l->entries[i];
                for (size_t k = 0; k <= e.mask; ++k) {
                    const StackMapIndex::Slot& slot = e.slots[k];
                    if (slot.offset == StackMapIndex::kEmpty)
                        continue;
                    const uint64_t ra = slot.returnAddr;
                    for (uint32_t j = c.first; j < c.first + c.count; ++j) {
                        const StackMapLookup::Entry& o = l->entries[j];
                        if (j == i || ra < o.lo || ra >= o.hi)
                            continue;
                        if (StackMapLookup::probe(o, ra))
                            return report(ra, e.id, o.id);
                    }
                }
            }
        }
    }
    // Across the levels: every address of a recent section, looked up in base. The loop above found no
    // duplicate within base, so `findInLevel` does not abort.
    if (s.base->entries.empty())
        return true;
    const StackMapLookup::LevelView base = viewOf(*s.base);
    for (const StackMapLookup::Entry& e : s.recent->entries) {
        for (size_t k = 0; k <= e.mask; ++k) {
            const StackMapIndex::Slot& slot = e.slots[k];
            if (slot.offset == StackMapIndex::kEmpty)
                continue;
            uint64_t id = 0;
            if (StackMapLookup::findInLevel(base, slot.returnAddr, &id))
                return report(slot.returnAddr, id, e.id);
        }
    }
    return true;
}

StackMap& globalStackMap() {
    static StackMap* const m = new StackMap;
    return *m;
}

} // namespace Elm
