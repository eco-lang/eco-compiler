//===- Slot.hpp - the shared slot of an eco-test worker -------------------===//
//
// A test can crash or hang the process that runs it, and that process can then no longer say which test it was. The
// slot is where it says so beforehand, so that the supervisor, the process that started it, can name the test.
//
// The processes that run tests are called workers. A slot is a small file that the supervisor makes and shares with one
// worker at a time. A worker started in place of another uses the same file. In it the worker notes which test it is on
// and its phase, which is how far it has got with that test: building it, running it, or reporting its result. A
// fourth phase, idle, means that no test is noted, though the worker may still be building one. The bytes are in a
// file, so they are still there after the worker has died.
//
// A test is named by two numbers. The id is its place in the numbering of the run's tests. What a worker runs, and
// reports a result for, is a runner. One id can stand for several runners, which are run one after another, and `sub`
// is the runner's index within the id, from 0.
//
// The layout is given by byte offsets and not by a struct, because workers in three languages write it. A native
// worker uses `SlotView`. The JVM worker (TestRunner.java) and the JavaScript worker (TestRunner.js) have their own
// copies of the offsets they use and of the phase numbers, and the JVM worker also has copies of the file size, the
// magic and the version. All these copies are kept in step by hand. All fields are little-endian. `SlotView` uses the
// byte order of the machine, so it is right only on a little-endian one.
//
//   offset  field                                                                      written by
//   0       u32 magic: `kSlotMagic`                                                    supervisor
//   4       u32 version: `kSlotVersion`                                                supervisor
//   8       u64 seq: the sequence number, odd while a write is in progress             worker
//   16      i64 id: the test's id, -1 when idle                                        worker
//   24      i32 sub: the runner within the id, -1 when idle or building                worker
//   28      u32 phase: a `Phase`                                                       worker
//   32      u64 testsStarted: raised by 1 each time the worker starts on an id         worker
//   40      u64 logStart: the size of the worker's log file when a runner last began   worker
//   48-63   reserved, zero
//
// The supervisor also sets the whole layout to zero before a worker starts. Until that worker's first write, id and sub
// therefore read as 0 and not as -1, in the phase `Idle`.
//
// The two processes share no lock, so the sequence number is what makes a reading consistent. To write, the worker
// makes the number odd, stores the fields, and makes it even again. A reader reads the number, then the fields, then
// the number again. If the number was even and has not changed, the fields belong together; otherwise the reader tries
// again. A reading that never got that far is called torn. This works only with one writer at a time.
//
// The slot holds no time, so the processes need not agree on a clock. A reader can measure with its own clock how long
// testsStarted and the phase have stayed the same. A change in either shows that the worker has moved on. The lack of
// one does not show that it has not: going from one runner of an id to the next can leave both as they were.
//
// `SlotView` uses atomic operations on the shared memory. It relies on lock-free atomics working between processes, as
// they do on x86-64 and arm64. The C++ standard recommends this but does not require it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_SLOT_HPP
#define ECO_TEST_SLOT_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace EcoTest::Slot {

/// The size of the slot file, in bytes. A worker may map all of it, so the file must not be shorter. Only the first
/// `kUsedBytes` have a meaning.
inline constexpr std::size_t kFileBytes = 4096;
/// The number of bytes that the layout covers, its reserved bytes included.
inline constexpr std::size_t kUsedBytes = 64;

/// The number that marks a file as a slot: the bytes 'E' 'T' 'S' '1' read as a little-endian u32.
inline constexpr uint32_t kSlotMagic = 0x31535445u;
/// The version of the layout that this header describes.
inline constexpr uint32_t kSlotVersion = 1;

/// The offset of the magic, a u32.
inline constexpr std::size_t kOffMagic = 0;
/// The offset of the version, a u32.
inline constexpr std::size_t kOffVersion = 4;
/// The offset of the sequence number, a u64.
inline constexpr std::size_t kOffSeq = 8;
/// The offset of the id of the test, an i64.
inline constexpr std::size_t kOffId = 16;
/// The offset of the runner within the id, an i32.
inline constexpr std::size_t kOffSub = 24;
/// The offset of the phase, a u32.
inline constexpr std::size_t kOffPhase = 28;
/// The offset of the count of ids started, a u64.
inline constexpr std::size_t kOffTestsStarted = 32;
/// The offset of the log file's size when a runner last began, a u64.
inline constexpr std::size_t kOffLogStart = 40;

/// How far a worker has got with a test.
///
/// The numbers are stored in the slot, and the JVM and JavaScript workers have copies of them, so they must not be
/// changed here alone.
enum class Phase : uint32_t {
    Idle = 0,       ///< No test is noted in the slot. Also the phase of a slot that no worker has written to.
    Building = 1,   ///< Started on an id, and no runner begun since.
    Running = 2,    ///< Running one runner of the id.
    Reporting = 3,  ///< The runner has finished, and its result is being reported.
};

/// One reading of the fields that the worker writes.
///
/// When `torn` is false, the fields all come from the same state of the slot. When it is true, they may mix the values
/// of different writes and must not be relied on.
struct Snapshot {
    uint64_t seq = 0;            ///< The sequence number read before the other fields. Odd only if `torn`.
    int64_t id = -1;             ///< -1 when idle, but 0 before the worker's first write.
    int32_t sub = -1;            ///< -1 when idle or building, but 0 before the worker's first write.
    Phase phase = Phase::Idle;   ///< The number in the slot, not checked to be one of the enumerators.
    uint64_t testsStarted = 0;   ///< The number of times the worker has started on an id.
    uint64_t logStart = 0;       ///< The log file's size, in bytes, when a runner last began. `Building` keeps it.
    /// Whether the reader ran out of tries before it got a consistent reading. One cause is a writer that
    /// stopped in the middle of a write, because it died or because it is not being run at the moment.
    bool torn = false;
};

static_assert(std::atomic_ref<uint64_t>::is_always_lock_free, "the slot's seqlock word must be lock-free");
static_assert(std::atomic_ref<uint32_t>::is_always_lock_free, "the slot's 32-bit words must be lock-free");

/// A view of a slot in memory, with which to write or check its magic and version, and to write and read the fields
/// that the worker sets.
///
/// A `SlotView` does not own the memory, which must stay mapped for as long as the view is used. Copies of a view refer
/// to the same slot. The member functions are `const` because they do not change the view; `initHeader` and `write` do
/// change the slot.
///
/// Only one thread of one process may write at a time. Reading at the same time, in this process or another, is safe.
class SlotView {
public:
    /// Creates a view of the slot at `base`.
    ///
    /// `base` must not be null. It must be aligned to 8 bytes, as the start of a mapping is, and at least `kUsedBytes`
    /// bytes there must be readable and, for `initHeader` and `write`, writable.
    explicit SlotView(void* base) : base_(static_cast<unsigned char*>(base)) {}

    /// Returns the address the view was created with. It is valid for as long as the memory stays mapped.
    unsigned char* base() const { return base_; }

    /// Marks the slot as one in this layout by writing the magic and the version.
    ///
    /// Nothing else is written. The caller must have set the rest of the first `kUsedBytes` bytes to zero, and must do
    /// all of this before the worker uses the slot.
    void initHeader() const {
        u32(kOffMagic).store(kSlotMagic, std::memory_order_relaxed);
        u32(kOffVersion).store(kSlotVersion, std::memory_order_release);
    }

    /// Returns whether the slot has this layout's magic and version.
    bool headerValid() const {
        return u32(kOffMagic).load(std::memory_order_acquire) == kSlotMagic &&
               u32(kOffVersion).load(std::memory_order_acquire) == kSlotVersion;
    }

    /// The value of `logStart` with which `write` leaves the stored one as it is.
    static constexpr uint64_t kKeep = ~uint64_t{0};
    /// Stores what the worker is doing, as one write that a reader sees whole or not at all, unless its reading is
    /// torn.
    ///
    /// Sets id, sub and phase, and adds `startedDelta` to testsStarted. `logStart` is the size of the log file in
    /// bytes, or `kKeep`. Calls must come one at a time, and the sequence number must be even, as it is unless an
    /// earlier write was cut short.
    void write(int64_t id, int32_t sub, Phase phase, uint64_t startedDelta = 0, uint64_t logStart = kKeep) const {
        auto seq = u64(kOffSeq);
        const uint64_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1, std::memory_order_relaxed);
        // With the fence in `read`: a reader that sees any of the stores below also sees that the number has changed.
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

    /// Returns a reading of the fields that the worker writes.
    ///
    /// Tries again, without sleeping, while a write is in progress or if one happened during the reading. After
    /// `maxTries` tries it returns the last reading with `torn` set. A `maxTries` of 0 counts as 1.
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
            // Keeps the second reading of the number after the readings of the fields.
            std::atomic_thread_fence(std::memory_order_acquire);
            if (u64(kOffSeq).load(std::memory_order_relaxed) == s1 && !(s1 & 1)) return snap;
            if (last) {
                snap.torn = true;
                return snap;
            }
        }
    }

private:
    /// Returns atomic access to the 64-bit field at `off`, which must be a multiple of 8. Valid while the memory is
    /// mapped.
    std::atomic_ref<uint64_t> u64(std::size_t off) const {
        return std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(base_ + off));
    }
    /// Returns atomic access to the 32-bit field at `off`, which must be a multiple of 4. Valid while the memory is
    /// mapped.
    std::atomic_ref<uint32_t> u32(std::size_t off) const {
        return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(base_ + off));
    }

    unsigned char* base_;  ///< The start of the slot. Not owned, and must not be null.
};

} // namespace EcoTest::Slot

#endif // ECO_TEST_SLOT_HPP
