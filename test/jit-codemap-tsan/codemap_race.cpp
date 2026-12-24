// Races lookups in the JIT code map against the thread that changes it, for a build with ThreadSanitizer.
//
// The map turns an address into the name of the JIT function there, and its lookups take no lock. An ordering
// missing between a lookup and a publication might show only now and then, as a wrong name or a data race that no
// ordinary test reports. This program looks up addresses on four threads while the main thread changes the map. It
// checks the answers itself, and ThreadSanitizer checks the memory accesses.
//
// A segment is the set of address ranges published in one call. The segments here are synthetic: their addresses
// are only numbers, never dereferenced. Segment k occupies the first 48 bytes of the k-th 64-byte stride, as two
// ranges named "s<k>.0" (16 bytes) and "s<k>.1" (32 bytes); the last 16 bytes of the stride belong to no range. Its
// key in the map is k + 1. The ranges and names are never freed, because the map keeps pointers to them.
//
// The main thread publishes 100,000 segments, which fill more than one of the map's chunks of 4,096, and retires
// every seventh one some time after publishing it. To retire a segment is to mark it so that lookups stop finding it.
// Meanwhile four readers look up random addresses, some of them past the last segment published so far. The program
// checks that:
// - each publication succeeds;
// - a range found by a reader contains the address and has the name expected there, and an address in the unused
//   part of a stride finds nothing;
// - a reader finds a range for an address in a segment that `gPublished` already counted when the reader chose the
//   address, unless the segment is one of those to retire;
// - after the readers have stopped, a sample of the segments is found, with the right range, or not found if
//   retired.
//
// Among what is not tested: more than one publishing thread, a lookup in a signal handler, and that a lookup made
// during the race misses a segment already retired, since the readers accept either answer for those.
//
// The program prints "ok" if its own checks pass, which alone does not mean that ThreadSanitizer found no data race. A
// run is good only if it printed "ok" and ThreadSanitizer printed no warning. The build target `jit-codemap-tsan`
// builds the program and does not run it.

#include "JitCodeMap.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

namespace {

using eco::run::JitCodeRange;

/// The number of segments published, enough to cross the boundary between two of the map's chunks many times.
constexpr uint64_t kSegments = 100000;
/// The start address of segment 0. It is only a number: the program never reads or writes memory there.
constexpr uint64_t kBase = 0x7f0000000000ull;
/// The distance in bytes between the starts of two neighbouring segments. A segment fills only the first 48.
constexpr uint64_t kStride = 64;
/// The number of threads that look up addresses while the main thread publishes and retires.
constexpr int kReaders = 4;

/// The number of segments handed to the map so far: segments 0 to `gPublished` - 1. Raised after each call returns.
std::atomic<uint64_t> gPublished{0};
/// Set once the last segment is published and the last retirement made, to stop the readers.
std::atomic<bool> gDone{false};
/// The number of failed checks, on all threads. The readers stop when it is not 0.
std::atomic<int> gErrors{0};

/// Returns whether segment `k` is one that the main thread retires at some point, not whether it has done so yet.
bool retired(uint64_t k) { return k % 7 == 3; }

/// Writes the name of range `j` of segment `k` to `out`, NUL-terminated and cut short if it does not fit in `size`
/// bytes. `size` must not be 0.
void nameOf(uint64_t k, int j, char *out, size_t size) {
    std::snprintf(out, size, "s%llu.%d", static_cast<unsigned long long>(k), j);
}

/// Publishes segment `k` with its two ranges, and counts an error if the map refuses it. The ranges and names are
/// leaked, because the map keeps them. Calls must not overlap, as `publishCodeSegment` requires.
void publish(uint64_t k) {
    auto *ranges = new JitCodeRange[2];
    const uint64_t start = kBase + k * kStride;
    for (int j = 0; j < 2; ++j) {
        char *name = new char[32];
        nameOf(k, j, name, 32);
        ranges[j] = JitCodeRange{start + (j ? 16u : 0u), start + (j ? 48u : 16u), name, 0};
    }
    if (!eco::run::publishCodeSegment(k + 1, ranges, 2)) {
        std::fprintf(stderr, "publish %llu failed\n", static_cast<unsigned long long>(k));
        gErrors.fetch_add(1);
    }
}

/// Looks up the address `off` bytes into the stride of segment `k`, and counts an error if the answer is wrong.
///
/// A range found must contain the address and have the name expected there; for an `off` of 48 or more, any range is
/// wrong. Finding nothing is an error only if `mustFind` is true.
void check(uint64_t k, uint64_t off, bool mustFind) {
    const JitCodeRange *r = eco::run::findJitCode(kBase + k * kStride + off);
    if (!r) {
        if (mustFind) {
            std::fprintf(stderr, "segment %llu +%llu not found\n", static_cast<unsigned long long>(k),
                         static_cast<unsigned long long>(off));
            gErrors.fetch_add(1);
        }
        return;
    }
    char want[32];
    nameOf(k, off < 16 ? 0 : 1, want, sizeof want);
    if (off >= 48 || std::strcmp(r->name, want) != 0 || r->start > kBase + k * kStride + off ||
        r->end <= kBase + k * kStride + off) {
        std::fprintf(stderr, "segment %llu +%llu: found %s [%llx, %llx)\n",
                     static_cast<unsigned long long>(k), static_cast<unsigned long long>(off), r->name,
                     static_cast<unsigned long long>(r->start), static_cast<unsigned long long>(r->end));
        gErrors.fetch_add(1);
    }
}

/// Looks up random addresses until the main thread is done or a check has failed on any thread. `seed` selects the
/// sequence of random numbers.
void reader(unsigned seed) {
    std::mt19937_64 rng(seed);
    while (!gDone.load(std::memory_order_acquire) && gErrors.load() == 0) {
        const uint64_t published = gPublished.load(std::memory_order_acquire);
        const uint64_t k = rng() % (published + 200);   // Up to 200 past the last one published.
        const uint64_t off = rng() % kStride;            // 48 to 63 is in no range.
        // For a segment that gets retired, either answer is accepted: the reader cannot tell whether that has happened.
        check(k, off, k < published && !retired(k) && off < 48);
    }
}

} // namespace

/// Runs the race, then checks a sample of the segments with no other thread running. Returns 0 if no check failed, and
/// otherwise 1, with the failures described on stderr. The final check starts no further segment once ten errors are
/// counted, those of the race included.
int main() {
    std::vector<std::thread> readers;
    for (int i = 0; i < kReaders; ++i)
        readers.emplace_back(reader, 1234u + static_cast<unsigned>(i));
    for (uint64_t k = 0; k < kSegments; ++k) {
        publish(k);
        gPublished.store(k + 1, std::memory_order_release);
        if (k >= 100 && retired(k - 100))
            eco::run::retireCodeSegment(k - 100 + 1);   // Late, so that readers can find it first.
    }
    for (uint64_t k = kSegments - 100; k < kSegments; ++k)
        if (retired(k))
            eco::run::retireCodeSegment(k + 1);
    gDone.store(true, std::memory_order_release);
    for (std::thread &t : readers)
        t.join();
    // Only a sample, because a lookup scans the segments from the newest and so takes long for an old one: the first
    // five and last four of each 4,096, which are next to the chunk boundaries, and every 97th segment.
    for (uint64_t k = 0; k < kSegments && gErrors.load() < 10; ++k) {
        if (k % 97 != 0 && k % 4096 > 4 && k % 4096 < 4092)
            continue;
        for (uint64_t off : {0ull, 15ull, 16ull, 47ull}) {
            const JitCodeRange *r = eco::run::findJitCode(kBase + k * kStride + off);
            if (retired(k) ? r != nullptr : r == nullptr) {
                std::fprintf(stderr, "after the run: segment %llu +%llu %s\n",
                             static_cast<unsigned long long>(k), static_cast<unsigned long long>(off),
                             r ? "still found" : "not found");
                gErrors.fetch_add(1);
            } else if (r) {
                check(k, off, true);
            }
        }
    }
    if (gErrors.load() != 0) {
        std::fprintf(stderr, "%d errors\n", gErrors.load());
        return 1;
    }
    std::puts("ok");
    return 0;
}
