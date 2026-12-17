// The JIT code map under ThreadSanitizer (plans/eco-run-jit-15-tooling-and-release.md, review
// round 2026-12-17, test gap 3): one writer publishes 100,000 segments, across the code map's
// 4,096-segment chunk boundaries, and retires every seventh one after it published it, while four
// readers look up addresses of published, retired and not yet published segments. A lookup that
// finds a range must find the right one (its name names its segment and range); a segment
// published and never retired before the reader's lookup started must be found. At the end a
// sample of the segments (each chunk boundary's neighbours, every 97th) is found or not exactly as
// it was retired. Prints "ok" and exits 0 on success.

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

constexpr uint64_t kSegments = 100000;
constexpr uint64_t kBase = 0x7f0000000000ull;
constexpr uint64_t kStride = 64;   // segment k: [base + k * 64, + 48), two ranges
constexpr int kReaders = 4;

std::atomic<uint64_t> gPublished{0};   // segments 0 .. gPublished-1 are published
std::atomic<bool> gDone{false};
std::atomic<int> gErrors{0};

bool retired(uint64_t k) { return k % 7 == 3; }

// The name of range `j` of segment `k`.
void nameOf(uint64_t k, int j, char *out, size_t size) {
    std::snprintf(out, size, "s%llu.%d", static_cast<unsigned long long>(k), j);
}

// Publishes segment `k`: [start, +16) "s<k>.0" and [start + 16, +48) "s<k>.1". Never freed.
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

// Checks one lookup of segment `k` at offset `off`; `mustFind` when it was published and not
// retired before the lookup started.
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

void reader(unsigned seed) {
    std::mt19937_64 rng(seed);
    while (!gDone.load(std::memory_order_acquire) && gErrors.load() == 0) {
        const uint64_t published = gPublished.load(std::memory_order_acquire);
        const uint64_t k = rng() % (published + 200);   // also beyond the published ones
        const uint64_t off = rng() % kStride;            // 48..63 lies between segments
        // A retired segment may still be found while its retirement is under way; one never
        // retired and published before this lookup started must be found.
        check(k, off, k < published && !retired(k) && off < 48);
    }
}

} // namespace

int main() {
    std::vector<std::thread> readers;
    for (int i = 0; i < kReaders; ++i)
        readers.emplace_back(reader, 1234u + static_cast<unsigned>(i));
    for (uint64_t k = 0; k < kSegments; ++k) {
        publish(k);
        gPublished.store(k + 1, std::memory_order_release);
        if (k >= 100 && retired(k - 100))
            eco::run::retireCodeSegment(k - 100 + 1);   // a while after it was published
    }
    for (uint64_t k = kSegments - 100; k < kSegments; ++k)
        if (retired(k))
            eco::run::retireCodeSegment(k + 1);
    gDone.store(true, std::memory_order_release);
    for (std::thread &t : readers)
        t.join();
    // A lookup scans the segments newest first, so the final check samples them: the segments
    // next to each chunk boundary, and every 97th one elsewhere.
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
