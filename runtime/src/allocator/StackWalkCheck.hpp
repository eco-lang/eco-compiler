// The GC stack walk's differential mode (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md): with
// ECO_GC_WALK_CHECK=1, and in every ECO_HEAP_VALIDATE build, the collector walks each stack twice, once in
// frame-record (Fast) mode and once with the unwinder alone, and aborts on any difference between the two
// walks' record frames, root slots or way of ending. A `Trace` is what one walk saw; `firstDifference`
// compares two; `classifyWalkEnd` says which ends of a walk are fatal. Pure: no allocator state, no I/O.

#ifndef ECO_STACK_WALK_CHECK_H
#define ECO_STACK_WALK_CHECK_H

#include "StackUnwind.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace Elm::StackWalkCheck {

// A frame with a stack-map record: its return address (or, innermost, its pc), sp and fp.
struct Frame {
    uintptr_t ip = 0;
    uintptr_t sp = 0;
    uintptr_t fp = 0;
};

// What one walk saw: its record frames in order, the root slots it kept in order, how it ended and the
// pc of the frame it ended at.
struct Trace {
    std::vector<Frame> recordFrames;
    std::vector<void*> slots;
    StackUnwind::WalkEnd end = StackUnwind::WalkEnd::Outermost;
    uintptr_t endIp = 0;
};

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

// Up to `maxFrames` record frames of `t`, then its end, on one line.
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

// Whether two ends agree: Floor and Outermost are the same clean end; NoInfo matches only NoInfo at the
// same pc; Corrupt matches Corrupt at the same pc; Forbidden matches nothing (it is fatal before any
// comparison).
inline bool sameEnd(const Trace& a, const Trace& b) {
    using StackUnwind::WalkEnd;
    auto clean = [](WalkEnd e) { return e == WalkEnd::Floor || e == WalkEnd::Outermost; };
    if (clean(a.end) && clean(b.end)) return true;
    if (a.end == WalkEnd::Forbidden || b.end == WalkEnd::Forbidden) return false;
    return a.end == b.end && a.endIp == b.endIp;
}

// The first difference between the Fast walk's trace and the unwinder walk's, or nothing when they agree.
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

// Whether an end of a walk is acceptable, and if not, which fatal error it is.
enum class EndVerdict { Accept, FatalCorrupt, FatalEarly, FatalForbidden };

// `floorSet`: the walk had a floor (eco::runProgram's initGlobals and callMain); `fastWalk`: it was a Fast walk;
// `checking`: it ran in check mode. Forbidden is fatal for any walk; Corrupt from a Fast walk; NoInfo and Outermost
// with a floor set, for a Fast walk or in check mode (a production unwinder walk keeps today's silent end). Outermost
// counts because the frames above the floor exist and none has a return address of 0: a walk that leaves an
// outermost frame below the floor (a 0 read through a failed register read or bad CFI) dropped the frames between.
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
