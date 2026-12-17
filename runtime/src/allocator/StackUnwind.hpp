// To find the heap pointers held in a thread's stack, the collector has to visit each frame on that
// stack and read the frame's return address and saved registers. This component is the frame walker that
// does it, behind one interface with two implementations.
//
// A walk starts from a snapshot of the calling thread's registers, a `Context`, and moves outwards one
// frame at a time with a `Cursor`. At each frame the cursor gives the instruction pointer and the value
// of a register named by its DWARF number, which is the numbering LLVM stack maps use for register
// locations. Each `step` moves to the caller of the current frame.
//
// On Windows the implementation uses `RtlCaptureContext`, `RtlLookupFunctionEntry` and
// `RtlVirtualUnwind`, with the AMD64 DWARF numbering 0..16 (`rax`, `rdx`, `rcx`, `rbx`, `rsi`, `rdi`,
// `rbp`, `rsp`, `r8`..`r15`, `rip`). Elsewhere it uses local-only libunwind, and passes the DWARF
// number to libunwind unchanged as its register number.
//
// A walk can only cover the calling thread's own stack, and only frames that are still live: the
// function that captured the `Context` must not return before the walk is over.
//
// JIT code (HEAP_101). A process that runs the lazy JIT registers the address ranges of JIT-made
// code with `JitCode`. LLVM libunwind finds the unwind data of JIT code by a linear scan over every
// FDE registered with `__register_frame`, so a cursor in `Walk::Fast` mode (Linux x86-64,
// `ECO_FP_WALK`) leaves a JIT frame that has a stack-map record by its frame record (two loads, no
// lookup) and steps host frames with a private, symbol-localised copy of LLVM libunwind that never
// sees those FDEs (cmake/EcoPrivateUnwind.cmake). `walkFrames` drives either kind of cursor and
// reports how the walk ended.

#ifndef ECO_STACK_UNWIND_H
#define ECO_STACK_UNWIND_H

#include <cstddef>
#include <cstdint>
#include <memory>

// Whether `Cursor`'s `Walk::Fast` mode exists: Linux x86-64 only. macOS arm64 joins after the plan's
// Mac step (plans/eco-run-jit-08-jit-frame-walk.md step 11); Windows never (M31 U2).
#if !defined(_WIN32) && !defined(ECO_STUB_UNWIND) && defined(__linux__) && defined(__x86_64__)
#define ECO_FP_WALK 1
#else
#define ECO_FP_WALK 0
#endif

namespace Elm {
namespace StackUnwind {

// Tag for `Context`'s constructor: make the storage and capture nothing (`captureHere` does that).
struct NoCapture {};

/**
 * A snapshot of the calling thread's registers, from which a stack walk starts. It is filled by `captureHere`
 * (StackUnwindCapture.hpp), which is always inlined, so the snapshot is of the frame that calls it, and that frame
 * must still be running when the walk is made: the frames the snapshot leads to are those on the stack at the time.
 *
 * Capturing in a helper that then returns would leave a snapshot of a dead frame, whose return address and saved
 * registers later calls overwrite (StackUnwindTest shows the walk then going wrong). The storage is part of the
 * object, so making one allocates nothing. A `Context` cannot be copied or moved.
 */
class Context {
public:
    explicit Context(NoCapture) noexcept {}
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    // The platform's register state (`unw_context_t` or `CONTEXT`), for `captureHere` and `Cursor`.
    void* storage() noexcept { return storage_; }

    // Bytes of storage: at least the platform's state (static_assert in StackUnwind.cpp).
    static constexpr size_t kStorageSize = 4096;

private:
    alignas(16) unsigned char storage_[kStorageSize];
};

// The address ranges of JIT-made code, each with a kind (HEAP_101). Contract: (1) add a range before
// any code in it can run; (2) remove it only when no frame of its code is on any stack and its code
// can never run again; (3) never call `add` or `remove` concurrently with a stack walk: call them on
// the thread that runs the program (the only thread that walks its stack, HEAP_007) or while no
// program runs. The lazy engine adds its three ranges in `LazyEngine::start()`, before any program
// runs, and removes them in `~LazyEngine()`; nothing adds or removes while a guest runs. Not
// thread-safe by design: (3) orders every write before or after each walk.
namespace JitCode {
enum class Kind : uint8_t {
    None,
    Code,      // code that may have frames: the code slab (every unit, and whatever else lies in it)
    Stubs,     // code that never has a frame and never calls: stubs and lazy entries
    Resolver,  // the lazy resolver: has a frame, but never during a collection (M33e, HEAP_102)
};

// Registers [lo, hi) with `kind` and returns its id (> 0). `lo >= hi` or `Kind::None` is fatal.
uint64_t add(uintptr_t lo, uintptr_t hi, Kind kind);

// Removes the range `id` returned. An unknown id is fatal.
void remove(uint64_t id);

// Whether `pc` lies in a `Code` range: what the walk calls "JIT code".
bool contains(uintptr_t pc);

// The most specific kind of range holding `pc`: Resolver, then Stubs, then Code; None when no range
// holds it. Ranges may nest (the stub block lies inside the code slab).
Kind kindAt(uintptr_t pc);

// Whether some `Code` range exists: the process runs JIT code.
bool any();
}  // namespace JitCode

// [lo, hi) of a thread's stack.
struct StackBounds {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
};

// Reads the calling thread's stack bounds into `out` (glibc and musl: `pthread_getattr_np`, the main
// thread included; macOS: `pthread_get_stackaddr_np` and `pthread_get_stacksize_np`; Windows:
// `GetCurrentThreadStackLimits`), and returns whether it could. On glibc the main thread's query
// reads /proc/self/maps with malloc.
bool currentThreadStackBounds(StackBounds& out);

// Whether a frame record at `fp` is usable: `fp` at or above the frame's `sp`, 16-aligned (x86-64 rbp
// and arm64 x29 always are in a frame), and the record [fp, fp + 16) below the top of the stack. No
// test against `b.lo`: sp only grows outwards during a walk and starts at the live stack pointer, so
// fp >= sp already implies fp >= lo, and musl reports the main thread's lo as the extent mapped when
// it is asked, which a deeper stack later passes.
inline bool frameRecordPlausible(uintptr_t fp, uintptr_t sp, const StackBounds& b) {
    return fp >= sp && (fp & 15) == 0 && b.hi >= 16 && fp <= b.hi - 16;
}

// The result of leaving a frame by its frame record.
enum class FpStep { Moved, Corrupt };

// The result of leaving a frame with an unwinder: moved to the caller, the outermost frame was left
// (the return address is 0), or no unwinder could step the frame.
enum class HostStep { Moved, Outermost, NoInfo };

// How a walk ended: it left the outermost frame, reached the walk floor, met a frame no unwinder
// could step, met a corrupt frame record, or met a return address in stub or resolver code during a
// GC walk.
enum class WalkEnd { Outermost, Floor, NoInfo, Corrupt, Forbidden };

/**
 * A position in a walk of the calling thread's stack, one frame at a time, outwards from the frame in
 * which its `Context` was captured.
 *
 * Two modes. `Walk::Unwinder` steps every frame with the platform unwinder (the public libunwind on
 * POSIX), as the walk always did. `Walk::Fast` (only where `ECO_FP_WALK` is 1; elsewhere it behaves as
 * `Unwinder`) can also leave a frame by its frame record (`stepFramePointer`), and steps host frames
 * with the private libunwind copy when the process links it (`privateUnwinderLinked`), else with the
 * public one; after frame-record steps it re-seeds a fresh host cursor at the first host frame
 * (IP = return address - 1, then SP, then FP). A JIT frame that a frame-record step cannot leave takes
 * one counted step of the public libunwind, which holds the JIT's FDEs.
 *
 * A `Cursor` cannot be copied or moved. The `Context` it was made from must outlive it: on POSIX the
 * libunwind cursors are initialised from that `Context`'s register state.
 */
class Cursor {
public:
    enum class Walk { Unwinder, Fast };

    // Creates a cursor positioned at the frame in which `ctx` was captured.
    explicit Cursor(Context& ctx, Walk walk = Walk::Unwinder);
    ~Cursor();
    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    // Whether this cursor walks in `Walk::Fast` mode (requested, and `ECO_FP_WALK` is 1).
    bool fastMode() const;

    // Leaves the current frame by its frame record at `fp()`: ip = [fp + 8], sp = fp + 16, fp = [fp].
    // `Corrupt` when the record is not plausible within `b` or holds a return address of 0. Only in
    // Fast mode; elsewhere always `Corrupt`.
    FpStep stepFramePointer(const StackBounds& b);

    // Moves to the caller of the current frame with an unwinder.
    HostStep stepHost();

    // Moves the cursor to the caller of the current frame, and returns whether there is one to read:
    // `stepHost() == HostStep::Moved`. With libunwind, false at the outermost frame and when the step
    // fails. On Windows, false when `RtlLookupFunctionEntry` finds no unwind information or the unwound
    // return address is 0.
    bool step() { return stepHost() == HostStep::Moved; }

    // Returns the instruction pointer of the current frame, or 0 if libunwind cannot read it.
    uintptr_t ip() const;

    // The stack pointer and the frame pointer (rbp, x29) of the current frame; 0 if unreadable.
    uintptr_t sp() const;
    uintptr_t fp() const;

    // Reads the register with DWARF number `dwarfRegNum` in the current frame into `outValue`, and
    // returns whether it could. On failure `outValue` is left unchanged. On Windows only numbers 0..16
    // are known. In Fast mode only `kDwarfSp` and `kDwarfFp` are known: they are all a frame-record
    // step restores, and all a stack-map location of eco code is based on.
    bool getRegister(uint16_t dwarfRegNum, uintptr_t& outValue) const;

    // What a Fast walk did: frame-record steps, host-cursor re-seeds, steps of the public libunwind
    // over JIT frames without a record, and how many of those failed.
    struct Counters {
        uint64_t fpSteps = 0;
        uint64_t reseeds = 0;
        uint64_t publicLookups = 0;
        uint64_t publicFailures = 0;
    };
    const Counters& counters() const;

#if defined(__aarch64__)
    static constexpr uint16_t kDwarfSp = 31, kDwarfFp = 29;
#else
    static constexpr uint16_t kDwarfSp = 7, kDwarfFp = 6;
#endif

private:
    // The platform unwinder's cursor state.
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Whether the private libunwind copy is linked into this executable (cmake/EcoPrivateUnwind.cmake):
// the Fast walk then steps host frames with it. A read-only query.
bool privateUnwinderLinked();

// How `walkFrames` walks.
struct WalkOptions {
    // Leave every frame with a record by its frame record, not only those in JIT code (check mode
    // in a process without JIT code, so the native corpus exercises the frame-record path).
    bool fpStepAllRecords = false;
    // A GC walk: a return address in the resolver ends it as Forbidden. False only for the resolver
    // check walk.
    bool gcWalk = true;
    // 0: none; otherwise stop before the first frame whose sp is above it (eco::runProgram's marker).
    uintptr_t floor = 0;
    // The thread's stack, for `frameRecordPlausible`.
    StackBounds bounds;
};

// Visits the frames from `cur` outwards. `frame(cur)` reads the frame's roots and returns whether the
// frame has a stack-map record. A frame with a record is left by its frame record when the cursor is
// in Fast mode and the frame is in JIT code (or `fpStepAllRecords`); every other frame by an unwinder.
// Every step must raise sp: a frame-record step does by construction (`frameRecordPlausible`); an
// unwinder step that does not, or that lands above `bounds.hi` when the bounds are known, ends the walk
// as `Corrupt`, so corrupt or adversarial CFI cannot make a walk loop for ever inside a pause.
template <class Frame>
WalkEnd walkFrames(Cursor& cur, const WalkOptions& o, Frame&& frame) {
    for (bool innermost = true;; innermost = false) {
        if (o.floor != 0 && cur.sp() > o.floor)
            return WalkEnd::Floor;
        if (!innermost) {
            // ip - 1: the call instruction, so a return address at the end of a code block is not
            // taken for the first byte of the next one (the stub block lies in the slab beside units).
            const JitCode::Kind k = JitCode::kindAt(cur.ip() - 1);
            if (k == JitCode::Kind::Stubs || (k == JitCode::Kind::Resolver && o.gcWalk))
                return WalkEnd::Forbidden;
        }
        const bool record = frame(cur);
        if (record && cur.fastMode() && (o.fpStepAllRecords || JitCode::contains(cur.ip()))) {
            if (cur.stepFramePointer(o.bounds) == FpStep::Corrupt)
                return WalkEnd::Corrupt;
            continue;
        }
        const uintptr_t oldSp = cur.sp();
        switch (cur.stepHost()) {
        case HostStep::Moved:
            if (cur.sp() <= oldSp || (o.bounds.hi != 0 && cur.sp() > o.bounds.hi))
                return WalkEnd::Corrupt;
            continue;
        case HostStep::Outermost:
            return WalkEnd::Outermost;
        case HostStep::NoInfo:
            return WalkEnd::NoInfo;
        }
    }
}

} // namespace StackUnwind
} // namespace Elm

#endif // ECO_STACK_UNWIND_H
