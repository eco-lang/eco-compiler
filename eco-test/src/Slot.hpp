//===- Slot.hpp - the shared slot of an eco-test worker -------------------===//
//
// Each worker has a slot: a 4096-byte file `slot-<w>` in the results directory, which the supervisor creates
// zeroed, writes the magic and version into, and maps shared. The worker writes into it which test is in flight and
// in what phase, so that when the worker dies the supervisor can name the test that killed it, and so that the
// supervisor can time tests with its own clock (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md
// §7, plan 11 §4).
//
// The layout is given by byte offsets, not by a struct, because three languages write it: the native kernel
// (eco-test/package/cpp/TestRunner/TestRunnerExports.cpp, through `SlotView`), the JVM kernel
// (eco-test/package/jvm/src/eco/kernel/test/TestRunner.java, a MappedByteBuffer and a VarHandle) and the JS kernel
// (eco-test/package/src/Eco/Kernel/TestRunner.js, positioned writes). All fields are little-endian.
//
//   offset  field                                                     written by
//   0       u32 magic = kSlotMagic (the bytes "ETS1")                 supervisor
//   4       u32 version = kSlotVersion (1)                            supervisor
//   8       u64 seq: a seqlock, odd while a write is in progress      worker
//   16      i64 id: the test in flight, -1 when idle                  worker
//   24      i32 sub: its runner within the id, -1 while building       worker
//   28      u32 phase: SlotPhase                                      worker
//   32      u64 testsStarted: incremented by each `enter`             worker
//   40      u64 logStart: the log file's size when the test began     worker
//   48-63   reserved, zero
//
// A write is: seq += 1 (odd), the fields, seq += 1 (even), the last store with release ordering. A reader loads seq
// (acquire), the fields, and seq again, and retries while the first is odd or the two differ (`readSlot`).
//
// There is no time in the slot: the supervisor notes with its own monotonic clock when it first saw the current
// (testsStarted, phase) pair; a timeout is that pair unchanged for longer than --timeout. No clock has to agree
// across processes.
//
// Natively the words are accessed through std::atomic_ref on the shared mapping. That is lock-free on every target
// eco supports (static_assert below); address-freedom across processes, which the standard leaves to the
// implementation, holds for lock-free atomics on x86-64 and arm64.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_SLOT_HPP
#define ECO_TEST_SLOT_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace EcoTest::Slot {

/// The size of the slot file. Only the first `kUsedBytes` are defined.
inline constexpr std::size_t kFileBytes = 4096;
/// The bytes of the slot that the layout defines (the rest of the file stays zero).
inline constexpr std::size_t kUsedBytes = 64;

/// The magic: the bytes 'E' 'T' 'S' '1' read as a little-endian u32.
inline constexpr uint32_t kSlotMagic = 0x31535445u;
inline constexpr uint32_t kSlotVersion = 1;

inline constexpr std::size_t kOffMagic = 0;
inline constexpr std::size_t kOffVersion = 4;
inline constexpr std::size_t kOffSeq = 8;
inline constexpr std::size_t kOffId = 16;
inline constexpr std::size_t kOffSub = 24;
inline constexpr std::size_t kOffPhase = 28;
inline constexpr std::size_t kOffTestsStarted = 32;
inline constexpr std::size_t kOffLogStart = 40;

/// What the worker is doing.
enum class Phase : uint32_t {
    Idle = 0,       ///< between tests (id -1)
    Building = 1,   ///< building test `id`'s runners (sub -1): `enter` was called
    Running = 2,    ///< running runner `sub` of test `id`: `begin` was called
    Reporting = 3,  ///< rendering and writing the result of (`id`, `sub`): `finish` was called
};

/// One consistent reading of the worker-written fields.
struct Snapshot {
    uint64_t seq = 0;
    int64_t id = -1;
    int32_t sub = -1;
    Phase phase = Phase::Idle;
    uint64_t testsStarted = 0;
    uint64_t logStart = 0;
    /// True when no consistent reading was found within the retry budget: the writer died inside a write (seq
    /// stayed odd), so the fields may mix two updates. Only a dead worker's slot can read torn.
    bool torn = false;
};

static_assert(std::atomic_ref<uint64_t>::is_always_lock_free, "the slot's seqlock word must be lock-free");
static_assert(std::atomic_ref<uint32_t>::is_always_lock_free, "the slot's 32-bit words must be lock-free");

/// Accessors over a mapped slot of at least `kUsedBytes` bytes, 8-byte aligned (a mapping is page-aligned).
class SlotView {
public:
    explicit SlotView(void* base) : base_(static_cast<unsigned char*>(base)) {}

    unsigned char* base() const { return base_; }

    /// Writes the supervisor's header: magic and version. The rest must already be zero.
    void initHeader() const {
        u32(kOffMagic).store(kSlotMagic, std::memory_order_relaxed);
        u32(kOffVersion).store(kSlotVersion, std::memory_order_release);
    }

    bool headerValid() const {
        return u32(kOffMagic).load(std::memory_order_acquire) == kSlotMagic &&
               u32(kOffVersion).load(std::memory_order_acquire) == kSlotVersion;
    }

    /// The worker's update: sets id, sub and phase, adds `startedDelta` to testsStarted, and sets logStart unless
    /// it is `kKeep`, all under one seqlock write.
    static constexpr uint64_t kKeep = ~uint64_t{0};
    void write(int64_t id, int32_t sub, Phase phase, uint64_t startedDelta = 0, uint64_t logStart = kKeep) const {
        auto seq = u64(kOffSeq);
        const uint64_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        u64(kOffId).store(static_cast<uint64_t>(id), std::memory_order_relaxed);
        u32(kOffSub).store(static_cast<uint32_t>(sub), std::memory_order_relaxed);
        u32(kOffPhase).store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
        if (startedDelta != 0) {
            auto started = u64(kOffTestsStarted);
            started.store(started.load(std::memory_order_relaxed) + startedDelta, std::memory_order_relaxed);
        }
        if (logStart != kKeep) u64(kOffLogStart).store(logStart, std::memory_order_relaxed);
        seq.store(s + 2, std::memory_order_release);
    }

    /// The supervisor's read: a consistent snapshot, retrying while a write is in progress, at most `maxTries`
    /// times; then the last reading is returned with `torn` set (a worker that died mid-write never finishes it).
    Snapshot read(unsigned maxTries = 100000) const {
        Snapshot snap;
        for (unsigned tries = 0;; ++tries) {
            const uint64_t s1 = u64(kOffSeq).load(std::memory_order_acquire);
            const bool last = tries + 1 >= maxTries;
            if ((s1 & 1) && !last) continue;
            snap.seq = s1;
            snap.id = static_cast<int64_t>(u64(kOffId).load(std::memory_order_relaxed));
            snap.sub = static_cast<int32_t>(u32(kOffSub).load(std::memory_order_relaxed));
            snap.phase = static_cast<Phase>(u32(kOffPhase).load(std::memory_order_relaxed));
            snap.testsStarted = u64(kOffTestsStarted).load(std::memory_order_relaxed);
            snap.logStart = u64(kOffLogStart).load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (u64(kOffSeq).load(std::memory_order_relaxed) == s1 && !(s1 & 1)) return snap;
            if (last) {
                snap.torn = true;
                return snap;
            }
        }
    }

private:
    std::atomic_ref<uint64_t> u64(std::size_t off) const {
        return std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(base_ + off));
    }
    std::atomic_ref<uint32_t> u32(std::size_t off) const {
        return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(base_ + off));
    }

    unsigned char* base_;
};

} // namespace EcoTest::Slot

#endif // ECO_TEST_SLOT_HPP
