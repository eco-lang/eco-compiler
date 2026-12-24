// The collector finds the heap pointers in frames of compiled code only through `StackMap`. A record it fails
// to find, or finds with the wrong locations, can mean that a live object is freed or that a stale pointer stays in
// use. These tests give the table sections whose records are known, and check what it finds.
//
// Fixture. No compiler output and no real stack is involved. `SectionBuilder` writes sections byte by byte in
// version 3 of the LLVM stack map format, with junk in two of the reserved fields. Function addresses are made-up
// numbers. `expectedRecords` works out which records a table must hold from the same description of the section,
// without the parser. `assertHolds` compares a map with that answer, and also asks for the addresses next to each
// record. For tests with many sections, `fnBlob` and `unitSections` give each record locations computed from
// its return address (`locsFor`), so that a record found at the wrong address is noticed. `finishesWithin` puts a
// time limit on work that could hang, and `runDeathChild` runs work that is expected to abort in a child process.
//
// What the tests with one section establish:
// - A map never parsed is empty. So is a map after a parse that was refused, even if an earlier one succeeded.
// - The records of one blob are found with their locations: none, 1, 3 and 40 of them, with and without live-outs.
// - The load base is added to the function addresses.
// - Several blobs are read, and reading stops at a header whose version is not 3.
// - A function without records does not shift the records of the next one. Records beyond the functions' counts are
//   dropped. Of two records at one return address the later is kept.
// - 4,500 records in three blobs are all found.
// - `parse` copies the bytes. `parseInPlace` reads the caller's. A new parse replaces the old section.
// - A record of a copied section can be read after the caller's bytes are freed.
// - Eight threads released together to query a map not yet indexed all find every record.
// - A property checks random sections of 1 to 4 blobs.
//
// What the tests with several sections establish:
// - Sections added out of address order are found, apart from each other or with interleaved spans. For four
//   interleaved ones every order is tried.
// - Two sections with a record for one address are reported by `verifySections`, and a lookup of that address
//   aborts. This is checked within one level of the map and across its two levels.
// - Bytes that the map already borrows are refused, as are four kinds of malformed input.
// - A parsed section is indexed no earlier than the first lookup, an added one during the add, and an added one is
//   not indexed again by later adds.
// - A section without records is accepted, and a lookup of a map that holds only that section is empty.
// - A lookup keeps the set it was taken from. A removal waits for the lookups that see the section, and not for
//   one that does not. It aborts on a thread that holds a lookup.
// - A thread that holds a lookup can add a section while a removal waits for that lookup. Whether the two overlap
//   depends on timing.
// - An add that runs out of memory adds no section, and works when repeated with the header repaired.
// - `Ownership::Copy` and `Ownership::Borrow` hold the bytes as they say. A parse replaces added sections, and
//   sections can be added after a parse.
// - Adds and removals work while other threads look up, and 20,000 sections can be added from 8 threads.
// - One call removes sections from both levels.
// - The time of a lookup stays within a wide bound as the number of sections grows.
// - A moved-from lookup finds nothing. A lookup destroyed on another thread aborts.
// - A property checks random sets of 1 to 600 sections.
//
// The *levels* are the two groups a map keeps added sections in, base and recent. An add that would leave more than
// 256 sections in recent moves them all to base. Some tests choose their section counts to have sections in both.
//
// Tests that need a child process are absent on Windows, and so is part of the test across the two levels. The
// out-of-memory test runs only on Linux.
//
// Among what is not tested: sections written by LLVM and walks of real stacks; `globalStackMap`; a load base other
// than 0 for an added section; a section cut short after its first function table; running out of memory while a
// parsed section is indexed; and data races as such, since the tests with threads check only results. The
// program `benchmarks/stackmap-bench.cpp` has modes with threads that can be built with ThreadSanitizer.

#include "StackMapTest.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <latch>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <rapidcheck.h>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "StackMap.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

namespace {

// ---------------------------------------------------------------------------------------------------------
// Building sections
// ---------------------------------------------------------------------------------------------------------

/// One location of a record, as it is to be written in a section.
struct Loc {
    uint8_t kind;  ///< A `StackMapLocation::Kind`, or any other number.
    uint16_t size;
    uint16_t reg;  ///< The DWARF register number.
    int32_t offset;
};

/// One record, as it is to be written in a section.
struct Rec {
    uint64_t id;
    uint32_t instOffset;
    std::vector<Loc> locs;
    uint16_t liveOuts = 0;  ///< How many live-out entries follow the locations. Their contents are made up.
};

/// One entry of a blob's function table.
struct Fn {
    uint64_t address;
    uint64_t stackSize;
    uint64_t recordCount;  ///< How many records the entry claims. The blob may hold more or fewer.
};

/// The contents of one blob: a header with a function table, a constant pool and records. The records belong to
/// the functions in order, each function taking as many as its `recordCount`.
struct Blob {
    std::vector<Fn> fns;
    std::vector<uint64_t> constants;
    std::vector<Rec> recs;
};

/// A section's bytes, in storage aligned to 8 bytes.
///
/// A copy has storage of its own, so to a `StackMap` it is another section. A move keeps the bytes at the same
/// address. The storage is longer than the section by at least 8 zero bytes, which are not part of it.
struct Section {
    std::vector<uint64_t> words;
    size_t size = 0;  ///< The section's length in bytes.
    /// Returns the first byte. The pointer is valid until the section is destroyed or assigned to.
    const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(words.data()); }
    /// Returns the first byte, for a test that alters the section. It is valid for as long as `data()` is.
    uint8_t* bytes() { return reinterpret_cast<uint8_t*>(words.data()); }
};

/// The bytes of a section under construction, in version 3 of the LLVM stack map format and host byte order.
///
/// Parts are appended in the order of the calls, and nothing checks that together they form a valid section.
class SectionBuilder {
public:
    /// Appends one version 3 blob, whose header counts are the sizes of the vectors in `b`. If the length so far is
    /// a multiple of 8, it is one again afterwards, so another blob can follow at once.
    SectionBuilder& blob(const Blob& b) {
        put<uint8_t>(3);
        put<uint8_t>(0);
        put<uint16_t>(0);
        put<uint32_t>(static_cast<uint32_t>(b.fns.size()));
        put<uint32_t>(static_cast<uint32_t>(b.constants.size()));
        put<uint32_t>(static_cast<uint32_t>(b.recs.size()));
        for (const Fn& f : b.fns) {
            put<uint64_t>(f.address);
            put<uint64_t>(f.stackSize);
            put<uint64_t>(f.recordCount);
        }
        for (uint64_t c : b.constants)
            put<uint64_t>(c);
        for (const Rec& r : b.recs) {
            put<uint64_t>(r.id);
            put<uint32_t>(r.instOffset);
            put<uint16_t>(0);
            put<uint16_t>(static_cast<uint16_t>(r.locs.size()));
            for (const Loc& l : r.locs) {
                put<uint8_t>(l.kind);
                put<uint8_t>(0xA5);   // reserved: junk that a reader must ignore
                put<uint16_t>(l.size);
                put<uint16_t>(l.reg);
                put<uint16_t>(0x5A5A); // reserved: junk that a reader must ignore
                put<int32_t>(l.offset);
            }
            pad8();
            put<uint16_t>(0);
            put<uint16_t>(r.liveOuts);
            for (uint16_t i = 0; i < r.liveOuts; ++i) {
                put<uint16_t>(static_cast<uint16_t>(7 + i));
                put<uint8_t>(0);
                put<uint8_t>(8);
            }
            pad8();
        }
        return *this;
    }

    /// Appends `n` bytes of `value`.
    SectionBuilder& raw(size_t n, uint8_t value = 0) {
        bytes_.insert(bytes_.end(), n, value);
        return *this;
    }

    /// Returns a section with the bytes appended so far.
    Section build() const {
        Section s;
        s.size = bytes_.size();
        s.words.assign((bytes_.size() + 7) / 8 + 1, 0);
        std::memcpy(s.words.data(), bytes_.data(), bytes_.size());
        return s;
    }

private:
    /// Appends the bytes of `v`, which must be an integer.
    template <class T>
    void put(T v) {
        const size_t at = bytes_.size();
        bytes_.resize(at + sizeof v);
        std::memcpy(bytes_.data() + at, &v, sizeof v);
    }
    /// Appends zeros up to the next multiple of 8 bytes from the start.
    void pad8() {
        while (bytes_.size() % 8)
            bytes_.push_back(0);
    }
    std::vector<uint8_t> bytes_;
};

/// Builds a section of `blobs`, one after another.
Section sectionOf(const std::vector<Blob>& blobs) {
    SectionBuilder b;
    for (const Blob& blob : blobs)
        b.blob(blob);
    return b.build();
}

/// Returns the locations of the records that a table must hold for a section of `blobs`, by return address.
///
/// It applies the rules of `StackMap::lookup` without using the parser. In each blob a function takes the next
/// `recordCount` records. Records left over are dropped, and a later record replaces an earlier one with the same
/// return address. `loadBase` is added to every address.
std::map<uint64_t, std::vector<Loc>> expectedRecords(const std::vector<Blob>& blobs, uint64_t loadBase = 0) {
    std::map<uint64_t, std::vector<Loc>> out;
    for (const Blob& b : blobs) {
        size_t fi = 0;
        uint64_t inFn = 0;
        for (const Rec& r : b.recs) {
            while (fi < b.fns.size() && inFn >= b.fns[fi].recordCount) {
                inFn = 0;
                ++fi;
            }
            if (fi < b.fns.size())
                out[b.fns[fi].address + loadBase + r.instOffset] = r.locs;
            ++inFn;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------
// Querying the table
// ---------------------------------------------------------------------------------------------------------

/// Returns the locations of the record at `ra`, found with a lookup of its own, or `nullopt` if there is none.
std::optional<std::vector<StackMapLocation>> locationsAt(const StackMap& m, uint64_t ra) {
    const StackMapRecordRef rec = m.findRecord(ra);
    if (!rec)
        return std::nullopt;
    std::vector<StackMapLocation> out;
    for (const StackMapLocation loc : rec.locations())
        out.push_back(loc);
    return out;
}

/// Returns whether `got` has the locations of `want`, in the same order and alike in every field.
bool sameLocations(const std::vector<StackMapLocation>& got, const std::vector<Loc>& want) {
    if (got.size() != want.size())
        return false;
    for (size_t i = 0; i < got.size(); ++i) {
        if (static_cast<uint8_t>(got[i].kind) != want[i].kind || got[i].sizeInBytes != want[i].size ||
            got[i].dwarfRegNum != want[i].reg || got[i].offset != want[i].offset)
            return false;
    }
    return true;
}

/// Throws unless `m` counts as many records as `want` has, finds each of them with its locations, and finds
/// nothing one byte before and after each, except where `want` has a record there too.
void assertHolds(const StackMap& m, const std::map<uint64_t, std::vector<Loc>>& want) {
    TEST_ASSERT(m.numRecords() == want.size());
    TEST_ASSERT(m.hasRecords() == !want.empty());
    for (const auto& [ra, locs] : want) {
        auto got = locationsAt(m, ra);
        TEST_ASSERT(got.has_value());
        TEST_ASSERT(sameLocations(*got, locs));
        for (uint64_t probe : {ra - 1, ra + 1})
            if (!want.count(probe))
                TEST_ASSERT(!locationsAt(m, probe).has_value());
    }
    if (!want.empty()) {
        TEST_ASSERT(!locationsAt(m, want.begin()->first - 1).has_value());
        TEST_ASSERT(!locationsAt(m, want.rbegin()->first + 1).has_value());
    }
}

/// Returns `n` made-up locations of 8 bytes. They depend on `seed`, and their kinds run through the five that the
/// format defines.
std::vector<Loc> someLocs(int n, int seed) {
    std::vector<Loc> v;
    for (int i = 0; i < n; ++i)
        v.push_back(Loc{static_cast<uint8_t>(1 + (i + seed) % 5), static_cast<uint16_t>(8),
                        static_cast<uint16_t>((i * 3 + seed) % 17), static_cast<int32_t>(-8 * (i + 1) + seed)});
    return v;
}

/// Returns one blob with two functions of two records each. The records are at 0x400010, 0x400024, 0x401008 and
/// 0x401030, and have 0, 1, 40 and 3 locations. The middle two have live-outs.
std::vector<Blob> basicBlobs() {
    Blob b;
    b.fns = {Fn{0x400000, 64, 2}, Fn{0x401000, 32, 2}};
    b.constants = {42, 43};
    b.recs = {Rec{1, 0x10, {}, 0}, Rec{2, 0x24, someLocs(1, 1), 2}, Rec{3, 0x8, someLocs(40, 2), 1},
              Rec{4, 0x30, someLocs(3, 3), 0}};
    return {b};
}

/// Returns `blobs` blobs, each with one function of `perBlob` records, 16 bytes apart and with 0 to 3 locations.
std::vector<Blob> largeBlobs(int blobs, int perBlob) {
    std::vector<Blob> out;
    for (int bi = 0; bi < blobs; ++bi) {
        Blob b;
        b.fns = {Fn{0x10000000ull + 0x1000000ull * bi, 16, static_cast<uint64_t>(perBlob)}};
        for (int r = 0; r < perBlob; ++r)
            b.recs.push_back(Rec{static_cast<uint64_t>(r), static_cast<uint32_t>(16 * r + 5), someLocs(r % 4, r), 0});
        out.push_back(b);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------
// Tests with one section
// ---------------------------------------------------------------------------------------------------------

/// Checks that a new map has no records and no functions, finds nothing, and gives an empty lookup.
void testNeverParsed() {
    StackMap m;
    TEST_ASSERT(!m.hasRecords());
    TEST_ASSERT(m.numRecords() == 0);
    TEST_ASSERT(m.numFunctions() == 0);
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
    TEST_ASSERT(m.lookup().empty());
}

/// Checks that `parse` refuses null bytes, 15 bytes and a version 2 header, that `parseInPlace` refuses 15 bytes, and
/// that the map is still empty then. Also checks that a refused `parseInPlace` empties a map that had records.
void testFailedParses() {
    Section good = sectionOf(basicBlobs());
    Section v2 = SectionBuilder().raw(16).build();
    v2.bytes()[0] = 2;
    StackMap m;
    TEST_ASSERT(!m.parse(nullptr, 0));
    TEST_ASSERT(!m.parse(good.data(), 15));
    TEST_ASSERT(!m.parseInPlace(good.data(), 15));
    TEST_ASSERT(!m.parse(v2.data(), v2.size));
    TEST_ASSERT(!m.hasRecords());

    TEST_ASSERT(m.parse(good.data(), good.size));
    TEST_ASSERT(m.hasRecords());
    TEST_ASSERT(!m.parseInPlace(v2.data(), v2.size));
    TEST_ASSERT(!m.hasRecords());
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
}

/// Checks the records of `basicBlobs` after `parseInPlace`, and the counts of records and functions. The record
/// without locations is found, with an empty list.
void testOneBlob() {
    const auto blobs = basicBlobs();
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));
    assertHolds(m, expectedRecords(blobs));
    TEST_ASSERT(m.numRecords() == 4);
    TEST_ASSERT(m.numFunctions() == 2);
    TEST_ASSERT(locationsAt(m, 0x400010)->empty());
    TEST_ASSERT(locationsAt(m, 0x401008)->size() == 40);
}

/// Checks that a section parsed with a load base has its records at the return addresses plus that base, and none at
/// an address without it.
void testLoadBase() {
    const auto blobs = basicBlobs();
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parse(s.data(), s.size, 0x7f0000000000ull));
    assertHolds(m, expectedRecords(blobs, 0x7f0000000000ull));
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
}

/// Checks that the records of three blobs are found when 24 zero bytes follow, and that a blob is not read when 16
/// zero bytes, which are not a version 3 header, come before it.
void testSeveralBlobsAndTrailingPadding() {
    std::vector<Blob> blobs = basicBlobs();
    Blob second;
    second.fns = {Fn{0x500000, 16, 1}, Fn{0x500100, 16, 1}, Fn{0x500200, 16, 1}};
    second.recs = {Rec{9, 4, someLocs(2, 9), 0}, Rec{10, 4, someLocs(5, 10), 3}, Rec{11, 4, {}, 0}};
    Blob third;
    third.fns = {Fn{0x600000, 16, 1}};
    third.recs = {Rec{12, 0x40, someLocs(7, 12), 0}};
    blobs.push_back(second);
    blobs.push_back(third);

    SectionBuilder b;
    for (const Blob& blob : blobs)
        b.blob(blob);
    b.raw(24, 0);
    Section s = b.build();
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));
    assertHolds(m, expectedRecords(blobs));
    TEST_ASSERT(m.numFunctions() == 2 + 3 + 1);

    SectionBuilder b2;
    b2.blob(blobs[0]);
    b2.raw(16, 0);
    b2.blob(second);
    Section s2 = b2.build();
    StackMap m2;
    TEST_ASSERT(m2.parse(s2.data(), s2.size));
    assertHolds(m2, expectedRecords({blobs[0]}));
}

/// Checks that a function entry with no records, between two that have some, takes none of its neighbours'
/// records.
void testFunctionWithNoRecords() {
    Blob b;
    b.fns = {Fn{0x700000, 16, 1}, Fn{0x710000, 16, 0}, Fn{0x720000, 16, 2}};
    b.recs = {Rec{1, 0x10, someLocs(1, 1), 0}, Rec{2, 0x20, someLocs(2, 2), 0}, Rec{3, 0x30, someLocs(3, 3), 0}};
    Section s = sectionOf({b});
    StackMap m;
    TEST_ASSERT(m.parse(s.data(), s.size));
    assertHolds(m, expectedRecords({b}));
    TEST_ASSERT(locationsAt(m, 0x700010).has_value());
    TEST_ASSERT(locationsAt(m, 0x720020).has_value());
    TEST_ASSERT(locationsAt(m, 0x720030).has_value());
    TEST_ASSERT(!locationsAt(m, 0x710020).has_value());
}

/// Checks that the third record of a blob whose one function claims two is neither counted nor found.
void testExtraRecordsDropped() {
    Blob b;
    b.fns = {Fn{0x800000, 16, 2}};
    b.recs = {Rec{1, 0x10, someLocs(1, 1), 0}, Rec{2, 0x20, someLocs(2, 2), 0}, Rec{3, 0x30, someLocs(3, 3), 0}};
    Section s = sectionOf({b});
    StackMap m;
    TEST_ASSERT(m.parse(s.data(), s.size));
    assertHolds(m, expectedRecords({b}));
    TEST_ASSERT(m.numRecords() == 2);
    TEST_ASSERT(!locationsAt(m, 0x800030).has_value());
}

/// Checks that two records of a section at one return address count as one, and that the later one's locations are
/// found.
void testDuplicateReturnAddressLaterWins() {
    Blob b;
    b.fns = {Fn{0x900000, 16, 3}};
    b.recs = {Rec{1, 0x10, someLocs(1, 1), 0}, Rec{2, 0x20, someLocs(2, 2), 0}, Rec{3, 0x10, someLocs(6, 3), 0}};
    Section s = sectionOf({b});
    StackMap m;
    TEST_ASSERT(m.parse(s.data(), s.size));
    TEST_ASSERT(m.numRecords() == 2);
    TEST_ASSERT(sameLocations(*locationsAt(m, 0x900010), someLocs(6, 3)));
}

/// Checks that 4,500 records in three blobs are all found. The index is sized blob by blob, and must grow for the
/// second blob and again for the third, moving the records it already has.
void testGrowth() {
    const auto blobs = largeBlobs(3, 1500);
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));
    assertHolds(m, expectedRecords(blobs));
    TEST_ASSERT(m.numRecords() == 4500);
}

/// Checks that every record is found after the caller has overwritten and freed the bytes it gave to `parse`. No
/// query comes before that, so the index too is built from the copy.
void testParseCopies() {
    const auto blobs = basicBlobs();
    StackMap m;
    {
        Section s = sectionOf(blobs);
        TEST_ASSERT(m.parse(s.data(), s.size));
        std::memset(s.bytes(), 0xFF, s.size);
    }
    assertHolds(m, expectedRecords(blobs));
}

/// Checks that a record found after `parseInPlace` lies in the caller's bytes, and that its instruction offset and ID
/// are right. It then changes a location in those bytes, which `parseInPlace` tells its callers not to do, and checks
/// that the next query shows the change, so the map has kept no copy.
void testParseInPlaceBorrows() {
    const auto blobs = basicBlobs();
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));

    const StackMapRecordRef rec = m.findRecord(0x401030);
    TEST_ASSERT(static_cast<bool>(rec));
    TEST_ASSERT(rec.bytes() >= s.data() && rec.bytes() + 16 <= s.data() + s.size);
    TEST_ASSERT(rec.instructionOffset() == 0x30);
    TEST_ASSERT(rec.patchPointID() == 4);

    // The `offset` field of location 0: 16 bytes of record header, then 8 bytes into the location.
    const int32_t nv = rec.location(0).offset - 1000;
    std::memcpy(s.bytes() + (rec.bytes() - s.data()) + 16 + 8, &nv, 4);
    TEST_ASSERT(locationsAt(m, 0x401030)->at(0).offset == nv);
}

/// Checks one record of a map that copied its section, looked up after the caller's bytes are freed. It has 40
/// locations, and a loop over the locations of a temporary ref visits all 40, with the right offsets.
void testRefsOfACopyOutliveTheSource() {
    const auto blobs = basicBlobs();
    StackMap m;
    {
        Section s = sectionOf(blobs);
        TEST_ASSERT(m.parse(s.data(), s.size));
    }
    const StackMapRecordRef rec = m.findRecord(0x401008);
    TEST_ASSERT(rec.numLocations() == 40);
    int n = 0;
    for (const StackMapLocation loc : m.findRecord(0x401008).locations()) {
        TEST_ASSERT(loc.offset == someLocs(40, 2)[n].offset);
        ++n;
    }
    TEST_ASSERT(n == 40);
    TEST_ASSERT(!m.findRecord(0x401009));
}

/// Checks that `parse` after `parseInPlace` leaves only the new section's records.
void testReparseReplaces() {
    const auto a = basicBlobs();
    const auto b = largeBlobs(1, 10);
    Section sa = sectionOf(a);
    Section sb = sectionOf(b);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(sa.data(), sa.size));
    assertHolds(m, expectedRecords(a));
    TEST_ASSERT(m.parse(sb.data(), sb.size));
    assertHolds(m, expectedRecords(b));
    for (const auto& [ra, locs] : expectedRecords(a))
        TEST_ASSERT(!locationsAt(m, ra).has_value());
}

/// Checks that eight threads, released together to query a parsed map whose index is not yet built, each find every
/// record with its locations. It does this for 20 maps.
///
/// Only the results are checked. That the index is built once, and that there is no data race, is not.
void testConcurrentFirstLookup() {
    const auto blobs = largeBlobs(2, 1000);
    const auto want = expectedRecords(blobs);
    Section s = sectionOf(blobs);
    for (int round = 0; round < 20; ++round) {
        StackMap m;
        TEST_ASSERT(m.parseInPlace(s.data(), s.size));
        constexpr int kThreads = 8;
        std::latch start(kThreads);
        std::atomic<int> bad{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&] {
                start.arrive_and_wait();
                if (m.lookup().empty())
                    ++bad;
                for (const auto& [ra, locs] : want) {
                    auto got = locationsAt(m, ra);
                    if (!got || !sameLocations(*got, locs))
                        ++bad;
                }
            });
        }
        for (auto& t : threads)
            t.join();
        TEST_ASSERT(bad.load() == 0);
        TEST_ASSERT(m.numRecords() == want.size());
    }
}

/// Checks, for random sections read by `parseInPlace`, that the number of records is right, that each is found with
/// its locations, and that there is none 2 bytes after a record or at one random 64-bit address.
///
/// A section has 1 to 4 blobs. Each has 0 to 50 functions at distinct addresses, which claim 0 to 5 records each, 0
/// to 3 constants, and 0 to 200 records with 0 to 20 arbitrary locations and 0 to 3 live-outs. The number of records
/// does not follow from what the functions claim, so some may be left over. Instruction offsets are multiples of 4
/// below 256, so two records of a function can share an address.
void propertyRandomSections() {
    Testing::rcCheck("every record kept is found with its locations; absent addresses are not", []() {
        const int nBlobs = *rc::gen::inRange(1, 5);
        uint64_t nextFn = 0;
        std::vector<Blob> blobs;
        for (int bi = 0; bi < nBlobs; ++bi) {
            Blob b;
            const int nf = *rc::gen::inRange(0, 51);
            for (int f = 0; f < nf; ++f)
                b.fns.push_back(Fn{0x100000ull + 0x10000ull * nextFn++ + 16ull * *rc::gen::inRange(0, 64),
                                   static_cast<uint64_t>(*rc::gen::inRange(0, 512)),
                                   static_cast<uint64_t>(*rc::gen::inRange(0, 6))});
            const int nc = *rc::gen::inRange(0, 4);
            for (int c = 0; c < nc; ++c)
                b.constants.push_back(*rc::gen::arbitrary<uint64_t>());
            const int nr = *rc::gen::inRange(0, 201);
            for (int r = 0; r < nr; ++r) {
                Rec rec;
                rec.id = *rc::gen::arbitrary<uint64_t>();
                rec.instOffset = static_cast<uint32_t>(*rc::gen::inRange(0, 0x40)) * 4;
                const int nl = *rc::gen::inRange(0, 21);
                for (int l = 0; l < nl; ++l)
                    rec.locs.push_back(Loc{*rc::gen::arbitrary<uint8_t>(), *rc::gen::arbitrary<uint16_t>(),
                                           *rc::gen::arbitrary<uint16_t>(), *rc::gen::arbitrary<int32_t>()});
                rec.liveOuts = static_cast<uint16_t>(*rc::gen::inRange(0, 4));
                b.recs.push_back(rec);
            }
            blobs.push_back(b);
        }
        Section s = sectionOf(blobs);
        const auto want = expectedRecords(blobs);
        StackMap m;
        RC_ASSERT(m.parseInPlace(s.data(), s.size));
        RC_ASSERT(m.numRecords() == want.size());
        for (const auto& [ra, locs] : want) {
            auto got = locationsAt(m, ra);
            RC_ASSERT(got.has_value());
            RC_ASSERT(sameLocations(*got, locs));
            if (!want.count(ra + 2))
                RC_ASSERT(!locationsAt(m, ra + 2).has_value());
        }
        const uint64_t probe = *rc::gen::arbitrary<uint64_t>();
        if (!want.count(probe))
            RC_ASSERT(!locationsAt(m, probe).has_value());
    });
}


// =========================================================================================================
// Tests with several sections
// =========================================================================================================

/// Returns the two `Indirect` locations given to the record at return address `ra`. Two addresses have the same ones
/// only if they agree in their low 31 bits, so finding the record of a nearby address instead is noticed.
std::vector<Loc> locsFor(uint64_t ra) {
    return {Loc{3, 8, 6, static_cast<int32_t>(-static_cast<int64_t>(ra & 0xFFFFFF))},
            Loc{3, 8, 7, static_cast<int32_t>((ra >> 4) & 0x7FFFFFF)}};
}

/// Returns a blob with a function at each address of `fnAddrs`, in that order. Each function has `recsPerFn` records,
/// at 0x10, 0x20 and so on after its start, with the locations that `locsFor` gives.
Blob fnBlob(const std::vector<uint64_t>& fnAddrs, int recsPerFn) {
    Blob b;
    uint64_t id = 0;
    for (uint64_t a : fnAddrs) {
        b.fns.push_back(Fn{a, 16, static_cast<uint64_t>(recsPerFn)});
        for (int r = 0; r < recsPerFn; ++r) {
            const uint32_t off = 0x10u * static_cast<uint32_t>(r + 1);
            b.recs.push_back(Rec{id++, off, locsFor(a + off), 0});
        }
    }
    return b;
}

/// The address of the function in unit section 0 (see `unitSections`).
constexpr uint64_t kUnitBase = 0x7f0000000000ull;

/// Returns the `n` unit sections whose indexes begin at `firstIndex`.
///
/// Unit section `i` is one blob with one function, at `kUnitBase + i * 0x1000`, made by `fnBlob` with `recsPerFn`
/// records. Up to 255 records, the spans of different unit sections do not overlap.
std::vector<Section> unitSections(size_t n, size_t firstIndex, int recsPerFn) {
    std::vector<Section> out;
    out.reserve(n);
    for (size_t k = 0; k < n; ++k)
        out.push_back(sectionOf({fnBlob({kUnitBase + (firstIndex + k) * 0x1000}, recsPerFn)}));
    return out;
}

/// Returns the return address of record `r`, counted from 0, in unit section `index` (see `unitSections`).
uint64_t unitAddress(size_t index, int r = 0) { return kUnitBase + index * 0x1000 + 0x10 * (r + 1); }

/// Returns `ra` as `StackMap` writes an address in its messages about duplicates.
std::string hexOf(uint64_t ra) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(ra));
    return buf;
}

/// Adds `s` to `m` with load base 0, and returns its id. Throws, with the map's reason, if it is refused. The bytes
/// are borrowed by default, and `s` must then outlive the section's stay in the map.
StackMap::SectionId add(StackMap& m, const Section& s, StackMap::Ownership o = StackMap::Ownership::Borrow) {
    std::string err;
    const StackMap::SectionId id = m.addSection(s.data(), s.size, o, 0, &err);
    if (id == 0)
        TEST_FAIL("addSection failed: " + err);
    return id;
}

/// Returns whether `l` finds a record at `ra` with the locations `locsFor(ra)`.
bool foundIn(const StackMapLookup& l, uint64_t ra) {
    const StackMapRecordRef rec = l.find(ra);
    if (!rec)
        return false;
    std::vector<StackMapLocation> got;
    for (const StackMapLocation loc : rec.locations())
        got.push_back(loc);
    return sameLocations(got, locsFor(ra));
}

/// Returns whether a new lookup of `m` finds a record at `ra` with the locations `locsFor(ra)`.
bool foundIn(const StackMap& m, uint64_t ra) { return foundIn(m.lookup(), ra); }

/// Throws unless `m` finds every record of `blobs` with its locations. `blobs` are treated as the blobs of one
/// section, so a record that shares its address with a later one is not looked for.
void assertAllFound(const StackMap& m, const std::vector<Blob>& blobs) {
    for (const auto& [ra, locs] : expectedRecords(blobs)) {
        auto got = locationsAt(m, ra);
        TEST_ASSERT(got.has_value());
        TEST_ASSERT(sameLocations(*got, locs));
    }
}

/// Throws if `m` finds a record at the return address of any record of `blobs`.
void assertNoneFound(const StackMap& m, const std::vector<Blob>& blobs) {
    for (const auto& [ra, locs] : expectedRecords(blobs))
        TEST_ASSERT(!locationsAt(m, ra).has_value());
}

/// Runs `f` on a new thread and returns whether it was seen to finish within about `seconds`. An exception that `f`
/// throws is rethrown here.
///
/// On a timeout it returns false and leaves the thread running, so that a test that would hang can fail instead.
/// Whatever `f` refers to must then outlive that thread, or the thread uses it after its end.
bool finishesWithin(std::function<void()> f, int seconds) {
    struct Shared {
        std::atomic<bool> done{false};
        std::exception_ptr error;
        std::function<void()> f;
    };
    auto shared = std::make_shared<Shared>();
    shared->f = std::move(f);
    std::thread t([shared] {
        try {
            shared->f();
        } catch (...) {
            shared->error = std::current_exception();
        }
        shared->done.store(true, std::memory_order_release);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!shared->done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > deadline) {
            t.detach();
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    t.join();
    if (shared->error)
        std::rethrow_exception(shared->error);
    return true;
}

#if !defined(_WIN32)
/// Runs `f` in a forked child, appends what the child writes to stderr to `err`, and returns the child's status as
/// `waitpid` gives it, or -1 if no pipe could be made.
///
/// The child writes no core dump, and exits with status 0 if `f` returns. `f` must not throw, since the exception
/// would unwind into the test runner inside the child. A failed `fork` is not detected.
template <class F>
int runDeathChild(F f, std::string& err) {
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit rl{0, 0};
        setrlimit(RLIMIT_CORE, &rl);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        f();
        _exit(0);
    }
    close(fds[1]);
    char buf[4096];
    ssize_t r;
    while ((r = read(fds[0], buf, sizeof buf)) > 0)
        err.append(buf, static_cast<size_t>(r));
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

/// Returns whether `status`, from `runDeathChild`, says that SIGABRT killed the child.
bool diedOfAbort(int status) { return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT; }
/// Returns whether `status`, from `runDeathChild`, says that the child exited with status 0.
bool exitedZero(int status) { return WIFEXITED(status) && WEXITSTATUS(status) == 0; }
#endif

/// Returns the contents of four sections with two records in each function, all at different addresses.
///
/// A has functions at 0x1000 and 0x3000. B has one at 0x2000, inside A's span. C has them at 0x2800 and 0x5000, so
/// its span overlaps A's and ends after it. D has one at 0x9000, apart from the rest.
std::vector<Blob> interleavedBlobs() {
    return {fnBlob({0x1000, 0x3000}, 2), fnBlob({0x2000}, 2), fnBlob({0x2800, 0x5000}, 2), fnBlob({0x9000}, 2)};
}

/// Throws unless `m`, which holds sections of `blobs` from `interleavedBlobs`, finds every record of them and
/// finds nothing at twelve addresses that have none.
void assertInterleavedHold(const StackMap& m, const std::vector<Blob>& blobs) {
    assertAllFound(m, blobs);
    const StackMapLookup l = m.lookup();
    // Between records, in the gap between the spans of C and D, and just outside or far from every span.
    for (uint64_t ra : {0x1018ull, 0x1021ull, 0x2018ull, 0x2818ull, 0x3018ull, 0x4000ull, 0x5018ull, 0x6000ull,
                        0x9018ull, 0x100Full, 0x9021ull, 0x0ull})
        TEST_ASSERT(!l.find(ra));
}

/// Checks the records and the counts of a map after one add.
void testAddToEmpty() {
    const Blob b = fnBlob({0x10000, 0x10400}, 3);
    Section s = sectionOf({b});
    StackMap m;
    const StackMap::SectionId id = add(m, s);
    TEST_ASSERT(id != 0);
    TEST_ASSERT(m.numSections() == 1);
    assertHolds(m, expectedRecords({b}));
    TEST_ASSERT(m.numRecords() == 6);
    TEST_ASSERT(m.numFunctions() == 2);
}

/// Checks that three separate sections, added in neither ascending nor descending order of address, are found, and
/// that nothing is found between them, outside them, or just before and after each span.
void testAddOutOfOrder() {
    const std::vector<Blob> blobs = {fnBlob({0x30000}, 2), fnBlob({0x10000}, 2), fnBlob({0x20000}, 2)};
    std::vector<Section> secs;
    for (const Blob& b : blobs)
        secs.push_back(sectionOf({b}));
    StackMap m;
    for (const Section& s : secs)
        add(m, s);
    assertAllFound(m, blobs);
    const StackMapLookup l = m.lookup();
    for (uint64_t ra : {0x18000ull, 0x28000ull, 0x1000ull, 0x40000ull})
        TEST_ASSERT(!l.find(ra));
    for (uint64_t fn : {0x10000ull, 0x20000ull, 0x30000ull}) {
        TEST_ASSERT(!l.find(fn + 0x10 - 1));  // just below the span
        TEST_ASSERT(!l.find(fn + 0x21));      // just past the span
    }
}

/// Checks 16 and 256 separate sections: the number of sections, that every record is found, and that there is none 2
/// bytes after each. 256 is the most that the recent level holds, so none has moved to base.
void testManyDisjoint() {
    for (size_t n : {16u, 256u}) {
        std::vector<Blob> blobs;
        std::vector<Section> secs;
        for (size_t k = 0; k < n; ++k) {
            blobs.push_back(fnBlob({0x100000ull * (k + 1)}, 3));
            secs.push_back(sectionOf({blobs.back()}));
        }
        StackMap m;
        for (const Section& s : secs)
            add(m, s);
        TEST_ASSERT(m.numSections() == n);
        assertAllFound(m, blobs);
        const StackMapLookup l = m.lookup();
        for (const auto& [ra, locs] : expectedRecords(blobs))
            TEST_ASSERT(!l.find(ra + 2));
    }
}

/// Checks that the sections of `interleavedBlobs` are found as `assertInterleavedHold` requires, and that
/// `verifySections` accepts them.
void testInterleavedSpans() {
    const auto blobs = interleavedBlobs();
    std::vector<Section> secs;
    for (const Blob& b : blobs)
        secs.push_back(sectionOf({b}));
    StackMap m;
    for (const Section& s : secs)
        add(m, s);
    assertInterleavedHold(m, blobs);
    TEST_ASSERT(m.verifySections());
}

/// Repeats `testInterleavedSpans` for each of the 24 orders in which the four sections can be added.
void testInterleavedEveryOrder() {
    const auto blobs = interleavedBlobs();
    std::vector<Section> secs;
    for (const Blob& b : blobs)
        secs.push_back(sectionOf({b}));
    std::vector<int> order = {0, 1, 2, 3};
    int orders = 0;
    do {
        StackMap m;
        for (int i : order)
            add(m, secs[i]);
        assertInterleavedHold(m, blobs);
        TEST_ASSERT(m.verifySections());
        ++orders;
    } while (std::next_permutation(order.begin(), order.end()));
    TEST_ASSERT(orders == 24);
}

/// Checks that `verifySections` fails for two sections with a record at 0x1010, with a message that contains the
/// address and both ids, and that it succeeds once one of them is removed. The check of the first id proves nothing:
/// that id is 1, a digit that the address contains.
void testDuplicateReportedByVerify() {
    Section a = sectionOf({fnBlob({0x1000, 0x3000}, 2)});
    Section e = sectionOf({fnBlob({0x1000}, 1)});
    StackMap m;
    const auto ida = add(m, a);
    const auto ide = add(m, e);
    std::string err;
    TEST_ASSERT(!m.verifySections(&err));
    TEST_ASSERT(err.find("0x1010") != std::string::npos);
    TEST_ASSERT(err.find(std::to_string(ida)) != std::string::npos);
    TEST_ASSERT(err.find(std::to_string(ide)) != std::string::npos);
    TEST_ASSERT(m.removeSection(ide));
    TEST_ASSERT(m.verifySections());
}

#if !defined(_WIN32)
/// Checks that looking up an address with records in two sections aborts with a message that names the address, and
/// that looking up another address of the same map finds its record.
void testDuplicateMetByLookupAborts() {
    Section a = sectionOf({fnBlob({0x1000, 0x3000}, 2)});
    Section e = sectionOf({fnBlob({0x1000}, 1)});
    std::string err;
    const int st = runDeathChild([&] {
        StackMap m;
        m.addSection(a.data(), a.size, StackMap::Ownership::Borrow);
        m.addSection(e.data(), e.size, StackMap::Ownership::Borrow);
        (void)m.lookup().find(0x1010);
    }, err);
    TEST_ASSERT(diedOfAbort(st));
    TEST_ASSERT(err.find("[gc] FATAL: return address 0x1010") != std::string::npos);
    TEST_ASSERT(err.find("HEAP_100") != std::string::npos);

    std::string err2;
    const int st2 = runDeathChild([&] {
        StackMap m;
        m.addSection(a.data(), a.size, StackMap::Ownership::Borrow);
        m.addSection(e.data(), e.size, StackMap::Ownership::Borrow);
        _exit(m.lookup().find(0x3010) ? 0 : 3);
    }, err2);
    TEST_ASSERT(exitedZero(st2));
}
#endif

/// Checks that bytes the map already borrows are refused, whether they are to be borrowed again or copied, and that
/// the reason for the first refusal contains the id of their section.
///
/// The same contents at another address are accepted, which gives duplicates that `verifySections` reports. The
/// original bytes are accepted again, under a new id, after their section is removed.
void testSameBytesTwice() {
    const Blob b = fnBlob({0x40000}, 2);
    Section s = sectionOf({b});
    StackMap m;
    const auto id1 = add(m, s);
    std::string err;
    TEST_ASSERT(m.addSection(s.data(), s.size, StackMap::Ownership::Borrow, 0, &err) == 0);
    TEST_ASSERT(err.find(std::to_string(id1)) != std::string::npos);
    TEST_ASSERT(m.numSections() == 1);
    TEST_ASSERT(m.addSection(s.data(), s.size, StackMap::Ownership::Copy, 0, &err) == 0);
    Section copy = s;
    const auto id2 = add(m, copy);
    TEST_ASSERT(id2 != 0 && id2 != id1);
    TEST_ASSERT(!m.verifySections());
    TEST_ASSERT(m.removeSection(id1));
    const auto id3 = add(m, s);
    TEST_ASSERT(id3 != 0 && id3 != id1 && id3 != id2);
    TEST_ASSERT(m.numSections() == 2);
}

/// Checks that `addSection` refuses null bytes, 15 bytes, a version 2 header, and a function table that runs past the
/// end, each with a reason. For the last the reason must name the function table. The section already in the map
/// stays.
void testMalformedRejected() {
    Section good = sectionOf({fnBlob({0x50000}, 2)});
    Section v2 = good;
    v2.bytes()[0] = 2;
    Section bigTable = SectionBuilder().raw(64).build();
    bigTable.bytes()[0] = 3;
    const uint32_t nf = 1000;
    std::memcpy(bigTable.bytes() + 4, &nf, 4);
    StackMap m;
    add(m, good);
    const size_t before = m.numSections();
    std::string err;
    TEST_ASSERT(m.addSection(nullptr, 64, StackMap::Ownership::Copy, 0, &err) == 0 && !err.empty());
    err.clear();
    TEST_ASSERT(m.addSection(good.data(), 15, StackMap::Ownership::Copy, 0, &err) == 0 && !err.empty());
    err.clear();
    TEST_ASSERT(m.addSection(v2.data(), v2.size, StackMap::Ownership::Copy, 0, &err) == 0 && !err.empty());
    err.clear();
    TEST_ASSERT(m.addSection(bigTable.data(), bigTable.size, StackMap::Ownership::Copy, 0, &err) == 0);
    TEST_ASSERT(err.find("function table") != std::string::npos);
    TEST_ASSERT(m.numSections() == before);
    assertAllFound(m, {fnBlob({0x50000}, 2)});
}

/// Returns where the first record's instruction offset lies, in bytes from the start of a section whose first blob
/// has `nf` functions and no constants.
size_t firstInstOffsetAt(size_t nf) { return 16 + 24 * nf + 8; }

/// Sets the instruction offset of the first record of `s`, whose first blob must have `nf` functions, no constants
/// and a record.
void setFirstInstOffset(Section& s, size_t nf, uint32_t v) { std::memcpy(s.bytes() + firstInstOffsetAt(nf), &v, 4); }

/// Checks when a section is indexed, by moving its first record in the borrowed bytes. Moved before the first query,
/// the record of a parsed section is found at the new address only. Moved after `addSection`, the record of an added
/// section is found at the old address only.
///
/// Changing bytes that a map borrows is against its rules. Here it is what makes the time of indexing visible.
void testParseLazyAddEager() {
    Section p = sectionOf({fnBlob({0x60000}, 2)});
    StackMap m;
    TEST_ASSERT(m.parseInPlace(p.data(), p.size));
    setFirstInstOffset(p, 1, 0x18);
    TEST_ASSERT(m.findRecord(0x60018));
    TEST_ASSERT(!m.findRecord(0x60010));

    Section s = sectionOf({fnBlob({0x70000}, 2)});
    add(m, s);
    setFirstInstOffset(s, 1, 0x18);
    TEST_ASSERT(m.findRecord(0x70010));
    TEST_ASSERT(!m.findRecord(0x70018));
    TEST_ASSERT(m.findRecord(0x60018));
}

/// Checks that later adds do not index an earlier section again. The first record of one section is moved in the
/// borrowed bytes after its add. Then 300 more sections are added, which moves that section from the recent level to
/// base, and the record is still found at its old address only. The records of the other 300 are found too.
void testEachSectionIndexedOnce() {
    Section s1 = sectionOf({fnBlob({kUnitBase - 0x10000}, 2)});
    StackMap m;
    add(m, s1);
    setFirstInstOffset(s1, 1, 0x18);
    const auto more = unitSections(300, 0, 2);
    for (const Section& s : more)
        add(m, s);
    const StackMapLookup l = m.lookup();
    for (size_t k = 0; k < 300; ++k)
        for (int r = 0; r < 2; ++r)
            TEST_ASSERT(foundIn(l, unitAddress(k, r)));
    TEST_ASSERT(l.find(kUnitBase - 0x10000 + 0x10));
    TEST_ASSERT(!l.find(kUnitBase - 0x10000 + 0x18));
}

/// Checks that a lookup taken before an add finds the first section's records and none of the added one's, and that a
/// lookup taken afterwards finds records of both.
void testOlderLookupKeepsSnapshot() {
    Section s1 = sectionOf({fnBlob({0x80000}, 2)});
    Section s2 = sectionOf({fnBlob({0x90000}, 2)});
    StackMap m;
    add(m, s1);
    const StackMapLookup l1 = m.lookup();
    add(m, s2);
    TEST_ASSERT(foundIn(l1, 0x80010) && foundIn(l1, 0x80020));
    TEST_ASSERT(!l1.find(0x90010) && !l1.find(0x90020));
    const StackMapLookup l2 = m.lookup();
    TEST_ASSERT(foundIn(l2, 0x80010) && foundIn(l2, 0x90020));
}

/// Checks that a removed section's records are no longer found and those of the other two are. An id already removed,
/// 0 and an id never given are not removed. The same bytes can be added again, under a higher id.
void testRemoveSection() {
    const std::vector<Blob> blobs = {fnBlob({0xA0000}, 2), fnBlob({0xB0000}, 2), fnBlob({0xC0000}, 2)};
    std::vector<Section> secs;
    for (const Blob& b : blobs)
        secs.push_back(sectionOf({b}));
    StackMap m;
    std::vector<StackMap::SectionId> ids;
    for (const Section& s : secs)
        ids.push_back(add(m, s));
    TEST_ASSERT(m.removeSection(ids[1]));
    assertNoneFound(m, {blobs[1]});
    assertAllFound(m, {blobs[0], blobs[2]});
    TEST_ASSERT(!m.removeSection(ids[1]));
    TEST_ASSERT(!m.removeSection(0));
    TEST_ASSERT(!m.removeSection(ids[2] + 1000));
    TEST_ASSERT(m.numSections() == 2);
    const auto id4 = add(m, secs[1]);
    TEST_ASSERT(id4 > ids[2]);
    assertAllFound(m, blobs);
}

/// Checks that `removeSection` does not return while another thread holds a lookup that sees the section, and does
/// return within 5 seconds after that lookup is destroyed.
///
/// The first part depends on timing. It looks 100 ms after starting the thread that removes, and also passes if
/// that thread has not yet called `removeSection`.
void testRemoveWaitsForLookups() {
    Section s1 = sectionOf({fnBlob({0xD0000}, 2)});
    StackMap m;
    const auto id = add(m, s1);
    std::atomic<bool> holding{false}, release{false}, done{false};
    std::thread h([&] {
        StackMapLookup l = m.lookup();
        holding.store(true);
        while (!release.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    while (!holding.load())
        std::this_thread::yield();
    std::atomic<int> result{-1};
    std::thread helper([&] {
        result.store(finishesWithin([&] {
            if (m.removeSection(id))
                done.store(true);
        }, 5) ? 1 : 0);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const bool waited = !done.load();
    release.store(true);
    h.join();
    helper.join();
    TEST_ASSERT(waited);
    TEST_ASSERT(result.load() == 1);
    TEST_ASSERT(done.load());
    TEST_ASSERT(m.numSections() == 0);
}

/// Checks that `removeSection` returns within 5 seconds while another thread holds a lookup taken before the section
/// was added. That lookup finds the older section and not the removed one.
void testRemoveDoesNotWaitForOthers() {
    Section s1 = sectionOf({fnBlob({0xE0000}, 2)});
    Section s2 = sectionOf({fnBlob({0xF0000}, 2)});
    StackMap m;
    add(m, s1);
    std::atomic<bool> holding{false}, release{false};
    std::atomic<bool> sawOnlyS1{false};
    std::thread h([&] {
        StackMapLookup l = m.lookup();
        holding.store(true);
        while (!release.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        sawOnlyS1.store(foundIn(l, 0xE0010) && !l.find(0xF0010));
    });
    while (!holding.load())
        std::this_thread::yield();
    const auto id2 = add(m, s2);
    bool removed = false;
    const bool finished = finishesWithin([&] { removed = m.removeSection(id2); }, 5);
    release.store(true);
    h.join();
    TEST_ASSERT(finished);
    TEST_ASSERT(removed);
    TEST_ASSERT(sawOnlyS1.load());
}

#if !defined(_WIN32)
/// Checks that `removeSection` aborts, with a message about the lookup, on a thread that holds one, and succeeds once
/// the thread has destroyed it.
void testRemoveWhileHoldingAborts() {
    Section s1 = sectionOf({fnBlob({0x110000}, 2)});
    std::string err;
    const int st = runDeathChild([&] {
        StackMap m;
        const auto id = m.addSection(s1.data(), s1.size, StackMap::Ownership::Borrow);
        StackMapLookup l = m.lookup();
        (void)m.removeSection(id);
    }, err);
    TEST_ASSERT(diedOfAbort(st));
    TEST_ASSERT(err.find("holds a StackMapLookup") != std::string::npos);

    std::string err2;
    const int st2 = runDeathChild([&] {
        StackMap m;
        const auto id = m.addSection(s1.data(), s1.size, StackMap::Ownership::Borrow);
        {
            StackMapLookup l = m.lookup();
        }
        _exit(m.removeSection(id) ? 0 : 3);
    }, err2);
    TEST_ASSERT(exitedZero(st2));
}
#endif

#if defined(__linux__)
/// Sets this process's address-space limit to its present size plus 1 GiB, or to the hard limit if that is lower,
/// and returns whether it could.
///
/// The table for a header that claims 2^28 records takes 8 GiB, so allocating it then fails even on a host that
/// lets processes reserve more memory than it has.
bool limitAddressSpace() {
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f)
        return false;
    unsigned long long pages = 0;
    const int n = std::fscanf(f, "%llu", &pages);
    std::fclose(f);
    struct rlimit cur{};
    if (n != 1 || getrlimit(RLIMIT_AS, &cur) != 0)
        return false;
    rlim_t want = static_cast<rlim_t>(pages * static_cast<unsigned long long>(sysconf(_SC_PAGESIZE)) + (1ull << 30));
    if (cur.rlim_max != RLIM_INFINITY && want > cur.rlim_max)
        want = cur.rlim_max;
    struct rlimit rl{want, cur.rlim_max};
    return setrlimit(RLIMIT_AS, &rl) == 0;
}

/// Sets the number of records that the first blob's header claims, at byte 12.
void setRecordCount(Section& s, uint32_t n) { std::memcpy(s.bytes() + 12, &n, 4); }

/// Checks that an add that runs out of memory while indexing returns 0 with a reason that says so, and adds no
/// section. Once the header is repaired the section can be added, the second of its two records is found, and it can
/// be removed within 5 seconds, so the failed add has left nothing that a removal waits for.
///
/// The failure comes from a header that claims 2^28 records, under a lowered address-space limit. It runs in a child
/// process, so the test runner keeps its own limit. A parsed section is not tested this way, because
/// `StackMap::lookup` may crash instead of throwing when indexing runs out of memory in a process that mixes C++
/// unwinders.
void testFailedIndexBuild() {
    std::string err;
    const int st = runDeathChild([] {
        if (!limitAddressSpace())
            _exit(10);
        StackMap m2;
        Section s = sectionOf({fnBlob({0x130000}, 2)});
        setRecordCount(s, 1u << 28);
        std::string why;
        if (m2.addSection(s.data(), s.size, StackMap::Ownership::Borrow, 0, &why) != 0)
            _exit(14);
        if (why.find("out of memory") == std::string::npos)
            _exit(15);
        if (m2.numSections() != 0)
            _exit(16);
        setRecordCount(s, 2);
        const auto id = m2.addSection(s.data(), s.size, StackMap::Ownership::Borrow);
        if (id == 0 || !foundIn(m2, 0x130020))
            _exit(17);
        bool removed = false;
        if (!finishesWithin([&] { removed = m2.removeSection(id); }, 5) || !removed)
            _exit(18);
        _exit(0);
    }, err);
    if (!exitedZero(st))
        TEST_FAIL("child failed with status " + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st)) +
                  ": " + err);
}
#endif

/// Checks that an added copy is still read after the caller's bytes are overwritten and freed, and that a record of a
/// borrowed section lies in the caller's bytes.
void testCopyAndBorrow() {
    StackMap m;
    const Blob bc = fnBlob({0x140000}, 2);
    {
        Section s = sectionOf({bc});
        add(m, s, StackMap::Ownership::Copy);
        std::memset(s.bytes(), 0xFF, s.size);
    }
    assertAllFound(m, {bc});
    Section b = sectionOf({fnBlob({0x150000}, 2)});
    add(m, b, StackMap::Ownership::Borrow);
    const StackMapRecordRef rec = m.findRecord(0x150020);
    TEST_ASSERT(static_cast<bool>(rec));
    TEST_ASSERT(rec.bytes() >= b.data() && rec.bytes() + 16 <= b.data() + b.size);
    const StackMapRecordRef copied = m.findRecord(0x140010);
    TEST_ASSERT(copied.numLocations() == 2);
}

/// Checks that a parse removes the sections added before it, so that only the parsed one's records are found and the
/// old ids can no longer be removed. The same bytes can be added again, beside the parsed section.
void testParseReplacesAdded() {
    const Blob b1 = fnBlob({0x160000}, 2), b2 = fnBlob({0x170000}, 2), bx = largeBlobs(1, 10)[0];
    Section s1 = sectionOf({b1}), s2 = sectionOf({b2}), x = sectionOf({bx});
    StackMap m;
    const auto id1 = add(m, s1);
    const auto id2 = add(m, s2);
    TEST_ASSERT(m.parse(x.data(), x.size));
    assertHolds(m, expectedRecords({bx}));
    TEST_ASSERT(!m.removeSection(id1) && !m.removeSection(id2));
    TEST_ASSERT(m.numSections() == 1);
    add(m, s1);
    add(m, s2);
    TEST_ASSERT(m.numSections() == 3);
    assertAllFound(m, {b1, b2, bx});
}

/// Checks that sections can be added after `parseInPlace`, one of them inside the span of the parsed section, and
/// that the records of all three are found.
void testParseInPlaceThenAdd() {
    const Blob a = fnBlob({0x200000, 0x204000}, 2);
    const Blob b = fnBlob({0x300000}, 2);
    const Blob c = fnBlob({0x202000}, 2);  // inside the span of `a`
    Section sa = sectionOf({a}), sb = sectionOf({b}), sc = sectionOf({c});
    StackMap m;
    TEST_ASSERT(m.parseInPlace(sa.data(), sa.size));
    add(m, sb);
    assertAllFound(m, {a, b});
    add(m, sc);
    assertAllFound(m, {a, b, c});
    TEST_ASSERT(m.verifySections());
    TEST_ASSERT(m.numSections() == 3);
    TEST_ASSERT(!m.findRecord(0x202018));
}

/// Checks that lookups stay right while one section is added and removed 200 times beside 32 that stay.
///
/// Four threads take lookups in a loop. Each lookup must find all records of the 32 sections, and either all
/// three records of the changing section or none. In each round the writer waits up to 5 seconds for some reader to
/// find the section before it removes it. If none has by then, the test fails at the end.
void testChurnWhileLookingUp() {
    constexpr int kReaders = 4;
    constexpr int kRounds = 200;
    const auto stable = unitSections(32, 0, 3);
    Section churn = sectionOf({fnBlob({unitAddress(16) + 0x800 - 0x10}, 3)});  // between two stable sections
    const uint64_t churnFn = unitAddress(16) + 0x800 - 0x10;
    StackMap m;
    for (const Section& s : stable)
        add(m, s);
    std::atomic<bool> writerDone{false};
    std::atomic<uint64_t> gen{0};       // the last round whose churn section was added (0: none yet)
    std::atomic<uint64_t> seen{0};      // the highest round in which a reader found the churn section
    std::atomic<int> mismatches{0}, timeouts{0}, overlapped{0};
    const bool finished = finishesWithin([&] {
        std::vector<std::thread> readers;
        for (int t = 0; t < kReaders; ++t) {
            readers.emplace_back([&] {
                while (!writerDone.load(std::memory_order_acquire)) {
                    const uint64_t g = gen.load(std::memory_order_acquire);
                    const StackMapLookup l = m.lookup();
                    for (size_t k = 0; k < stable.size(); ++k)
                        for (int r = 0; r < 3; ++r)
                            if (!foundIn(l, unitAddress(k, r)))
                                ++mismatches;
                    int hits = 0;
                    for (int r = 0; r < 3; ++r) {
                        const uint64_t ra = churnFn + 0x10 * (r + 1);
                        if (l.find(ra)) {
                            ++hits;
                            if (!foundIn(l, ra))
                                ++mismatches;
                        }
                    }
                    if (hits != 0 && hits != 3)
                        ++mismatches;
                    if (hits == 3) {
                        uint64_t prev = seen.load();
                        while (prev < g && !seen.compare_exchange_weak(prev, g)) {
                        }
                    }
                }
            });
        }
        for (uint64_t round = 1; round <= kRounds; ++round) {
            std::string err;
            const auto id = m.addSection(churn.data(), churn.size, StackMap::Ownership::Borrow, 0, &err);
            if (id == 0) {
                ++mismatches;
                break;
            }
            gen.store(round, std::memory_order_release);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (seen.load() < round && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            if (seen.load() >= round)
                ++overlapped;
            else
                ++timeouts;
            if (!m.removeSection(id))
                ++mismatches;
        }
        writerDone.store(true, std::memory_order_release);
        for (auto& t : readers)
            t.join();
    }, 60);
    TEST_ASSERT(finished);
    TEST_ASSERT(mismatches.load() == 0);
    TEST_ASSERT(timeouts.load() == 0);
    TEST_ASSERT(overlapped.load() == kRounds);
    TEST_ASSERT(m.numSections() == stable.size());
}

/// Checks that a section with two functions and no records is accepted and counted, while a lookup of the map is
/// empty. Another section's records are found beside it and after it is removed.
void testSectionWithoutRecords() {
    Blob none;
    none.fns = {Fn{0x400000, 16, 0}, Fn{0x401000, 16, 0}};
    Section sn = sectionOf({none});
    const Blob other = fnBlob({0x500000}, 2);
    Section so = sectionOf({other});
    StackMap m;
    const auto idn = add(m, sn);
    TEST_ASSERT(m.lookup().empty());
    TEST_ASSERT(m.numSections() == 1);
    TEST_ASSERT(m.numFunctions() == 2);
    add(m, so);
    assertAllFound(m, {other});
    TEST_ASSERT(m.removeSection(idn));
    TEST_ASSERT(m.numSections() == 1);
    assertAllFound(m, {other});
}

/// Checks that 20,000 sections added from eight threads are all counted, free of duplicates and found, with nothing
/// found at an address between each and the next, and that one call removes them all. It fails if this takes over 60
/// seconds.
void testScaleAddFromEightThreads() {
    constexpr size_t kN = 20000;
    constexpr int kThreads = 8;
    const auto secs = unitSections(kN, 0, 3);
    StackMap m;
    std::vector<std::vector<StackMap::SectionId>> ids(kThreads);
    std::atomic<int> failed{0};
    bool ok = true;
    const bool finished = finishesWithin([&] {
        std::latch start(kThreads);
        std::vector<std::thread> ts;
        for (int t = 0; t < kThreads; ++t) {
            ts.emplace_back([&, t] {
                start.arrive_and_wait();
                for (size_t k = static_cast<size_t>(t); k < kN; k += kThreads) {
                    const auto id = m.addSection(secs[k].data(), secs[k].size, StackMap::Ownership::Borrow);
                    if (id == 0)
                        ++failed;
                    ids[t].push_back(id);
                }
            });
        }
        for (auto& t : ts)
            t.join();
        if (m.numSections() != kN || m.numRecords() != 3 * kN || !m.verifySections())
            ok = false;
        {
            const StackMapLookup l = m.lookup();
            for (size_t k = 0; k < kN && ok; ++k) {
                for (int r = 0; r < 3; ++r)
                    if (!foundIn(l, unitAddress(k, r)))
                        ok = false;
                if (l.find(unitAddress(k) + 0x800))
                    ok = false;
            }
        }
        std::vector<StackMap::SectionId> all;
        for (const auto& v : ids)
            all.insert(all.end(), v.begin(), v.end());
        if (m.removeSections(all.data(), all.size()) != kN || m.numSections() != 0)
            ok = false;
    }, 60);
    TEST_ASSERT(finished);
    TEST_ASSERT(failed.load() == 0);
    TEST_ASSERT(ok);
}

/// Checks that a lookup finds every section whose add had returned before the lookup was taken, while four threads
/// add 5,000 sections each. Two readers check this in passes, each with one lookup, for the first record of each
/// section.
///
/// To make the passes overlap the adds, an adder stops after every 400 adds until each reader has finished two more
/// passes, so at least one of them began after the stop. The test fails if that takes 10 seconds, or if a reader made
/// fewer than 12 passes before the adds ended.
void testAddsWhileWalksRun() {
    constexpr int kAdders = 4;
    constexpr int kReaders = 2;
    constexpr size_t kPerAdder = 5000;
    constexpr size_t kPace = 400;
    std::vector<std::vector<Section>> secs;
    for (int a = 0; a < kAdders; ++a)
        secs.push_back(unitSections(kPerAdder, static_cast<size_t>(a) * kPerAdder, 2));
    StackMap m;
    std::vector<std::vector<uint64_t>> published(kAdders, std::vector<uint64_t>(kPerAdder));
    std::vector<std::atomic<size_t>> counts(kAdders);
    std::vector<std::atomic<uint64_t>> passes(kReaders);
    for (auto& c : counts)
        c.store(0);
    for (auto& p : passes)
        p.store(0);
    std::atomic<int> addersLeft{kAdders};
    std::atomic<int> misses{0}, failures{0}, stalls{0};
    std::vector<uint64_t> passesDuringAdds(kReaders, 0);
    const bool finished = finishesWithin([&] {
        std::vector<std::thread> readers;
        for (int t = 0; t < kReaders; ++t) {
            readers.emplace_back([&, t] {
                while (addersLeft.load(std::memory_order_acquire) > 0) {
                    // The counts are read before the lookup is taken, so it must see every section counted.
                    size_t n[kAdders];
                    for (int a = 0; a < kAdders; ++a)
                        n[a] = counts[a].load(std::memory_order_acquire);
                    const StackMapLookup l = m.lookup();
                    for (int a = 0; a < kAdders; ++a) {
                        for (size_t i = 0; i < n[a]; ++i)
                            if (!foundIn(l, published[a][i]))
                                ++misses;
                    }
                    passes[t].fetch_add(1, std::memory_order_release);
                }
            });
        }
        std::vector<std::thread> adders;
        for (int a = 0; a < kAdders; ++a) {
            adders.emplace_back([&, a] {
                for (size_t i = 0; i < kPerAdder; ++i) {
                    const Section& s = secs[a][i];
                    if (m.addSection(s.data(), s.size, StackMap::Ownership::Borrow) == 0)
                        ++failures;
                    published[a][i] = unitAddress(static_cast<size_t>(a) * kPerAdder + i);
                    counts[a].store(i + 1, std::memory_order_release);
                    if ((i + 1) % kPace == 0) {
                        std::vector<uint64_t> from(kReaders);
                        for (int t = 0; t < kReaders; ++t)
                            from[t] = passes[t].load();
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        for (int t = 0; t < kReaders; ++t)
                            while (passes[t].load() <= from[t] + 1 && std::chrono::steady_clock::now() < deadline)
                                std::this_thread::yield();
                        if (std::chrono::steady_clock::now() >= deadline)
                            ++stalls;
                    }
                }
            });
        }
        for (auto& t : adders)
            t.join();
        for (int t = 0; t < kReaders; ++t)
            passesDuringAdds[t] = passes[t].load();
        addersLeft.store(0, std::memory_order_release);
        for (auto& t : readers)
            t.join();
    }, 60);
    TEST_ASSERT(finished);
    TEST_ASSERT(failures.load() == 0);
    TEST_ASSERT(misses.load() == 0);
    TEST_ASSERT(stalls.load() == 0);
    for (int t = 0; t < kReaders; ++t)
        TEST_ASSERT(passesDuringAdds[t] >= 12);
    TEST_ASSERT(m.numSections() == kAdders * kPerAdder);
}

/// Checks that one `removeSections` call removes ten sections from base and ten from the recent level, and returns 20
/// although the request also holds an unknown id and repeats one of the 20. The other 280 are still found, as is one
/// added afterwards.
void testRemoveSectionsBothLevels() {
    const auto secs = unitSections(301, 0, 2);
    StackMap m;
    std::vector<StackMap::SectionId> ids;
    for (size_t k = 0; k < 300; ++k)
        ids.push_back(add(m, secs[k]));
    // The 257th add moved all the sections so far to base, so the last 43 are in the recent level.
    std::vector<StackMap::SectionId> gone;
    for (size_t k = 0; k < 10; ++k)
        gone.push_back(ids[k]);
    for (size_t k = 290; k < 300; ++k)
        gone.push_back(ids[k]);
    std::vector<StackMap::SectionId> request = gone;
    request.push_back(ids.back() + 1000);  // never given
    request.push_back(ids[3]);             // given twice
    TEST_ASSERT(m.removeSections(request.data(), request.size()) == 20);
    TEST_ASSERT(m.numSections() == 280);
    const StackMapLookup l = m.lookup();
    for (size_t k = 0; k < 300; ++k) {
        const bool removed = k < 10 || k >= 290;
        for (int r = 0; r < 2; ++r)
            TEST_ASSERT(removed ? !l.find(unitAddress(k, r)) : foundIn(l, unitAddress(k, r)));
    }
    add(m, secs[300]);
    TEST_ASSERT(foundIn(m, unitAddress(300)));
    TEST_ASSERT(foundIn(m, unitAddress(100)));
    TEST_ASSERT(m.numSections() == 281);
}

/// Checks that lookups of a map with 5,000 sections or more take at most 100 times as long as those of a small map.
/// The average is compared with a map of one section, and the first lookup after an add with one that grows from 2 to
/// 21 sections. The bound is meant to fail if a lookup starts to do work for each section. It is never below 5
/// microseconds, so a lookup that takes less than that passes, whatever work it does.
///
/// It measures time. To keep a busy machine or a sanitizer from failing it, both maps are measured in the same way,
/// each figure is the least of 20 samples, and times below 50 ns on the small map count as 50 ns.
void testAddFormLookupBuildsNothing() {
    const auto secs = unitSections(5021, 0, 2);
    StackMap big;
    for (size_t k = 0; k < 5000; ++k)
        add(big, secs[k]);
    StackMap small;
    add(small, secs[5020]);
    using Clock = std::chrono::steady_clock;
    auto ns = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::nano>(b - a).count();
    };
    // The least mean time of a lookup over 20 batches of 500.
    auto meanLookupNs = [&](const StackMap& m) {
        double best = 1e18;
        size_t nonEmpty = 0;
        for (int b = 0; b < 20; ++b) {
            const auto t0 = Clock::now();
            for (int i = 0; i < 500; ++i)
                nonEmpty += !m.lookup().empty();
            best = std::min(best, ns(t0, Clock::now()) / 500);
        }
        TEST_ASSERT(nonEmpty == 20 * 500);
        return best;
    };
    // The least time of the first lookup after an add, over the adds of secs[5000, 5020).
    auto firstAfterAddNs = [&](StackMap& m) {
        double best = 1e18;
        for (size_t k = 5000; k < 5020; ++k) {
            add(m, secs[k]);
            const auto t0 = Clock::now();
            const StackMapLookup l = m.lookup();
            best = std::min(best, ns(t0, Clock::now()));
            TEST_ASSERT(!l.empty());
            TEST_ASSERT(foundIn(l, unitAddress(k)));
        }
        return best;
    };
    const double bigMean = meanLookupNs(big), smallMean = meanLookupNs(small);
    const double bigFirst = firstAfterAddNs(big), smallFirst = firstAfterAddNs(small);
    TEST_ASSERT(big.numSections() == 5020 && small.numSections() == 21);
    if (bigMean > 100 * std::max(smallMean, 50.0) || bigFirst > 100 * std::max(smallFirst, 50.0))
        TEST_FAIL("lookup() cost grows with the section count: mean " + std::to_string(bigMean) + " ns vs " +
                  std::to_string(smallMean) + " ns, first after an add " + std::to_string(bigFirst) + " ns vs " +
                  std::to_string(smallFirst) + " ns");
}

/// Checks that bytes a map borrows through `parseInPlace` cannot be added too, borrowed or copied, since their
/// records would then be in two sections. After the parsed section is removed they can be added. The test relies on
/// the first section of a map having the id 1.
void testParseInPlaceThenSameBytesRefused() {
    const Blob a = fnBlob({0x400000}, 2);
    Section sa = sectionOf({a});
    StackMap m;
    TEST_ASSERT(m.parseInPlace(sa.data(), sa.size));
    std::string err;
    TEST_ASSERT(m.addSection(sa.data(), sa.size, StackMap::Ownership::Borrow, 0, &err) == 0);
    TEST_ASSERT(err.find("already stack map section 1") != std::string::npos);
    err.clear();
    TEST_ASSERT(m.addSection(sa.data(), sa.size, StackMap::Ownership::Copy, 0, &err) == 0);
    TEST_ASSERT(err.find("already stack map section 1") != std::string::npos);
    TEST_ASSERT(m.numSections() == 1);
    TEST_ASSERT(m.verifySections());
    assertAllFound(m, {a});
    TEST_ASSERT(m.removeSection(1));
    const auto id = add(m, sa);
    TEST_ASSERT(id > 1);
    assertAllFound(m, {a});
}

/// Checks that an add at the address of a borrowed section is refused when its size is smaller, and that afterwards
/// one of the full size is still refused. Once the section is removed, its bytes can be added again.
void testSameAddressOtherSizeRefused() {
    const Blob b = fnBlob({0x410000}, 2);
    SectionBuilder sb;
    sb.blob(b);
    const size_t blobSize = sectionOf({b}).size;
    sb.raw(16, 0);  // padding, without which the bytes are a valid section too
    Section s = sb.build();
    StackMap m;
    const auto id1 = add(m, s);
    std::string err;
    TEST_ASSERT(m.addSection(s.data(), blobSize, StackMap::Ownership::Borrow, 0, &err) == 0);
    TEST_ASSERT(err.find("already stack map section " + std::to_string(id1)) != std::string::npos);
    TEST_ASSERT(m.numSections() == 1);
    err.clear();
    TEST_ASSERT(m.addSection(s.data(), s.size, StackMap::Ownership::Borrow, 0, &err) == 0);
    TEST_ASSERT(err.find("already stack map section " + std::to_string(id1)) != std::string::npos);
    TEST_ASSERT(m.numSections() == 1);
    TEST_ASSERT(m.verifySections());
    TEST_ASSERT(m.removeSection(id1));
    TEST_ASSERT(add(m, s) > id1);
}

/// Checks that a lookup that was moved from finds nothing, and the one moved to finds the records, for a map with one
/// section and then with two, which `StackMapLookup::find` searches differently. The removal at the end would abort
/// if the moves had left this thread counted as holding a lookup.
void testMovedFromLookupFindsNothing() {
    Section s1 = sectionOf({fnBlob({0x420000}, 2)});
    Section s2 = sectionOf({fnBlob({0x430000}, 2)});
    StackMap m;
    const auto id1 = add(m, s1);
    for (int form = 0; form < 2; ++form) {
        if (form == 1)
            add(m, s2);
        StackMapLookup a = m.lookup();
        TEST_ASSERT(foundIn(a, 0x420010));
        StackMapLookup b(std::move(a));
        TEST_ASSERT(a.empty());
        TEST_ASSERT(!a.find(0x420010) && !a.find(0x420020));
        TEST_ASSERT(foundIn(b, 0x420010));
        {
            StackMapLookup c(std::move(b));
            TEST_ASSERT(foundIn(c, 0x420020));
        }
        TEST_ASSERT(!b.find(0x420010));
        TEST_ASSERT(!a.find(0x420010));
    }
    TEST_ASSERT(m.removeSection(id1));
    TEST_ASSERT(!m.findRecord(0x420010) && foundIn(m, 0x430010));
}

#if !defined(_WIN32)
/// Checks that a thread that holds a lookup can add a section while another thread's removal waits for that lookup. A
/// removal that kept the map's lock while waiting would deadlock here, and SIGALRM would end the child after 20
/// seconds. Also checks that the held lookup keeps the removed section and does not see the new one.
///
/// It depends on timing. The add comes 100 ms after the removing thread announces its call, and if that thread has
/// not yet begun to wait by then, the test passes without the overlap.
void testHolderAddsWhileRemovalWaits() {
    Section s1 = sectionOf({fnBlob({0x440000}, 2)});
    Section s2 = sectionOf({fnBlob({0x450000}, 2)});
    std::string err;
    const int st = runDeathChild([&] {
        alarm(20);
        StackMap m;
        const auto id1 = m.addSection(s1.data(), s1.size, StackMap::Ownership::Borrow);
        std::atomic<bool> holding{false}, removing{false}, removed{false};
        std::atomic<int> code{0};
        std::thread holder([&] {
            StackMapLookup l = m.lookup();
            holding.store(true);
            while (!removing.load())
                std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));  // time for the removal to begin to wait
            if (m.addSection(s2.data(), s2.size, StackMap::Ownership::Borrow) == 0)
                code.store(3);
            else if (removed.load())
                code.store(4);  // the removal did not wait for l
            else if (!foundIn(l, 0x440010) || l.find(0x450010) || !foundIn(m, 0x450010))
                code.store(5);
        });
        while (!holding.load())
            std::this_thread::yield();
        removing.store(true);
        if (!m.removeSection(id1))
            code.store(6);
        removed.store(true);
        holder.join();
        _exit(code.load());
    }, err);
    if (!exitedZero(st))
        TEST_FAIL("child failed with status " + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st)) +
                  ": " + err);
}

/// Checks that destroying a lookup on another thread, while the thread that took it still runs, aborts with a message
/// about it. A lookup moved to another thread and back, and destroyed where it was taken, does not abort, and the
/// section can be removed afterwards.
void testLookupDestroyedOnOtherThreadAborts() {
    Section s1 = sectionOf({fnBlob({0x460000}, 2)});
    std::string err;
    const int st = runDeathChild([&] {
        StackMap m;
        m.addSection(s1.data(), s1.size, StackMap::Ownership::Borrow);
        StackMapLookup l = m.lookup();
        std::thread t([&l] { StackMapLookup moved(std::move(l)); });
        t.join();
    }, err);
    TEST_ASSERT(diedOfAbort(st));
    TEST_ASSERT(err.find("[gc] FATAL: a StackMapLookup was destroyed on a thread other than the one that took it") !=
                std::string::npos);
    TEST_ASSERT(err.find("HEAP_100") != std::string::npos);

    std::string err2;
    const int st2 = runDeathChild([&] {
        StackMap m;
        const auto id = m.addSection(s1.data(), s1.size, StackMap::Ownership::Borrow);
        // The other thread destroys only moved-from lookups, which are empty.
        std::optional<StackMapLookup> box;
        box.emplace(m.lookup());
        std::thread t([&box] {
            StackMapLookup there(std::move(*box));
            box.reset();
            box.emplace(std::move(there));
        });
        t.join();
        box.reset();
        _exit(m.removeSection(id) ? 0 : 3);
    }, err2);
    TEST_ASSERT(exitedZero(st2));
}
#endif

/// Checks a section in base and one in the recent level with records at the same addresses. `verifySections` fails,
/// with a message that names one of the addresses and both ids, and succeeds once the second section is removed.
///
/// Except on Windows, it also checks that a lookup of such an address aborts with a message that names the address
/// and both ids, and that records of two other sections are still found.
void testDuplicateAcrossLevels() {
    const auto secs = unitSections(257, 0, 2);
    Section dup = secs[100];  // the same records at another address, so it is not refused
    StackMap m;
    std::vector<StackMap::SectionId> ids;
    for (const Section& s : secs)
        ids.push_back(add(m, s));  // the 257th add moves them all to base
    const auto idDup = add(m, dup);  // into recent
    std::string err;
    TEST_ASSERT(!m.verifySections(&err));
    TEST_ASSERT(err.find(hexOf(unitAddress(100))) != std::string::npos ||
                err.find(hexOf(unitAddress(100, 1))) != std::string::npos);
    TEST_ASSERT(err.find("sections " + std::to_string(ids[100]) + " and " + std::to_string(idDup)) !=
                std::string::npos);

#if !defined(_WIN32)
    std::string err2;
    const int st = runDeathChild([&] { (void)m.lookup().find(unitAddress(100)); }, err2);
    TEST_ASSERT(diedOfAbort(st));
    TEST_ASSERT(err2.find("[gc] FATAL: return address " + hexOf(unitAddress(100))) != std::string::npos);
    TEST_ASSERT(err2.find("sections " + std::to_string(ids[100]) + " and " + std::to_string(idDup)) !=
                std::string::npos);
    std::string err3;
    const int st3 = runDeathChild([&] { _exit(foundIn(m, unitAddress(99)) && foundIn(m, unitAddress(256)) ? 0 : 3); },
                                  err3);
    TEST_ASSERT(exitedZero(st3));
#endif
    TEST_ASSERT(m.removeSection(idDup));
    TEST_ASSERT(m.verifySections());
}

/// Returns a random integer from [`lo`, `hi`), for use inside a property.
///
/// Every value of the range is possible at each generation size. `rc::gen::inRange` alone keeps to the low end at
/// small sizes, and would there put nearly all functions of a section set into the first sections.
int uniform(int lo, int hi) { return *rc::gen::resize(rc::kNominalSize, rc::gen::inRange(lo, hi)); }

/// Checks random sets of sections after random removals: the number of sections left, that each record of those is
/// found with its locations and none of a removed section is, that 200 random addresses have a record exactly when
/// they should, and that `verifySections` succeeds.
///
/// A set has 1 to 600 sections. Twice as many functions, 0x100 bytes apart, are given to the sections at random, so
/// spans can interleave but no return address repeats. The functions of a section have 0 to 3 records each. The
/// sections are added in random order. Each is then chosen for removal with even odds, and the removals are made in
/// one call or one by one.
void propertyRandomSectionSets() {
    Testing::rcCheck("random section sets with interleaved spans: live records found, removed ones not", []() {
        const int nSections = uniform(1, 601);
        const int nFns = nSections * 2;
        std::vector<uint64_t> pool;
        for (int i = 0; i < nFns; ++i)
            pool.push_back(0x10000000ull + 0x100ull * static_cast<uint64_t>(i));
        std::vector<std::vector<uint64_t>> fnsOf(static_cast<size_t>(nSections));
        for (uint64_t a : pool)
            fnsOf[static_cast<size_t>(uniform(0, nSections))].push_back(a);
        std::vector<Blob> blobs;
        std::vector<Section> secs;
        for (int k = 0; k < nSections; ++k) {
            blobs.push_back(fnBlob(fnsOf[static_cast<size_t>(k)], uniform(0, 4)));
            secs.push_back(sectionOf({blobs.back()}));
        }
        std::vector<int> order(static_cast<size_t>(nSections));
        for (int k = 0; k < nSections; ++k)
            order[static_cast<size_t>(k)] = k;
        for (int k = nSections - 1; k > 0; --k)
            std::swap(order[static_cast<size_t>(k)], order[static_cast<size_t>(uniform(0, k + 1))]);
        StackMap m;
        std::vector<StackMap::SectionId> ids(static_cast<size_t>(nSections));
        for (int k : order) {
            ids[static_cast<size_t>(k)] =
                m.addSection(secs[static_cast<size_t>(k)].data(), secs[static_cast<size_t>(k)].size,
                             StackMap::Ownership::Borrow);
            RC_ASSERT(ids[static_cast<size_t>(k)] != 0);
        }
        std::vector<bool> removed(static_cast<size_t>(nSections), false);
        std::vector<StackMap::SectionId> toRemove;
        for (int k = 0; k < nSections; ++k) {
            if (uniform(0, 2) == 1) {
                removed[static_cast<size_t>(k)] = true;
                toRemove.push_back(ids[static_cast<size_t>(k)]);
            }
        }
        if (uniform(0, 2) == 1) {
            RC_ASSERT(m.removeSections(toRemove.data(), toRemove.size()) == toRemove.size());
        } else {
            for (StackMap::SectionId id : toRemove)
                RC_ASSERT(m.removeSection(id));
        }
        RC_ASSERT(m.numSections() == static_cast<size_t>(nSections) - toRemove.size());
        std::map<uint64_t, bool> model;  // from return address to whether its section is still in the map
        for (int k = 0; k < nSections; ++k)
            for (const auto& [ra, locs] : expectedRecords({blobs[static_cast<size_t>(k)]}))
                model[ra] = !removed[static_cast<size_t>(k)];
        const StackMapLookup l = m.lookup();
        for (const auto& [ra, live] : model) {
            if (live)
                RC_ASSERT(foundIn(l, ra));
            else
                RC_ASSERT(!l.find(ra));
        }
        for (int i = 0; i < 200; ++i) {
            const uint64_t probe = 0x10000000ull + static_cast<uint64_t>(uniform(0, nFns * 0x100 + 0x100));
            auto it = model.find(probe);
            const bool want = it != model.end() && it->second;
            RC_ASSERT(static_cast<bool>(l.find(probe)) == want);
        }
        RC_ASSERT(m.verifySections());
    });
}

}  // namespace

void registerStackMapTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("StackMap: a map never parsed is empty", testNeverParsed));
    suite.add(Testing::UnitTest("StackMap: failed parses leave the map empty", testFailedParses));
    suite.add(Testing::UnitTest("StackMap: one blob, records with 0, 1 and 40 locations and live-outs",
                                testOneBlob));
    suite.add(Testing::UnitTest("StackMap: the load base is added to every function address", testLoadBase));
    suite.add(Testing::UnitTest("StackMap: several blobs; reading stops at a header that is not v3",
                                testSeveralBlobsAndTrailingPadding));
    suite.add(Testing::UnitTest("StackMap: a function entry with no records", testFunctionWithNoRecords));
    suite.add(Testing::UnitTest("StackMap: records beyond the function entries' counts are dropped",
                                testExtraRecordsDropped));
    suite.add(Testing::UnitTest("StackMap: of two records at one return address the later is kept",
                                testDuplicateReturnAddressLaterWins));
    suite.add(Testing::UnitTest("StackMap: the index grows across blobs", testGrowth));
    suite.add(Testing::UnitTest("StackMap: parse copies the section", testParseCopies));
    suite.add(Testing::UnitTest("StackMap: parseInPlace reads the borrowed section", testParseInPlaceBorrows));
    suite.add(Testing::UnitTest("StackMap: a new parse replaces the previous section", testReparseReplaces));
    suite.add(Testing::UnitTest("StackMap: refs from a copied section outlive the caller's bytes",
                                testRefsOfACopyOutliveTheSource));
    suite.add(Testing::UnitTest("StackMap: eight threads make the first lookup at once", testConcurrentFirstLookup));
    suite.add(Testing::TestCase("StackMap: random sections (property)", propertyRandomSections));

    // Several sections
    suite.add(Testing::UnitTest("StackMap: addSection to an empty map", testAddToEmpty));
    suite.add(Testing::UnitTest("StackMap: sections added out of address order", testAddOutOfOrder));
    suite.add(Testing::UnitTest("StackMap: 16 and 256 disjoint sections", testManyDisjoint));
    suite.add(Testing::UnitTest("StackMap: interleaved spans", testInterleavedSpans));
    suite.add(Testing::UnitTest("StackMap: interleaved spans, every add order", testInterleavedEveryOrder));
    suite.add(Testing::UnitTest("StackMap: a duplicate return address is reported by verifySections",
                                testDuplicateReportedByVerify));
#if !defined(_WIN32)
    suite.add(Testing::UnitTest("StackMap: a duplicate met by a lookup aborts", testDuplicateMetByLookupAborts));
#endif
    suite.add(Testing::UnitTest("StackMap: the same bytes added twice are rejected", testSameBytesTwice));
    suite.add(Testing::UnitTest("StackMap: malformed sections are rejected", testMalformedRejected));
    suite.add(Testing::UnitTest("StackMap: parse indexes at the first lookup, addSection at add",
                                testParseLazyAddEager));
    suite.add(Testing::UnitTest("StackMap: each section is indexed once", testEachSectionIndexedOnce));
    suite.add(Testing::UnitTest("StackMap: an older lookup keeps its snapshot", testOlderLookupKeepsSnapshot));
    suite.add(Testing::UnitTest("StackMap: removeSection", testRemoveSection));
    suite.add(Testing::UnitTest("StackMap: removeSection waits for lookups that see the section",
                                testRemoveWaitsForLookups));
    suite.add(Testing::UnitTest("StackMap: removeSection does not wait for lookups that cannot see the section",
                                testRemoveDoesNotWaitForOthers));
#if !defined(_WIN32)
    suite.add(Testing::UnitTest("StackMap: removeSection by a thread holding a lookup aborts",
                                testRemoveWhileHoldingAborts));
#endif
#if defined(__linux__)
    suite.add(Testing::UnitTest("StackMap: a failed index build leaves no pin and no section", testFailedIndexBuild));
#endif
    suite.add(Testing::UnitTest("StackMap: Copy outlives the caller's bytes, Borrow reads them", testCopyAndBorrow));
    suite.add(Testing::UnitTest("StackMap: parse replaces added sections", testParseReplacesAdded));
    suite.add(Testing::UnitTest("StackMap: parseInPlace then addSection", testParseInPlaceThenAdd));
    suite.add(Testing::UnitTest("StackMap: sections added and removed while others look up",
                                testChurnWhileLookingUp));
    suite.add(Testing::UnitTest("StackMap: a section without records", testSectionWithoutRecords));
    suite.add(Testing::UnitTest("StackMap: 20,000 sections added from 8 threads", testScaleAddFromEightThreads));
    suite.add(Testing::UnitTest("StackMap: adds from several threads while walks run", testAddsWhileWalksRun));
    suite.add(Testing::UnitTest("StackMap: removeSections removes from both levels at once",
                                testRemoveSectionsBothLevels));
    suite.add(Testing::UnitTest("StackMap: the add form's lookup builds nothing", testAddFormLookupBuildsNothing));
    suite.add(Testing::UnitTest("StackMap: the bytes parseInPlace borrows cannot be added again",
                                testParseInPlaceThenSameBytesRefused));
    suite.add(Testing::UnitTest("StackMap: an add at a borrowed section's address is refused whatever its size",
                                testSameAddressOtherSizeRefused));
    suite.add(Testing::UnitTest("StackMap: a moved-from lookup finds nothing", testMovedFromLookupFindsNothing));
#if !defined(_WIN32)
    suite.add(Testing::UnitTest("StackMap: a lookup holder adds while a removal waits for its lookup",
                                testHolderAddsWhileRemovalWaits));
    suite.add(Testing::UnitTest("StackMap: a lookup destroyed on another thread aborts",
                                testLookupDestroyedOnOtherThreadAborts));
#endif
    suite.add(Testing::UnitTest("StackMap: a duplicate across the base and recent levels", testDuplicateAcrossLevels));
    suite.add(Testing::TestCase("StackMap: random section sets with interleaved spans (property)",
                                propertyRandomSectionSets));
}
