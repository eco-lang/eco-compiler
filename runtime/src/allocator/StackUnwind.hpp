// To find the heap pointers held in a thread's stack, the collector has to visit each frame on that
// stack and read the frame's return address and some of its registers. This component is the frame
// walker that does it, behind one interface on every platform.
//
// A walk starts from a snapshot of the calling thread's registers, a `Context`, and moves outwards one
// frame at a time with a `Cursor`. At each frame the cursor gives the instruction pointer and the value
// of a register named by its DWARF number, which is the numbering stack-map records use. `walkFrames`
// is the loop: it moves a cursor from frame to frame, calls the caller's function at each, and reports
// how the walk ended. A walk can only cover the calling thread's own stack, and only frames that are
// still live, so the function that captured the `Context` must not return before the walk is over.
//
// There are two ways to leave a frame for its caller.
//
// - By an unwinder, which looks up the unwind data the compiler wrote for the code at the instruction
//   pointer: libunwind, or on Windows `RtlLookupFunctionEntry` and `RtlVirtualUnwind`.
// - By its frame record, the two words at the frame pointer of a function that keeps one: the caller's
//   frame pointer, then the return address. This costs two loads and no lookup, but it is right only
//   for a function known to keep a frame pointer.
//
// The second way exists because of JIT code. The design assumes that looking up unwind data gets slower
// as more JIT code registers its own with the unwinder. A walk in `Cursor::Walk::Fast` mode, available
// where `ECO_FP_WALK` is 1, avoids that lookup in two ways. It leaves a JIT frame that has a stack-map
// record, the compiler's list of where the frame's heap pointers are, by its frame record: the compiler
// back end makes the functions that have such records keep a frame pointer. And it steps frames outside
// JIT code with a private copy of libunwind, when the executable links one, with which no JIT code is
// registered. The ordinary libunwind, which has the JIT's unwind data, is called the public one here.
//
// Whoever makes JIT code tells the walker where it is, through `JitCode`.

#ifndef ECO_STACK_UNWIND_H
#define ECO_STACK_UNWIND_H

#include <cstddef>
#include <cstdint>
#include <memory>

/// Whether `Cursor::Walk::Fast` differs from `Cursor::Walk::Unwinder` in this build: 1 on Linux x86-64,
/// unless the build replaces the unwinder with a stub (`ECO_STUB_UNWIND`), and 0 elsewhere.
#if !defined(_WIN32) && !defined(ECO_STUB_UNWIND) && defined(__linux__) && defined(__x86_64__)
#define ECO_FP_WALK 1
#else
#define ECO_FP_WALK 0
#endif

namespace Elm {
namespace StackUnwind {

/// A tag for `Context`'s constructor, saying that the new object holds no registers yet.
struct NoCapture {};

/// A snapshot of the calling thread's registers, from which a stack walk starts.
///
/// A new `Context` holds nothing until `captureHere` (StackUnwindCapture.hpp) fills it with the registers
/// of the function that calls it. That function must not return while the snapshot is in use: once it has,
/// later calls overwrite its frame, and a walk reads the wrong return address and saved registers. For
/// the same reason a helper that captures and then returns gives a useless snapshot.
///
/// The storage is part of the object, so making one allocates nothing. A `Context` can be neither copied
/// nor moved. More than one `Cursor` may start from the same one.
class Context {
public:
    /// Creates a `Context` with uninitialised storage.
    explicit Context(NoCapture) noexcept {}
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    /// Returns the storage for the platform's register state, a `CONTEXT` on Windows and an `unw_context_t`
    /// elsewhere. The pointer is valid as long as this object.
    void* storage() noexcept { return storage_; }

    /// The size of the storage in bytes. It must be at least the size of the platform's register state,
    /// which this header does not include; the source file checks it when it is compiled.
    static constexpr size_t kStorageSize = 4096;

private:
    alignas(16) unsigned char storage_[kStorageSize];
};

/// The address ranges of JIT-made code, each with a kind, which tell a walk what sort of code a frame is in.
///
/// Whoever makes the code must keep three rules:
///
/// - Add a range before any code in it can run.
/// - Remove a range only when no frame of its code is on any stack and its code can never run again.
/// - Never let `add` or `remove` overlap a stack walk, or any other call in this namespace, on another
///   thread. The ranges are plain global data, read and written without a lock.
namespace JitCode {
/// What the code in a range is, and so whether a walk may find a frame in it.
enum class Kind : uint8_t {
    None,      ///< No registered range. Not a kind a range can have.
    Code,      ///< Memory for code that may have frames. Ranges of the other kinds may lie inside it.
    Stubs,     ///< Code that makes no frame of its own and no calls, so no return address lies in it.
    Resolver,  ///< Code a stub jumps to when its function is not compiled yet. It must have no frame on the stack
               ///< during a collection.
};

/// Registers the addresses from `lo` up to but not including `hi` as code of kind `kind`, and returns an id
/// for `remove`, which is never 0. Aborts the process if `lo >= hi` or `kind` is `Kind::None`.
uint64_t add(uintptr_t lo, uintptr_t hi, Kind kind);

/// Removes the range for which `add` returned `id`. Aborts the process if there is none, which includes one
/// already removed.
void remove(uint64_t id);

/// Returns whether `pc` lies in a `Kind::Code` range, even if a range of another kind holds it too. This is
/// what a walk takes for JIT code.
bool contains(uintptr_t pc);

/// Returns the kind of the range that holds `pc`, or `Kind::None` if none does. Where ranges of several kinds
/// hold it, `Kind::Resolver` is preferred, then `Kind::Stubs`, then `Kind::Code`.
Kind kindAt(uintptr_t pc);

/// Returns whether any `Kind::Code` range is registered.
bool any();
}  // namespace JitCode

/// The addresses a thread's stack occupies, from `lo` up to but not including `hi`. The outermost frame is
/// nearest `hi`. A `hi` of 0 means that the bounds are not known.
struct StackBounds {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
};

/// Reads the calling thread's stack bounds into `out`, and returns whether it could. On failure `out` is left
/// unchanged.
///
/// The platform's C library may allocate memory and read files to answer, so a caller that walks often should
/// keep the result.
bool currentThreadStackBounds(StackBounds& out);

/// Returns whether `fp` is a multiple of 16, is not below `sp`, and leaves room for the two words of a frame
/// record below `b.hi`. False if `b.hi` is 0.
///
/// `sp` and `fp` are the stack and frame pointer of one frame. The test reads no memory, and passing it does
/// not prove that a frame record is there. `b.lo` is not tested. A walk's `sp` starts at the live stack
/// pointer and only rises, so `fp >= sp` already keeps `fp` inside the stack, while a `lo` read earlier may
/// be out of date where the platform extends the main thread's stack on demand.
inline bool frameRecordPlausible(uintptr_t fp, uintptr_t sp, const StackBounds& b) {
    return fp >= sp && (fp & 15) == 0 && b.hi >= 16 && fp <= b.hi - 16;
}

/// The result of leaving a frame by its frame record: the cursor moved to the caller, or the record could not
/// be used and the cursor did not move.
enum class FpStep { Moved, Corrupt };

/// The result of leaving a frame with an unwinder.
///
/// - `Moved`: the cursor is at the caller.
/// - `Outermost`: there was no caller, because the return address read as 0.
/// - `NoInfo`: the unwinder could not go on. The cursor may have moved all the same. When a Fast cursor leaves a
///   JIT frame, this may also be the result at the outermost frame.
enum class HostStep { Moved, Outermost, NoInfo };

/// How `walkFrames` ended.
///
/// - `Outermost`: the walk left the outermost frame.
/// - `Floor`: the next frame lies beyond `WalkOptions::floor`.
/// - `NoInfo`: an unwinder could not go on, as `HostStep::NoInfo` describes.
/// - `Corrupt`: a frame record was not usable, or an unwinder's step did not raise the stack pointer or raised
///   it above the known top of the stack.
/// - `Forbidden`: a return address lies in code that should have no frame, as `WalkOptions::gcWalk` describes.
enum class WalkEnd { Outermost, Floor, NoInfo, Corrupt, Forbidden };

/// A position in a walk of the calling thread's stack, which moves one frame at a time, outwards from the
/// frame in which its `Context` was captured.
///
/// The `Context` must outlive the cursor, and the frames still to be visited must stay live. A cursor can be
/// neither copied nor moved.
class Cursor {
public:
    /// How a cursor leaves frames.
    ///
    /// An `Unwinder` cursor steps every frame with the platform's unwinder, which on POSIX is the public
    /// libunwind.
    ///
    /// A `Fast` cursor can also leave a frame by its frame record. Its `stepHost` uses the private libunwind
    /// if `privateUnwinderLinked()`, else the public one. The private copy has no unwind data for JIT code, so
    /// a JIT frame that the cursor stepped into is left with the public one, unless the unwinder that stepped
    /// into it already found its data. A `Fast` cursor knows only the instruction, stack and frame pointers of
    /// a frame. Where `ECO_FP_WALK` is 0, `Fast` is the same as `Unwinder`.
    enum class Walk { Unwinder, Fast };

    /// Creates a cursor at the frame in which `ctx` was captured. `ctx` must already be filled, and must
    /// outlive the cursor.
    explicit Cursor(Context& ctx, Walk walk = Walk::Unwinder);
    ~Cursor();
    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    /// Returns whether this cursor was asked for `Walk::Fast` and `ECO_FP_WALK` is 1.
    bool fastMode() const;

    /// Moves to the caller of the current frame by the frame record at `fp()`: the return address becomes the
    /// instruction pointer, the saved frame pointer the frame pointer, and the address just above the record
    /// the stack pointer.
    ///
    /// The current frame must belong to a function that keeps a frame pointer; otherwise the words read may be
    /// anything. Returns `FpStep::Corrupt`, without moving, if `frameRecordPlausible` rejects the record
    /// within `b`, if the return address in it is 0, or if the cursor is not in Fast mode.
    FpStep stepFramePointer(const StackBounds& b);

    /// Moves to the caller of the current frame with an unwinder. In spite of the name, which refers to host
    /// frames, those not in JIT code, it can step a JIT frame too.
    HostStep stepHost();

    /// Moves to the caller of the current frame with an unwinder, and returns whether there is one to read. It
    /// returns false both when the outermost frame was left and when the unwinder could not go on. `HostStep`
    /// says how far the result of `stepHost` tells them apart.
    bool step() { return stepHost() == HostStep::Moved; }

    /// Returns the instruction pointer of the current frame, or 0 if it cannot be read. In the frame the walk
    /// started from it is an address in the capturing function, and in a caller's frame it is a return address.
    uintptr_t ip() const;

    /// Returns the stack pointer of the current frame, or 0 if it cannot be read.
    uintptr_t sp() const;

    /// Returns the frame pointer register (`rbp` or `x29`) of the current frame, or 0 if it cannot be read. In a
    /// function that keeps no frame pointer it may hold anything.
    uintptr_t fp() const;

    /// Reads the register with DWARF number `dwarfRegNum` in the current frame into `outValue`, and returns
    /// whether it could. On failure `outValue` is left unchanged.
    ///
    /// On Windows only the AMD64 numbers 0 to 16 are known. In Fast mode only `kDwarfSp` and `kDwarfFp` are,
    /// because leaving a frame by its frame record restores no other register except the instruction pointer, which
    /// `ip` returns. A Fast walk can therefore find only those stack slots whose address is given relative to one of
    /// these two.
    bool getRegister(uint16_t dwarfRegNum, uintptr_t& outValue) const;

    /// How a Fast cursor made its steps so far. All are 0 for a cursor not in Fast mode.
    struct Counters {
        uint64_t fpSteps = 0;         ///< Frames left by their frame record.
        uint64_t reseeds = 0;         ///< Times the libunwind cursor that steps host frames was set anew.
        uint64_t publicLookups = 0;   ///< JIT frames for which a separate step of the public libunwind was tried.
        uint64_t publicFailures = 0;  ///< How many of `publicLookups` gave `HostStep::NoInfo`.
    };

    /// Returns the counters. The reference is valid as long as the cursor, and what it refers to changes as the
    /// cursor moves.
    const Counters& counters() const;

    /// The DWARF numbers of the stack pointer and the frame pointer: those of arm64 in an arm64 build, and those of
    /// x86-64 in any other.
#if defined(__aarch64__)
    static constexpr uint16_t kDwarfSp = 31, kDwarfFp = 29;
#else
    static constexpr uint16_t kDwarfSp = 7, kDwarfFp = 6;
#endif

private:
    /// The platform unwinder's state, defined for each platform in the source file.
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Returns whether this program has the private copy of libunwind, with which a Fast cursor then steps host
/// frames. Always false where `ECO_FP_WALK` is 0.
bool privateUnwinderLinked();

/// The settings of one `walkFrames` call.
struct WalkOptions {
    /// Whether a Fast cursor leaves every frame that has a stack-map record by its frame record, not only those
    /// in JIT code. It lets a process without JIT code exercise that way of stepping.
    bool fpStepAllRecords = false;
    /// Whether the walk is part of a collection. Such a walk ends as `WalkEnd::Forbidden` at a return address in
    /// `JitCode::Kind::Resolver` code, which must not be running then. A return address in
    /// `JitCode::Kind::Stubs` code ends any walk that way.
    bool gcWalk = true;
    /// The stack address beyond which nothing need be walked, or 0 for none. The walk ends before the first frame
    /// whose stack pointer is above it.
    uintptr_t floor = 0;
    /// The calling thread's stack. If its `hi` is 0, no frame record is usable, so a walk that tries to leave a
    /// frame by one ends as `WalkEnd::Corrupt`, and unwinder steps are not checked against the top of the stack.
    StackBounds bounds;
};

/// Calls `frame(cur)` at each frame from the one `cur` is at outwards, until the walk ends, and returns how it
/// ended.
///
/// `frame` must return whether the frame has a stack-map record, and must not move the cursor. The answer
/// decides how the frame is left. A Fast cursor leaves a frame with a record by its frame record if the frame
/// is in JIT code or `o.fpStepAllRecords` is set, so `frame` must return true only for a function that keeps a
/// frame pointer. Other frames are left with an unwinder.
///
/// A walk that ends as `WalkEnd::Floor` or `WalkEnd::Forbidden` leaves `cur` at the frame that ended it, which
/// was not passed to `frame`. After `WalkEnd::Corrupt` or `WalkEnd::NoInfo`, `cur` may be at the last frame passed
/// to `frame` or at one that was not passed.
///
/// A step that does not raise the stack pointer ends the walk, so wrong unwind data cannot make it loop for
/// ever.
template <class Frame>
WalkEnd walkFrames(Cursor& cur, const WalkOptions& o, Frame&& frame) {
    for (bool innermost = true;; innermost = false) {
        if (o.floor != 0 && cur.sp() > o.floor)
            return WalkEnd::Floor;
        if (!innermost) {
            // A return address may be the first byte after a block of code, and so belong to the next range.
            // The byte before it is in the call instruction.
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
