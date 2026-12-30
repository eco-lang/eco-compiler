//===- JitCodeMap.cpp - The JIT code map a crash handler can read ---------===//
//
// The map is a table of pointers to segments, in the order they were published,
// that grows without moving anything. A fixed array in static storage points to
// chunks, and a chunk is an array of segment pointers that the writer allocates
// when it publishes the first segment that belongs there. Chunks and segments
// are never freed.
//
// A reader learns from the segment count how much of the table it may look at.
// The writer stores the chunk pointer and the segment pointer before it raises
// the count with a release store, so a reader that loads the count with acquire
// sees every entry below it complete.
//
//===----------------------------------------------------------------------===//

#include "JitCodeMap.h"

#include <algorithm>
#include <atomic>

namespace eco::run {
namespace {

/// The ranges published by one call of `publishCodeSegment`. Only `live` changes
/// after construction.
struct Segment {
    /// Creates a live segment of the `count` ranges at `ranges`, which is kept,
    /// not copied, and must never be freed. All of them must lie in [`lo`, `hi`).
    Segment(uint64_t lo, uint64_t hi, uint64_t key, const JitCodeRange *ranges, size_t count)
        : lo(lo), hi(hi), key(key), ranges(ranges), count(count) {}

    const uint64_t lo, hi, key;
    const JitCodeRange *const ranges;       ///< Sorted by start. Not owned; never null or freed.
    const size_t count;
    /// False once the segment is retired. Mutable because the table holds
    /// pointers to const segments, and this is the one member that changes.
    mutable std::atomic<bool> live{true};
};

/// An entry of a chunk: null until a segment is stored there, and not changed
/// after that.
using SegmentPtr = std::atomic<const Segment *>;
/// The number of segment pointers in one chunk, which makes a chunk 32 KiB.
constexpr size_t kChunkSize = 4096;
/// The number of chunks the table can have. With `kChunkSize` it limits the map
/// to 4,194,304 segments, retired ones included.
constexpr size_t kMaxChunks = 1024;
/// The chunks, each null until it is allocated. A chunk is an array of
/// `kChunkSize` entries, allocated once and never freed.
std::atomic<SegmentPtr *> gChunks[kMaxChunks];
/// The number of segments published so far, retired ones included.
std::atomic<size_t> gSegmentCount{0};

// A signal handler may use these atomics only because they take no lock.
static_assert(std::atomic<SegmentPtr *>::is_always_lock_free);
static_assert(SegmentPtr::is_always_lock_free);
static_assert(std::atomic<size_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

} // namespace

bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count) {
    if (count == 0)
        return true;
    const size_t n = gSegmentCount.load(std::memory_order_relaxed);   // Only the writer changes it.
    if (n >= kChunkSize * kMaxChunks)
        return false;
    SegmentPtr *chunk = gChunks[n / kChunkSize].load(std::memory_order_relaxed);
    if (!chunk) {
        chunk = new SegmentPtr[kChunkSize]();   // The () makes every entry null.
        gChunks[n / kChunkSize].store(chunk, std::memory_order_release);
    }
    uint64_t hi = 0;
    for (size_t i = 0; i < count; ++i)
        hi = std::max(hi, ranges[i].end);
    const auto *seg = new Segment(ranges[0].start, hi, key, ranges, count);
    chunk[n % kChunkSize].store(seg, std::memory_order_release);
    gSegmentCount.store(n + 1, std::memory_order_release);   // Last: this is what publishes the segment.
    return true;
}

const JitCodeRange *findJitCode(uint64_t pc) {
    // Newest first, because the segment published last must win.
    // The null tests, here and in `retireCodeSegment`, are only a precaution: no entry below the count is null.
    for (size_t i = gSegmentCount.load(std::memory_order_acquire); i-- > 0;) {
        SegmentPtr *chunk = gChunks[i / kChunkSize].load(std::memory_order_acquire);
        if (!chunk)
            continue;
        const Segment *s = chunk[i % kChunkSize].load(std::memory_order_acquire);
        if (!s || pc < s->lo || pc >= s->hi || !s->live.load(std::memory_order_acquire))
            continue;
        // The search ends with `a` at the first range whose start is above pc, or at `count` if there is none.
        size_t a = 0, b = s->count;
        while (a < b) {
            const size_t m = a + (b - a) / 2;
            if (s->ranges[m].start <= pc)
                a = m + 1;
            else
                b = m;
        }
        if (a > 0 && pc < s->ranges[a - 1].end)
            return &s->ranges[a - 1];
    }
    return nullptr;
}

void retireCodeSegment(uint64_t key) {
    const size_t n = gSegmentCount.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i) {
        SegmentPtr *chunk = gChunks[i / kChunkSize].load(std::memory_order_acquire);
        if (!chunk)
            continue;
        const Segment *s = chunk[i % kChunkSize].load(std::memory_order_acquire);
        if (s && s->key == key)
            s->live.store(false, std::memory_order_release);
    }
}

} // namespace eco::run
