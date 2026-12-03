/**
 * StackMap indexes a stack map section at parse time and decodes a record's locations when
 * findRecord asks for it (plans/startup-exit-cost.md). These tests build random v3 sections, with
 * several blobs, duplicate return addresses, records beyond every function's count, live-outs and
 * padding, and check the map against a model built from the same random choices: every kept record
 * is found with its exact fields, the later of two duplicates wins, dropped records and addresses
 * that were never written are not found, and the counts match.
 */

#include "StackMapTest.hpp"

#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <vector>

#include "StackMap.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

namespace {

struct ModelRecord {
    uint64_t patchPointID;
    uint32_t instructionOffset;
    std::vector<StackMapLocation> locations;
};

// Appends little-endian integers to a byte buffer.
struct Writer {
    std::vector<uint8_t> bytes;
    template <typename T> void put(T v) {
        uint8_t b[sizeof(T)];
        std::memcpy(b, &v, sizeof(T));
        bytes.insert(bytes.end(), b, b + sizeof(T));
    }
    void align8() {
        while (bytes.size() % 8 != 0) bytes.push_back(0);
    }
};

// Writes one v3 blob with random functions and records into `w`, and records in `model` what a
// correct reader keeps (keyed by return address, the later record winning). Returns the number of
// function entries written.
uint32_t writeBlob(Writer& w, std::mt19937_64& rng, uint64_t loadBase, uint64_t& nextFunction,
                   std::map<uint64_t, ModelRecord>& model, std::vector<uint64_t>& returnAddresses) {
    w.align8();
    const uint32_t numFunctions = 1 + rng() % 40;
    const uint32_t numConstants = rng() % 3;
    std::vector<uint64_t> address(numFunctions), count(numFunctions);
    uint32_t numRecords = 0;
    for (uint32_t f = 0; f < numFunctions; ++f) {
        address[f] = nextFunction;
        nextFunction += 0x100 + (rng() % 0x1000) * 16;
        count[f] = rng() % 6;
        numRecords += static_cast<uint32_t>(count[f]);
    }
    // Some records beyond every function's count: a reader must drop them.
    const uint32_t extra = rng() % 3;
    numRecords += extra;

    w.put<uint8_t>(3);
    w.put<uint8_t>(0);
    w.put<uint16_t>(0);
    w.put<uint32_t>(numFunctions);
    w.put<uint32_t>(numConstants);
    w.put<uint32_t>(numRecords);
    for (uint32_t f = 0; f < numFunctions; ++f) {
        w.put<uint64_t>(address[f]);
        w.put<uint64_t>(rng() % 512);
        w.put<uint64_t>(count[f]);
    }
    for (uint32_t c = 0; c < numConstants; ++c) w.put<uint64_t>(rng());

    uint32_t f = 0;
    uint64_t inFunction = 0;
    for (uint32_t r = 0; r < numRecords; ++r) {
        while (f < numFunctions && inFunction >= count[f]) {
            inFunction = 0;
            ++f;
        }
        ModelRecord rec;
        rec.patchPointID = rng();
        // Small offsets so that records of one function, and of overlapping blobs, collide.
        rec.instructionOffset = static_cast<uint32_t>(rng() % 64);
        const uint16_t numLocations = static_cast<uint16_t>(rng() % 9);
        w.put<uint64_t>(rec.patchPointID);
        w.put<uint32_t>(rec.instructionOffset);
        w.put<uint16_t>(0);
        w.put<uint16_t>(numLocations);
        for (uint16_t j = 0; j < numLocations; ++j) {
            StackMapLocation loc{};
            loc.kind = static_cast<StackMapLocation::Kind>(1 + rng() % 5);
            loc.sizeInBytes = 8;
            loc.dwarfRegNum = static_cast<uint16_t>(rng() % 17);
            loc.offset = static_cast<int32_t>(rng() % 4096) - 2048;
            w.put<uint16_t>(static_cast<uint16_t>(loc.kind) | static_cast<uint16_t>((rng() % 256) << 8));
            w.put<uint16_t>(static_cast<uint16_t>(loc.sizeInBytes));
            w.put<uint16_t>(loc.dwarfRegNum);
            w.put<uint16_t>(0);
            w.put<int32_t>(loc.offset);
            rec.locations.push_back(loc);
        }
        w.align8();
        w.put<uint16_t>(0);
        const uint16_t numLiveOuts = static_cast<uint16_t>(rng() % 4);
        w.put<uint16_t>(numLiveOuts);
        for (uint16_t j = 0; j < numLiveOuts; ++j) {
            w.put<uint16_t>(static_cast<uint16_t>(rng() % 17));
            w.put<uint8_t>(0);
            w.put<uint8_t>(8);
        }
        w.align8();
        if (f < numFunctions) {
            const uint64_t ra = address[f] + loadBase + rec.instructionOffset;
            model[ra] = rec;
            returnAddresses.push_back(ra);
            ++inFunction;
        }
    }
    return numFunctions;
}

bool sameRecord(const StackMapRecord& a, const ModelRecord& b) {
    if (a.patchPointID != b.patchPointID || a.instructionOffset != b.instructionOffset ||
        a.locations.size() != b.locations.size())
        return false;
    for (size_t j = 0; j < b.locations.size(); ++j) {
        const auto& x = a.locations[j];
        const auto& y = b.locations[j];
        if (x.kind != y.kind || x.dwarfRegNum != y.dwarfRegNum || x.offset != y.offset ||
            x.sizeInBytes != y.sizeInBytes)
            return false;
    }
    return true;
}

}  // namespace

Testing::TestCase testStackMapFindsEveryRecordOfSyntheticSections(
    "StackMap: every kept record of a random multi-blob section is found, exactly, later duplicate wins",
    []() {
        std::mt19937_64 rng(0x57AC4A9);
        for (int round = 0; round < 300; ++round) {
            const uint64_t loadBase = (round % 2) ? 0x5555'0000'0000ull : 0;
            Writer w;
            std::map<uint64_t, ModelRecord> model;
            std::vector<uint64_t> returnAddresses;
            // Function addresses sometimes restart, so blobs overlap and duplicates cross blobs.
            uint64_t nextFunction = 0x40'0000;
            size_t functions = 0;
            const int blobs = 1 + static_cast<int>(rng() % 4);
            for (int b = 0; b < blobs; ++b) {
                if (rng() % 3 == 0) nextFunction = 0x40'0000;
                functions += writeBlob(w, rng, loadBase, nextFunction, model, returnAddresses);
            }
            // Trailing bytes after the last blob that are not a v3 header end the read.
            if (rng() % 2) {
                w.align8();
                for (int k = 0; k < 16; ++k) w.put<uint8_t>(static_cast<uint8_t>(k == 0 ? 2 : 0));
            }

            StackMap map;
            TEST_ASSERT(map.parse(w.bytes.data(), w.bytes.size(), loadBase));
            // The bytes are copied (they are not in the executable's image), so changing them after
            // `parse` must not change what is found.
            std::vector<uint8_t> clobber(w.bytes.size(), 0xEE);
            std::swap(w.bytes, clobber);

            TEST_ASSERT(map.numRecords() == model.size());
            TEST_ASSERT(map.numFunctions() == functions);
            TEST_ASSERT(map.hasRecords() == !model.empty());
            for (const auto& [ra, rec] : model) {
                const StackMapRecord* found = map.findRecord(ra);
                TEST_ASSERT(found != nullptr);
                TEST_ASSERT(sameRecord(*found, rec));
            }
            // Addresses never written are not found, including ones right next to real ones.
            for (int k = 0; k < 2000; ++k) {
                uint64_t probe = returnAddresses.empty()
                    ? rng()
                    : returnAddresses[rng() % returnAddresses.size()] + 1 + rng() % 7;
                if (model.count(probe)) continue;
                TEST_ASSERT(map.findRecord(probe) == nullptr);
            }
            TEST_ASSERT(map.findRecord(0) == nullptr);
        }
    });

Testing::TestCase testStackMapRejectsMalformedHeaders(
    "StackMap: a section shorter than a header, or not v3, parses to an empty table",
    []() {
        StackMap map;
        std::vector<uint8_t> v3(24, 0);
        v3[0] = 3;  // a v3 header with no functions, constants or records
        TEST_ASSERT(map.parse(v3.data(), v3.size()));
        TEST_ASSERT(!map.hasRecords());

        std::vector<uint8_t> v2 = v3;
        v2[0] = 2;
        TEST_ASSERT(!map.parse(v2.data(), v2.size()));
        TEST_ASSERT(!map.hasRecords());
        TEST_ASSERT(map.numFunctions() == 0);

        TEST_ASSERT(!map.parse(v3.data(), 15));
        TEST_ASSERT(map.findRecord(0x1234) == nullptr);
    });
