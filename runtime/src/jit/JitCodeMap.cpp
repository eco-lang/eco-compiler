//===- JitCodeMap.cpp - The JIT code map a crash handler can read ---------===//
//
// A two-level table of segments, one per linked or announced object, that
// grows without moving anything (plans/eco-run-jit-15-tooling-and-release.md,
// D2). A fixed array of chunk pointers in BSS; chunks of segment pointers
// allocated by the writer when the first segment of a chunk is published;
// segments, their range arrays and names never freed. The writer stores the
// chunk pointer and the segment pointer (release) before it raises the count
// (release), so a reader that loads the count (acquire) sees everything below
// it.
//
//===----------------------------------------------------------------------===//

#include "JitCodeMap.h"

#include <algorithm>
#include <atomic>

namespace eco::run {
namespace {

/**
 * The ranges of one object, sorted by start.
 */
struct Segment {
    Segment(uint64_t lo, uint64_t hi, uint64_t key, const JitCodeRange *ranges, size_t count)
        : lo(lo), hi(hi), key(key), ranges(ranges), count(count) {}

    const uint64_t lo, hi, key;
    const JitCodeRange *const ranges;
    const size_t count;
    mutable std::atomic<bool> live{true};   // cleared by retireCodeSegment
};

using SegmentPtr = std::atomic<const Segment *>;
constexpr size_t kChunkSize = 4096;   // segment pointers per chunk (32 KiB)
constexpr size_t kMaxChunks = 1024;   // 4,194,304 segments in all
std::atomic<SegmentPtr *> gChunks[kMaxChunks];   // a chunk is allocated once, never freed
std::atomic<size_t> gSegmentCount{0};

static_assert(std::atomic<SegmentPtr *>::is_always_lock_free);
static_assert(SegmentPtr::is_always_lock_free);
static_assert(std::atomic<size_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

} // namespace

bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count) {
    if (count == 0)
        return true;
    const size_t n = gSegmentCount.load(std::memory_order_relaxed);   // writers only
    if (n >= kChunkSize * kMaxChunks)
        return false;
    SegmentPtr *chunk = gChunks[n / kChunkSize].load(std::memory_order_relaxed);
    if (!chunk) {
        chunk = new SegmentPtr[kChunkSize]();   // value-initialised: all null
        gChunks[n / kChunkSize].store(chunk, std::memory_order_release);
    }
    uint64_t hi = 0;
    for (size_t i = 0; i < count; ++i)
        hi = std::max(hi, ranges[i].end);
    const auto *seg = new Segment(ranges[0].start, hi, key, ranges, count);
    chunk[n % kChunkSize].store(seg, std::memory_order_release);
    gSegmentCount.store(n + 1, std::memory_order_release);   // publish last
    return true;
}

const JitCodeRange *findJitCode(uint64_t pc) {
    // Newest first: the latest object is the likeliest place of a crash.
    for (size_t i = gSegmentCount.load(std::memory_order_acquire); i-- > 0;) {
        SegmentPtr *chunk = gChunks[i / kChunkSize].load(std::memory_order_acquire);
        if (!chunk)
            continue;
        const Segment *s = chunk[i % kChunkSize].load(std::memory_order_acquire);
        if (!s || pc < s->lo || pc >= s->hi || !s->live.load(std::memory_order_acquire))
            continue;
        size_t a = 0, b = s->count;   // the first range with start > pc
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
