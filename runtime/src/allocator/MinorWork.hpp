#pragma once

// Several threads may copy the live objects of the nursery at once, and no object may be copied twice. This file holds
// the two things they share to do that: the protocol by which they agree on who copies an object, and the allocator
// that gives them room for the copies.
//
// A collector that moves an object writes a forward word over the old object's header word: a word whose tag is
// `kTagForward` and which holds the new address. Whoever reaches the old object later is redirected through it. When
// several threads copy at once, two of them can reach the same object, so the header word is where they agree. Each
// change to it is one atomic operation. Moving an object takes three steps, of which the first and last change the
// header:
//
//   1. Claim. A thread that has read an ordinary header replaces it, by compare-and-swap (CAS), with BUSY (`kBusy`), a
//      forward word whose address is 0. Only the thread whose CAS succeeds copies the object. A thread whose CAS fails
//      is given the word found there, which may already be the forward word.
//   2. Copy. The winner finds room and copies the object. The header in place now reads BUSY, so the copy must be
//      built from the header word that the claim replaced.
//   3. Publish. The winner stores the forward word with release ordering. A thread that reads that word with acquire
//      ordering therefore also sees the copied bytes.
//
// A thread that reads BUSY waits for the publish. No object is at address 0, so BUSY is never a published forward
// word. While threads may be claiming, a header word that may be claimed must be read and written only through these
// functions, which access it atomically. That includes a read that only wants the object's tag or size.
//
// A forward word has the layout of the heap's `Forward`: the tag in bits 0..4, the collector's mark colour in bits
// 5..6, where `Header` has it too, and the new address divided by 8 in bits 7..46. This header includes nothing that
// defines the heap's types, so that it can be compiled and tested without them. It therefore cannot check that its
// constants match them.
//
// To-space is the range of memory that receives the copies. (A copy may also be put elsewhere: the claim protocol does
// not depend on where it goes.) The copying threads share to-space and claim from it by CAS on its top. To keep those
// CASes few, a thread claims a LAB (local allocation buffer), normally a run of `ToSpace::lab_bytes` bytes, and
// allocates from it without synchronisation. Objects that are large, or that do not fit in a LAB with much room left,
// are claimed from to-space directly. When a thread replaces its LAB with a new one, any unused tail of the old one
// becomes a filler, a dead object that covers the range exactly, so that to-space can be walked from object to object.
// `labAllocate` gives the exact rules. Once the copying is over, `closeLabs` closes the LABs still open: it gives back
// one that ends at the top of to-space, and turns the unused tails of the others into fillers. Running out of to-space
// aborts the process, so whoever sets up a `ToSpace` must make it large enough for everything that can be copied into
// it, fillers and unfinished LABs included.
//
// The file also defines `SpinMutex`, a lock for very short critical sections.

#include <atomic>
#include <chrono>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "TlaTrace.hpp"   // ECO_TLA_TRACE event hooks; they compile to nothing outside trace builds.

namespace Elm::minorwork {

// ---------------------------------------------------------------------------
// Header and forward words
// ---------------------------------------------------------------------------
/// The mask of the tag, bits 0..4 of a header or forward word.
constexpr uint64_t kTagMask    = 31;
/// The tag of a forward word. It must equal the heap's `Tag_Forward`, which this header cannot check.
constexpr uint64_t kTagForward = 28;
/// The position of the 2-bit colour field in a header or forward word.
constexpr unsigned kColorShift = 5;
/// The position of a forward word's address field, which holds the address divided by 8.
constexpr unsigned kFwdShift   = 7;
/// The mask of the address field once shifted down. Its 40 bits reach addresses below 2^43.
constexpr uint64_t kFwdMask    = (1ull << 40) - 1;
/// The word BUSY, which marks an object as claimed and still being copied: a forward word with colour 0 and address 0.
constexpr uint64_t kBusy       = kTagForward;

/// Returns the tag of the header or forward word `w`.
inline uint64_t tagOf(uint64_t w) { return w & kTagMask; }
/// Returns whether `w` has the tag of a forward word. BUSY does.
inline bool isForwardWord(uint64_t w) { return tagOf(w) == kTagForward; }
/// Returns the colour field of the header or forward word `w`.
inline uint64_t colorOf(uint64_t w) { return (w >> kColorShift) & 3; }
/// Returns the forward word that redirects to `dst` and carries colour `color`.
///
/// `dst` must be 8-byte aligned and below 2^43: its low 3 bits and any bits above bit 42 are dropped. Only the low
/// 2 bits of `color` are kept.
inline uint64_t fwdWord(const void* dst, uint64_t color) {
    const uint64_t a = reinterpret_cast<uintptr_t>(dst);
    return kTagForward | ((color & 3) << kColorShift) | (((a >> 3) & kFwdMask) << kFwdShift);
}
/// Returns the address held in the forward word `w`, which is null for BUSY. The pointer is good for as long as the
/// copy it names stays where it is.
inline char* fwdAddr(uint64_t w) {
    return reinterpret_cast<char*>(static_cast<uintptr_t>(((w >> kFwdShift) & kFwdMask) << 3));
}

#if ECO_TLA_TRACE_ENABLED
// Trace builds only. Every event in this file records raw header words, so that the events touching one header can be
// put in their order of modification. A failed `claim` and a `wait` also record the word they read as the model sees
// it.

/// Returns how the model of this protocol classifies the header word `w`: 0 for a word that is not a forward word, 1
/// for BUSY, 2 for a published forward word.
inline int tlaWordKind(uint64_t w) { return !isForwardWord(w) ? 0 : (w == kBusy ? 1 : 2); }
/// Returns the address a published forward word `w` redirects to, or null for any other word. The pointer is good for
/// as long as `fwdAddr`'s is.
inline const void* tlaFwdTo(uint64_t w) { return tlaWordKind(w) == 2 ? fwdAddr(w) : nullptr; }
#endif

/// Returns an atomic view of the header word of `obj`, which must point to an 8-byte-aligned object. The view refers
/// to that word and must not be used after the object's memory is reused.
inline std::atomic_ref<uint64_t> headerRef(void* obj) {
    return std::atomic_ref<uint64_t>(*static_cast<uint64_t*>(obj));
}
/// Returns the header word of `obj`, read with acquire ordering, so that if it is a published forward word the copy
/// it points to is visible.
inline uint64_t loadHeader(void* obj) {
    return headerRef(obj).load(std::memory_order_acquire);
}
/// Claims `obj` for copying by replacing its header word, expected to be `h`, with BUSY, and returns whether this
/// call did so.
///
/// `h` must be an ordinary header, not a forward word: given BUSY, the call could succeed on an object that another
/// thread is copying. On success `h` still holds the replaced word, from which the caller must build the copy, and the
/// caller must later call `publish`; until then a thread that reads the header finds BUSY and must wait. On failure `h`
/// is set to the word found, which may be BUSY, a published forward word, or a header that changed since `h` was read.
inline bool claim(void* obj, uint64_t& h) {
    const bool ok = headerRef(obj).compare_exchange_strong(h, kBusy, std::memory_order_acq_rel,
                                                           std::memory_order_acquire);
    if (ok)
        ECO_TLA_TRACE("claim", "obj", tlatrace::obj(obj), "ok", true, "rmw", tlatrace::key("h", obj),
                      "old", tlatrace::key("W", static_cast<int64_t>(h)),
                      "new", tlatrace::key("W", static_cast<int64_t>(kBusy)));
    else
        ECO_TLA_TRACE("claim", "obj", tlatrace::obj(obj), "ok", false, "rd", tlatrace::key("h", obj),
                      "val", tlatrace::key("W", static_cast<int64_t>(h)), "w", tlaWordKind(h),
                      "to", tlatrace::obj(tlaFwdTo(h)));
    return ok;
}
/// Publishes the copy of `obj` at `dst` by storing the forward word to `dst`, with colour `color`, over the header of
/// `obj`.
///
/// The caller must hold the claim on `obj` and must have finished writing the copy: the release store makes every
/// earlier write of this thread visible to a thread that reads the forward word through `loadHeader`, `waitPublished`
/// or a failed `claim`. `dst` must be as `fwdWord` requires, and not null.
inline void publish(void* obj, const void* dst, uint64_t color) {
    headerRef(obj).store(fwdWord(dst, color), std::memory_order_release);
    ECO_TLA_TRACE("publish", "obj", tlatrace::obj(obj), "dst", tlatrace::obj(dst),
                  "rmw", tlatrace::key("h", obj), "old", tlatrace::key("W", static_cast<int64_t>(kBusy)),
                  "new", tlatrace::key("W", static_cast<int64_t>(fwdWord(dst, color))));
}
/// Waits until the header word of `obj` is no longer BUSY, and returns the first other word read.
///
/// The word is read with acquire ordering. Each read that finds BUSY is followed by a call of `pause(round)` on this
/// thread, with `round` counting from 0, so the caller chooses how to back off. There is no time limit: if the claimant
/// never publishes, this does not return.
template <class Pause>
inline uint64_t waitPublished(void* obj, Pause&& pause) {
    for (unsigned round = 0;; ++round) {
        const uint64_t w = loadHeader(obj);
        if (w != kBusy) {
            ECO_TLA_TRACE("wait", "obj", tlatrace::obj(obj), "rd", tlatrace::key("h", obj),
                          "val", tlatrace::key("W", static_cast<int64_t>(w)), "w", tlaWordKind(w),
                          "to", tlatrace::obj(tlaFwdTo(w)));
            return w;
        }
        pause(round);
    }
}

// ---------------------------------------------------------------------------
// A spin lock
// ---------------------------------------------------------------------------
/// A mutual-exclusion lock for critical sections much shorter than a thread's sleep and wake-up.
///
/// A waiter first spins, which avoids that sleep and wake-up when the lock is soon free. It then yields its processor,
/// and then sleeps briefly between attempts, so that a holder that lost its processor can run again when there are more
/// threads than processors. It has the members `std::lock_guard` and `std::unique_lock` need. It is not recursive, it
/// is not fair, and it can be neither copied nor moved.
class SpinMutex {
public:
    /// Takes the lock if it is free, without waiting, and returns whether it did. It also returns false if another
    /// thread takes the lock first.
    bool try_lock() {
        return !f_.load(std::memory_order_relaxed) &&
               !f_.exchange(true, std::memory_order_acquire);
    }
    /// Takes the lock, waiting as long as it takes. A thread that already holds it waits for ever.
    ///
    /// The first 256 failed attempts are each followed by 16 processor pause hints (none on processors other than
    /// x86 and AArch64), the next 256 by a yield, and those after that by a 10 microsecond sleep.
    void lock() {
        for (unsigned round = 0;; ++round) {
            if (try_lock()) return;
            if (round < 256) {
                for (int i = 0; i < 16; ++i) {
#if defined(__x86_64__) || defined(__i386__)
                    __builtin_ia32_pause();
#elif defined(__aarch64__)
                    asm volatile("yield");
#endif
                }
            } else if (round < 512) {
                std::this_thread::yield();
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(10));
            }
        }
    }
    /// Releases the lock. The caller must hold it; this is not checked.
    void unlock() { f_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> f_{false};   ///< Whether the lock is held.
};

// ---------------------------------------------------------------------------
// To-space and LABs
// ---------------------------------------------------------------------------
/// The to-space of one round of copying: the range still unclaimed, shared by the copying threads, and the sizes that
/// decide how it is handed out.
///
/// It refers to memory it does not own, which must outlast its use. A default-constructed `ToSpace` has no range. The
/// threads change only `top` while they copy; the other members must not change then. `reset` derives `retire_max` and
/// `direct_min` from the LAB size, but they may be set afterwards to other values, and nothing keeps them in step: a
/// `direct_min` of `SIZE_MAX` stops objects from bypassing the LABs because of their size.
struct ToSpace {
    /// The start of the unclaimed range, advanced by CAS and moved back by `closeLabs`. Null until `reset`.
    std::atomic<char*> top{nullptr};
    /// The end of to-space, one past its last byte. Null until `reset`.
    char* end = nullptr;
    /// The size of a LAB in bytes. The last one claimed may be smaller.
    size_t lab_bytes = 32 * 1024;
    size_t retire_max = 32 * 1024 / 64;   ///< A LAB with at most this many bytes left may be retired.
    size_t direct_min = 32 * 1024 / 4;    ///< An object of at least this many bytes bypasses the LABs.
    /// Makes `[base, limit)` the unclaimed range and `lab` the LAB size in bytes, with `retire_max` a 64th and
    /// `direct_min` a quarter of it. `base`, `limit` and `lab` must be multiples of 8 if the tails of LABs are to be;
    /// this is not checked. The caller must ensure that no other thread is using this `ToSpace`, and that the effects
    /// of `reset` are visible to every other thread that uses it afterwards.
    void reset(char* base, char* limit, size_t lab) {
        top.store(base, std::memory_order_relaxed);
        end = limit;
        lab_bytes = lab;
        retire_max = lab / 64;
        direct_min = lab / 4;
    }
};

/// The unused rest `[ptr, end)` of one thread's LAB. It points into the memory of the `ToSpace` it was claimed from and
/// does not own it. Both members null means that the thread holds no LAB.
struct Lab {
    char* ptr = nullptr;
    char* end = nullptr;
};

/// Counts of what one thread's `labAllocate` calls did.
struct LabCounters {
    uint64_t lab_claims = 0;
    uint64_t direct_claims = 0;   ///< Objects claimed from to-space outside a LAB, whatever the reason.
    uint64_t filler_bytes = 0;    ///< Bytes in the tails of retired LABs. `closeLabs` returns its own count.
};

/// Reports on standard error that `size` bytes could not be claimed from to-space, and aborts the process.
[[noreturn]] inline void tospaceOverflow(size_t size) {
    std::fprintf(stderr, "[minorwork] FATAL: to-space overflow claiming %zu bytes "
                         "(the P§3.2 space bound is wrong)\n", size);
    std::fflush(stderr);
    std::abort();
}

/// Claims exactly `size` bytes, a multiple of 8, from `ts` and returns their start. Aborts the process through
/// `tospaceOverflow` if fewer are left. Several threads may call this on one `ToSpace` at once.
///
/// The bytes are not initialised, and are the caller's for as long as the memory of `ts` is to-space.
inline char* tospaceClaim(ToSpace& ts, size_t size) {
    char* t = ts.top.load(std::memory_order_relaxed);
    for (;;) {
        if (static_cast<size_t>(ts.end - t) < size) tospaceOverflow(size);
        if (ts.top.compare_exchange_weak(t, t + size, std::memory_order_relaxed)) return t;
    }
}

/// Claims a new LAB from `ts` into `lab`, of `ts.lab_bytes` bytes or whatever is left if that is less, and returns
/// true. Returns false, leaving `lab` unchanged, if that LAB would be smaller than `need` bytes. Several threads may
/// call this on one `ToSpace` at once, each with its own `lab`.
///
/// What `lab` held before is overwritten, so an unused tail must have been made a filler first.
inline bool tospaceClaimLab(ToSpace& ts, Lab& lab, size_t need) {
    char* t = ts.top.load(std::memory_order_relaxed);
    for (;;) {
        const size_t left = static_cast<size_t>(ts.end - t);
        const size_t take = left < ts.lab_bytes ? left : ts.lab_bytes;
        if (take < need) return false;
        if (ts.top.compare_exchange_weak(t, t + take, std::memory_order_relaxed)) {
            lab.ptr = t;
            lab.end = t + take;
            return true;
        }
    }
}

/// Allocates `size` bytes of to-space for the calling thread, from its LAB `lab` or directly from `ts`, and returns
/// their start. The bytes are not initialised, and are the caller's for as long as the memory of `ts` is to-space.
///
/// An object of at least `ts.direct_min` bytes is claimed directly. Otherwise it goes in `lab` if it fits. If it does
/// not, a LAB with more than `ts.retire_max` bytes left is kept and the object claimed directly. Any other LAB is
/// retired: its tail is made a filler and a new LAB is claimed for the object, or, if no LAB of at least `size` bytes
/// can be claimed, the object is claimed directly. Aborts the process through `tospaceOverflow` if a direct claim finds
/// too little left.
///
/// `size` must be a multiple of 8, so that the tail of a LAB is too; this is not checked. `fill(p, n)` must format
/// `[p, p + n)` as a filler. It is called on this thread, and only for a tail that is not empty. What was done is added
/// to `c`. Other threads may allocate from `ts` at the same time, but `lab` and `c` must belong to the calling thread
/// alone.
template <class Fill>
inline char* labAllocate(ToSpace& ts, Lab& lab, LabCounters& c, size_t size, Fill&& fill) {
    if (size >= ts.direct_min) {
        ++c.direct_claims;
        return tospaceClaim(ts, size);
    }
    if (static_cast<size_t>(lab.end - lab.ptr) >= size) {
        char* p = lab.ptr;
        lab.ptr += size;
        return p;
    }
    const size_t rem = static_cast<size_t>(lab.end - lab.ptr);
    if (rem > ts.retire_max) {
        ++c.direct_claims;
        return tospaceClaim(ts, size);
    }
    if (rem > 0) {
        fill(lab.ptr, rem);
        c.filler_bytes += rem;
    }
    lab.ptr = lab.end = nullptr;
    if (!tospaceClaimLab(ts, lab, size)) {
        ++c.direct_claims;
        return tospaceClaim(ts, size);   // Can succeed only if `size` is more than a whole LAB.
    }
    ++c.lab_claims;
    char* p = lab.ptr;
    lab.ptr += size;
    return p;
}

/// Closes the `n` LABs at `labs`, each empty or claimed from `ts`, and returns the number of bytes turned into fillers.
///
/// No thread may be allocating from `ts`, and everything the threads did to it must be visible to the caller. A LAB
/// that ends at the top of `ts` is given back by moving the top down to its unused start, and this repeats until
/// none ends there. Every other LAB with an unused tail has `fill` called on that tail, under the same requirement as
/// in `labAllocate`. The `n` LABs are left empty. If they are all the LABs still open, the memory from the start of
/// to-space to its top then holds only objects and fillers.
template <class Fill>
inline uint64_t closeLabs(ToSpace& ts, Lab* labs, unsigned n, Fill&& fill) {
    bool trimmed = true;
    while (trimmed) {
        trimmed = false;
        char* t = ts.top.load(std::memory_order_relaxed);
        for (unsigned i = 0; i < n; ++i) {
            if (labs[i].ptr != nullptr && labs[i].end == t) {
                ts.top.store(labs[i].ptr, std::memory_order_relaxed);
                labs[i].ptr = labs[i].end = nullptr;
                trimmed = true;
                break;
            }
        }
    }
    uint64_t bytes = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (labs[i].ptr != nullptr && labs[i].ptr < labs[i].end) {
            const size_t rem = static_cast<size_t>(labs[i].end - labs[i].ptr);
            fill(labs[i].ptr, rem);
            bytes += rem;
        }
        labs[i].ptr = labs[i].end = nullptr;
    }
    return bytes;
}

}  // namespace Elm::minorwork
