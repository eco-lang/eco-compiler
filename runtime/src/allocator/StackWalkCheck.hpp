// A collection finds the heap pointers in the stack frames of compiled code by walking the thread's frames, and a
// walk that goes wrong can miss some of them without any sign. This component helps to notice such a mistake: it
// judges whether a walk ended in an acceptable way, and compares two walks of the same stack.
//
// The two walks are those of `StackUnwind::Cursor::Walk`. An unwinder walk leaves every frame by looking up
// its unwind data. Where `ECO_FP_WALK` is 1, a Fast walk can also leave a frame by its frame record, the saved frame
// pointer and return address. Where it is 0, both walks are unwinder walks, so a mistake that the unwinder makes in
// both does not show as a difference.
//
// The frames compared are the record frames, those for which the compiler wrote a stack-map record saying where the
// frame's heap pointers are. Both walks should find the same record frames and end in the same way. If they recorded
// root slots, which are the places in the stack that hold heap pointers, those should be the same too.
//
// Making both walks is called check mode. The runtime is in it in every `ECO_HEAP_VALIDATE` build, and otherwise when
// the environment variable `ECO_GC_WALK_CHECK` is set to anything but an empty text or `0`. The end of a walk can be
// judged outside check mode too.
//
// The functions here only report. They work on what a walk recorded, and do not read the stack, use the Elm heap,
// write any output or end the process. Acting on a fault is left to the caller.

#ifndef ECO_STACK_WALK_CHECK_H
#define ECO_STACK_WALK_CHECK_H

#include "StackUnwind.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace Elm::StackWalkCheck {

/// The registers of one record frame, as the walk saw them.
///
/// `ip` is a return address, except in the frame the walk started from, where it is an address in the function that
/// was running. `sp` and `fp` are the stack pointer and the frame pointer.
struct Frame {
    uintptr_t ip = 0;
    uintptr_t sp = 0;
    uintptr_t fp = 0;
};

/// What one walk of a stack saw.
///
/// `recordFrames` and `slots` are in the order the walk met them. `slots` holds addresses in the walked stack. They
/// are compared and never read through here, and they mean something only while the frames they lie in are live. A walk
/// may record no slots, so an empty `slots` does not show that the frames held no heap pointers.
///
/// `endIp` is the cursor's instruction pointer when the walk ended, which need not be in a record frame. It is 0 after
/// a walk that ended as `WalkEnd::Outermost`, and also if it could not be read. Whoever makes a trace must set `end`
/// and `endIp` after the walk: until then the trace reads as one that ended at the outermost frame.
struct Trace {
    std::vector<Frame> recordFrames;
    std::vector<void*> slots;
    StackUnwind::WalkEnd end = StackUnwind::WalkEnd::Outermost;
    uintptr_t endIp = 0;
};

/// Returns a short English description of `e` for a message, or "?" if `e` is not one of the enumerators.
///
/// The text for `WalkEnd::Corrupt` speaks of a frame record, but that end can also come from a bad unwinder step. The
/// pointer is to a string literal, so it stays valid for as long as the program runs.
inline const char* walkEndName(StackUnwind::WalkEnd e) {
    switch (e) {
    case StackUnwind::WalkEnd::Outermost: return "outermost";
    case StackUnwind::WalkEnd::Floor: return "floor";
    case StackUnwind::WalkEnd::NoInfo: return "no unwind information";
    case StackUnwind::WalkEnd::Corrupt: return "corrupt frame record";
    case StackUnwind::WalkEnd::Forbidden: return "stub or resolver";
    }
    return "?";
}

/// Returns one line of text about `t`: its first `maxFrames` record frames, with "..." if there are more, then the
/// numbers of record frames and slots, and how and where the walk ended. The slots themselves are not listed.
inline std::string describeTrace(const Trace& t, size_t maxFrames = 8) {
    std::string out;
    char buf[96];
    for (size_t i = 0; i < t.recordFrames.size() && i < maxFrames; ++i) {
        const Frame& f = t.recordFrames[i];
        std::snprintf(buf, sizeof buf, "[%zu] ip=%#lx sp=%#lx fp=%#lx ", i, static_cast<unsigned long>(f.ip),
                      static_cast<unsigned long>(f.sp), static_cast<unsigned long>(f.fp));
        out += buf;
    }
    if (t.recordFrames.size() > maxFrames) out += "... ";
    std::snprintf(buf, sizeof buf, "(%zu record frames, %zu slots, end %s at ip=%#lx)", t.recordFrames.size(),
                  t.slots.size(), walkEndName(t.end), static_cast<unsigned long>(t.endIp));
    out += buf;
    return out;
}

/// Returns whether `a` and `b` ended in the same way. Their frames and slots are not looked at.
///
/// `WalkEnd::Floor` and `WalkEnd::Outermost` count as the same end, wherever each walk was. `NoInfo` agrees only with
/// `NoInfo`, and `Corrupt` only with `Corrupt`, and only at the same `endIp`. `Forbidden` agrees with nothing, not even
/// itself, because `classifyWalkEnd` finds it fatal for any walk.
inline bool sameEnd(const Trace& a, const Trace& b) {
    using StackUnwind::WalkEnd;
    auto clean = [](WalkEnd e) { return e == WalkEnd::Floor || e == WalkEnd::Outermost; };
    if (clean(a.end) && clean(b.end)) return true;
    if (a.end == WalkEnd::Forbidden || b.end == WalkEnd::Forbidden) return false;
    return a.end == b.end && a.endIp == b.endIp;
}

/// Returns a description of the first difference between the traces of a Fast walk and an unwinder walk, or
/// `std::nullopt` if they agree.
///
/// The record frames are compared first, then their number, then the slots, then their number, and last the ends, as
/// `sameEnd` does. Both walks must have started from the same place, had the same floor, the stack address beyond
/// which nothing need be walked, and chosen slots by the same rule, or they may differ without either being wrong.
inline std::optional<std::string> firstDifference(const Trace& fast, const Trace& unwinder) {
    char buf[200];
    const size_t nf = fast.recordFrames.size(), nu = unwinder.recordFrames.size();
    for (size_t i = 0; i < nf && i < nu; ++i) {
        const Frame& a = fast.recordFrames[i];
        const Frame& b = unwinder.recordFrames[i];
        if (a.ip != b.ip || a.sp != b.sp || a.fp != b.fp) {
            std::snprintf(buf, sizeof buf,
                          "record frame %zu: fast ip=%#lx sp=%#lx fp=%#lx, unwinder ip=%#lx sp=%#lx fp=%#lx", i,
                          static_cast<unsigned long>(a.ip), static_cast<unsigned long>(a.sp),
                          static_cast<unsigned long>(a.fp), static_cast<unsigned long>(b.ip),
                          static_cast<unsigned long>(b.sp), static_cast<unsigned long>(b.fp));
            return std::string(buf);
        }
    }
    if (nf != nu) {
        std::snprintf(buf, sizeof buf, "record frame count: fast %zu, unwinder %zu", nf, nu);
        return std::string(buf);
    }
    const size_t sf = fast.slots.size(), su = unwinder.slots.size();
    for (size_t i = 0; i < sf && i < su; ++i) {
        if (fast.slots[i] != unwinder.slots[i]) {
            std::snprintf(buf, sizeof buf, "slot %zu: fast %p, unwinder %p", i, fast.slots[i], unwinder.slots[i]);
            return std::string(buf);
        }
    }
    if (sf != su) {
        std::snprintf(buf, sizeof buf, "slot count: fast %zu, unwinder %zu", sf, su);
        return std::string(buf);
    }
    if (!sameEnd(fast, unwinder)) {
        std::snprintf(buf, sizeof buf, "end: fast %s at ip=%#lx, unwinder %s at ip=%#lx", walkEndName(fast.end),
                      static_cast<unsigned long>(fast.endIp), walkEndName(unwinder.end),
                      static_cast<unsigned long>(unwinder.endIp));
        return std::string(buf);
    }
    return std::nullopt;
}

/// The judgement `classifyWalkEnd` gives on how a walk ended: acceptable, or which kind of fatal error it is.
///
/// `FatalCorrupt` stands for a `WalkEnd::Corrupt`, and `FatalForbidden` for a `WalkEnd::Forbidden`. `FatalEarly` means
/// that the walk had a floor, a stack address beyond which nothing need be walked, and stopped without being seen to
/// reach it, so it may have missed frames.
enum class EndVerdict { Accept, FatalCorrupt, FatalEarly, FatalForbidden };

/// Returns whether a walk may end with `end`, and if not, which fatal error that is.
///
/// `floorSet` says whether the walk had a floor (`StackUnwind::WalkOptions::floor`), `fastWalk` whether its cursor was
/// in Fast mode (`StackUnwind::Cursor::fastMode`), which it never is where `ECO_FP_WALK` is 0, and `checking` whether
/// it was made in check mode. The fatal ends are:
///
/// - `Forbidden`, for any walk.
/// - `Corrupt`, for a Fast walk. From an unwinder walk it is accepted, in check mode too.
/// - `NoInfo` and `Outermost`, if a floor was set and the walk was a Fast one or made in check mode.
///
/// Every other end is accepted. In particular, `NoInfo` and `Outermost` are accepted from an unwinder walk outside
/// check mode, even if it had a floor.
///
/// `Outermost` is in the last item of the list because a floor must be set in a frame that still has a caller. A walk
/// that runs out of callers before it gets there has missed the frames between, for example because wrong unwind data
/// or a register it could not read made a return address look like 0.
inline EndVerdict classifyWalkEnd(StackUnwind::WalkEnd end, bool floorSet, bool fastWalk, bool checking) {
    using StackUnwind::WalkEnd;
    if (end == WalkEnd::Forbidden) return EndVerdict::FatalForbidden;
    if (end == WalkEnd::Corrupt && fastWalk) return EndVerdict::FatalCorrupt;
    if ((end == WalkEnd::NoInfo || end == WalkEnd::Outermost) && floorSet && (fastWalk || checking))
        return EndVerdict::FatalEarly;
    return EndVerdict::Accept;
}

}  // namespace Elm::StackWalkCheck

#endif  // ECO_STACK_WALK_CHECK_H
