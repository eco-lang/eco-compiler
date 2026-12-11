/**
 * Tests for the stack map table (plans/lazy-stackmap-index.md).
 *
 * `SectionBuilder` writes `__LLVM_StackMaps` sections in the v3 format, and `expectedRecords` applies the
 * rules the table must follow (blob-local function entries, records beyond the entries' counts dropped, the
 * later of two records at one return address kept) to the same input, independently of the parser. Every
 * assertion about a record goes through `locationsAt`.
 */

#include "StackMapTest.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <latch>
#include <map>
#include <optional>
#include <rapidcheck.h>
#include <thread>
#include <vector>

#include "StackMap.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

namespace {

// ---------------------------------------------------------------------------------------------------------
// Building sections.
// ---------------------------------------------------------------------------------------------------------

struct Loc {
    uint8_t kind;
    uint16_t size;
    uint16_t reg;
    int32_t offset;
};

struct Rec {
    uint64_t id;
    uint32_t instOffset;
    std::vector<Loc> locs;
    uint16_t liveOuts = 0;
};

struct Fn {
    uint64_t address;
    uint64_t stackSize;
    uint64_t recordCount;
};

struct Blob {
    std::vector<Fn> fns;
    std::vector<uint64_t> constants;
    std::vector<Rec> recs;
};

// A section's bytes in 8-byte-aligned storage, as a loaded section is.
struct Section {
    std::vector<uint64_t> words;
    size_t size = 0;
    const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(words.data()); }
    uint8_t* bytes() { return reinterpret_cast<uint8_t*>(words.data()); }
};

class SectionBuilder {
public:
    // Appends one v3 blob. A blob always ends on an 8-byte boundary.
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
                put<uint8_t>(0xA5);   // reserved: must be ignored
                put<uint16_t>(l.size);
                put<uint16_t>(l.reg);
                put<uint16_t>(0x5A5A); // reserved: must be ignored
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

    // Appends `n` bytes of `value` (trailing padding, or a header the parser must not read).
    SectionBuilder& raw(size_t n, uint8_t value = 0) {
        bytes_.insert(bytes_.end(), n, value);
        return *this;
    }

    Section build() const {
        Section s;
        s.size = bytes_.size();
        s.words.assign((bytes_.size() + 7) / 8 + 1, 0);
        std::memcpy(s.words.data(), bytes_.data(), bytes_.size());
        return s;
    }

private:
    template <class T>
    void put(T v) {
        const size_t at = bytes_.size();
        bytes_.resize(at + sizeof v);
        std::memcpy(bytes_.data() + at, &v, sizeof v);
    }
    void pad8() {
        while (bytes_.size() % 8)
            bytes_.push_back(0);
    }
    std::vector<uint8_t> bytes_;
};

Section sectionOf(const std::vector<Blob>& blobs) {
    SectionBuilder b;
    for (const Blob& blob : blobs)
        b.blob(blob);
    return b.build();
}

// The records the table must hold for `blobs`, by return address, under the eager parser's rules.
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
// Querying the table: the one place that knows how a record is returned.
// ---------------------------------------------------------------------------------------------------------

// The locations of the record at `ra`, or nullopt if there is none.
std::optional<std::vector<StackMapLocation>> locationsAt(const StackMap& m, uint64_t ra) {
    const StackMapRecordRef rec = m.findRecord(ra);
    if (!rec)
        return std::nullopt;
    std::vector<StackMapLocation> out;
    for (const StackMapLocation loc : rec.locations())
        out.push_back(loc);
    return out;
}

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

// Throws unless `m` holds exactly the records of `want`: each found with its locations, and every
// neighbouring address that is not a key absent.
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

std::vector<Loc> someLocs(int n, int seed) {
    std::vector<Loc> v;
    for (int i = 0; i < n; ++i)
        v.push_back(Loc{static_cast<uint8_t>(1 + (i + seed) % 5), static_cast<uint16_t>(8),
                        static_cast<uint16_t>((i * 3 + seed) % 17), static_cast<int32_t>(-8 * (i + 1) + seed)});
    return v;
}

// One blob, two functions: records with 0, 1 and 40 locations, some with live-outs.
std::vector<Blob> basicBlobs() {
    Blob b;
    b.fns = {Fn{0x400000, 64, 2}, Fn{0x401000, 32, 2}};
    b.constants = {42, 43};
    b.recs = {Rec{1, 0x10, {}, 0}, Rec{2, 0x24, someLocs(1, 1), 2}, Rec{3, 0x8, someLocs(40, 2), 1},
              Rec{4, 0x30, someLocs(3, 3), 0}};
    return {b};
}

// A section of `blobs` blobs with `perBlob` records each, one function per blob.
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
// The cases.
// ---------------------------------------------------------------------------------------------------------

void testNeverParsed() {
    StackMap m;
    TEST_ASSERT(!m.hasRecords());
    TEST_ASSERT(m.numRecords() == 0);
    TEST_ASSERT(m.numFunctions() == 0);
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
    TEST_ASSERT(m.lookup().empty());
}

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

    // A failed parse after a good one leaves the map empty.
    TEST_ASSERT(m.parse(good.data(), good.size));
    TEST_ASSERT(m.hasRecords());
    TEST_ASSERT(!m.parseInPlace(v2.data(), v2.size));
    TEST_ASSERT(!m.hasRecords());
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
}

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

void testLoadBase() {
    const auto blobs = basicBlobs();
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parse(s.data(), s.size, 0x7f0000000000ull));
    assertHolds(m, expectedRecords(blobs, 0x7f0000000000ull));
    TEST_ASSERT(!locationsAt(m, 0x400010).has_value());
}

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
    b.raw(24, 0);  // trailing zeros: not a v3 header, so reading stops
    Section s = b.build();
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));
    assertHolds(m, expectedRecords(blobs));
    TEST_ASSERT(m.numFunctions() == 2 + 3 + 1);

    // A blob after a header whose version is not 3 is never read.
    SectionBuilder b2;
    b2.blob(blobs[0]);
    b2.raw(16, 0);
    b2.blob(second);
    Section s2 = b2.build();
    StackMap m2;
    TEST_ASSERT(m2.parse(s2.data(), s2.size));
    assertHolds(m2, expectedRecords({blobs[0]}));
}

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

void testGrowth() {
    // Sized per blob: 4,096 slots for the first blob's 1,500 records, then 8,192, then 16,384.
    const auto blobs = largeBlobs(3, 1500);
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));
    assertHolds(m, expectedRecords(blobs));
    TEST_ASSERT(m.numRecords() == 4500);
}

void testParseCopies() {
    const auto blobs = basicBlobs();
    StackMap m;
    {
        Section s = sectionOf(blobs);
        TEST_ASSERT(m.parse(s.data(), s.size));
        std::memset(s.bytes(), 0xFF, s.size);
    }  // and freed
    assertHolds(m, expectedRecords(blobs));
}

void testParseInPlaceBorrows() {
    const auto blobs = basicBlobs();
    Section s = sectionOf(blobs);
    StackMap m;
    TEST_ASSERT(m.parseInPlace(s.data(), s.size));

    // The record is the borrowed bytes themselves: its first byte lies inside the section given.
    const StackMapRecordRef rec = m.findRecord(0x401030);
    TEST_ASSERT(static_cast<bool>(rec));
    TEST_ASSERT(rec.bytes() >= s.data() && rec.bytes() + 16 <= s.data() + s.size);
    TEST_ASSERT(rec.instructionOffset() == 0x30);
    TEST_ASSERT(rec.patchPointID() == 4);

    // So a change to those bytes is seen at the next read.
    const int32_t nv = rec.location(0).offset - 1000;
    std::memcpy(s.bytes() + (rec.bytes() - s.data()) + 16 + 8, &nv, 4);
    TEST_ASSERT(locationsAt(m, 0x401030)->at(0).offset == nv);
}

void testRefsOfACopyOutliveTheSource() {
    // A ref from a map that copied its section stays valid after the caller frees its own bytes, and a
    // range over a temporary ref is safe.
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

void testConcurrentFirstLookup() {
    // Eight threads make the first query of a freshly parsed map at once: one builds the index, the others
    // wait for it, and every one then finds every record (HEAP_098). Run under ThreadSanitizer through
    // benchmarks/stackmap-bench.cpp --threads; here it checks the results.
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
                rec.instOffset = static_cast<uint32_t>(*rc::gen::inRange(0, 0x40)) * 4;  // repeats: duplicates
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
}
