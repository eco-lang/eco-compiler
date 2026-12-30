#ifndef ECO_THREAD_LOCAL_HEAP_H
#define ECO_THREAD_LOCAL_HEAP_H

// Elm code makes objects all the time and never frees them, so the thread that runs it, the *mutator*, needs a heap
// that finds room for each object and collects the dead ones when room runs short. `ThreadLocalHeap` is that heap. It
// decides where each object goes and when each collection runs.
//
// A process normally has one mutator, and so one of these heaps. `Allocator` creates and owns it, supplies its
// memory, and states the exceptions. The heap has a young generation, the *nursery* (`NurserySpace`), where most
// objects are allocated by moving a pointer, and an old generation (`OldGenSpace`), which holds the objects that have
// lived for some time and memory for large ones. Those two components do the allocating and collecting. This one
// decides which of them serves a request, runs their collections in the right order, and walks the mutator's stack to
// find the heap pointers that compiled code keeps there (`StackMapRoots`).
//
// Two facts shape the allocation half.
//
// The first is that nothing records a reference from an old object to a young one. An object whose fields may be
// given young values after it is allocated must therefore start young itself. Only `allocatePermanent` breaks this
// rule, and its caller must take care not to store a young reference. The rule matters for a large object, one of at
// least `HeapConfig::large_object_threshold` bytes, which would be costly to copy out of the nursery. `placeLargeFor`
// chooses its place. An object for whose tag `tagMayHoldPointers` is false goes to the old generation at once and is
// *pinned*, which means that it is never moved. Any other goes to the nursery if it is small enough, and otherwise to
// the young large-object space, the *YLOS*: memory of the old generation in which objects are never moved but are
// collected as young ones. A large String or Bytes can also be split, by `allocLargeString` and its neighbours, into
// a small header object in the nursery and a *body* outside it that has no header and is never moved.
//
// The second is that bytes allocated outside the nursery do not fill it, so by themselves they would never cause a
// minor collection, and minor collections are what frees dead bodies and dead YLOS objects early. Those bytes, except
// the ones from `allocatePermanent`, are counted as a *debt* since the last minor collection. When the debt reaches
// `directAllocBudget`, unless that is 0, the nursery is made to refuse its next allocation, so that a minor
// collection can run.
//
// When the nursery has no room for an object, `allocate` goes through a fixed series of attempts. It runs a minor
// collection and tries again. If the survivors leave too little room below the point at which the next collection
// becomes due, it tries again with that point ignored. Last, for a large object, it tries the YLOS. If that fails
// too, it prints a message and aborts the process. The other functions that collect to make room have series of their
// own, which end in the same way. `allocateFast` and `tryAllocByteBufferNoCollect` never collect, and report the
// failure to their caller instead.
//
// The collection half runs on the mutator, in calls that the mutator makes, so no other thread has to be stopped
// first. A *pause* is the outermost call of `minorGC`, `majorGC` or `majorGCAndShrink`, with any collection nested in
// it. Helper threads may work inside a pause. Between pauses, markers of the old generation and the nursery's *tenure
// job*, which copies survivors into the old generation, may run beside the mutator. `NurserySpace` and `OldGenSpace`
// own those threads. The end of a pause is a *sync point*, which is reported to `Allocator::onGCPauseEnd`.
//
// A major collection takes one of two forms. A *stop-the-world major* marks everything reachable and then begins the
// sweep, in one pause. A *mark cycle* marks what was reachable when it began. Its first pause is *t0*. Each later
// minor collection ends with one step of the cycle, until the *handoff* ends the mark and begins the sweep. In a
// cycle with no steps, as when incremental marking is off, t0 and the handoff are in one pause. `OldGenSpace`
// describes the cycle, and this component decides when each part of it runs. A trigger found at the end of a minor
// collection starts a mark cycle if incremental marking is on or there is more than one mark thread, and otherwise
// runs a stop-the-world major. Every other major is a stop-the-world one: after a failed allocation, on request, or
// from `collectAtSafepoint`. It first finishes any cycle that is running, because a cycle keeps what died after its
// t0.
//
// A collection finds the references in compiled code's stack frames by a *stack walk*, which looks up each frame's
// return address in the stack map (`StackMap`). A *host* is code outside the program that the runtime calls back. It
// may have frames that the walk cannot cross, and the references beyond them would be missed. So code that calls a
// host can first open a *no-collection region*, inside which a collection aborts the process. Where a collection is
// allowed all the same, the walk starts at the *host boundary*, a point recorded just before the host was called. The
// *walk floor* is a point recorded where the program's code was entered, and a walk that stops before it can be
// recognised as faulty.
//
// The free functions before the class are for writing the header of a newly allocated object. The runtime's other
// allocation code uses them too.

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <unordered_set>
#include "AllocatorCommon.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "StackMapRoots.hpp"
#include "StackUnwind.hpp"
#include "GCStats.hpp"

namespace Elm {

namespace ext {
struct Buffer;   // ExternalBody.hpp
}


class Allocator;

/// Writes the header of a new object of `size` bytes at `hdr` for `tag`, as `initHeaderForTag` describes. It handles
/// every tag, and is the out-of-line part of that function, which code should call instead.
void initHeaderForTagSlow(Header* hdr, Tag tag, size_t size);

/// Prints that `n` slots are too many for one object, naming `where`, and aborts the process, in every build.
///
/// It is for a Custom or Record that is wider than `CUSTOM_MAX_FIELDS` or `RECORD_MAX_FIELDS`, or whose size matches
/// no number of fields. `n` is the number of fields, or, where only the size is known, the number of 8-byte words
/// after the fixed part. `where` must not be null.
[[noreturn]] void ecoFatalWideObject(const char* where, u32 n);

/// Zeroes the header word of a new object at `hdr`. The rest of its `size` bytes keep whatever was there before.
///
/// So the code that makes the object must store every field that a collector would read before anything can collect.
/// For a closure, an array and a list backing that is only the part in use, which `n_values`, `length` and `hd` mark
/// out, so those must be stored as well.
///
/// In an `ECO_HEAP_VALIDATE` build, if the environment variable `ECO_PERSITE_ZERO` starts with `1` when this is first
/// called, all `size` bytes are zeroed instead. Comparing the two behaviours helps to find a store that is missing.
inline void zeroNewObject(Header* hdr, size_t size) {
#if ECO_HEAP_VALIDATE
    static const bool full = []{
        const char* e = std::getenv("ECO_PERSITE_ZERO");
        return e != nullptr && e[0] == '1';
    }();
    if (full) { std::memset(hdr, 0, size); return; }
#endif
    (void)size;
    std::memset(hdr, 0, sizeof(Header));
}

/// Writes the header of a new UTF-8 leaf (`Tag_StringUtf8Leaf`) of `size` bytes at `hdr`, as `initHeaderForTag` does,
/// but does not count the allocation.
///
/// `header.size` becomes an upper bound on the units that `size` bytes can hold, which the caller must replace with
/// the real length. The last 8 bytes are zeroed if `size` is at least 16, so that the hash slot, if the leaf has one,
/// starts empty.
inline void initUtf8LeafHeader(Header* hdr, size_t size) {
    zeroNewObject(hdr, size);
    Header h{};
    h.tag = Tag_StringUtf8Leaf;
    h.size = (size >= 12 && size - 12 >= kStringHashSlotMinUnits)
        ? static_cast<u32>(size - 12)
        : static_cast<u32>(size - sizeof(ElmStringUtf8Leaf));
    if (size >= 16) std::memset(reinterpret_cast<char*>(hdr) + size - 8, 0, 8);
    std::memcpy(hdr, &h, sizeof(Header));
}

/// Returns whether `initHeaderForTag` sets `header.size` to the size in bytes for `tag`. It does so for every tag not
/// listed here, such as those of a list cell, a tuple, a chunk or an array. Many of those need another value there,
/// which the creator must store.
inline bool headerSizeIsBytes(Tag tag) {
    switch (tag) {
        case Tag_String: case Tag_StringSlice: case Tag_StringRope: case Tag_StringUtf8View:
        case Tag_StringUtf8Leaf: case Tag_Hashed: case Tag_Tensor: case Tag_Custom: case Tag_Record:
        case Tag_DynRecord: case Tag_FieldGroup: case Tag_Closure:
            return false;
        default:
            return true;
    }
}

/// Writes the header of a new object at `hdr` for `tag`. `size` is the size of the whole object in bytes, a multiple
/// of 8.
///
/// The payload is left as `zeroNewObject` leaves it, except for the words named below. The tag, `header.size` and,
/// for a Custom or Record, the number of extension kind words in `header.unboxed` are set, and the other header
/// fields are 0. What `header.size` holds depends on `tag`:
///
/// - a flat String or UTF-8 leaf: an upper bound on the units that fit, which the caller must replace with the real
///   length. The last 8 bytes are zeroed if `size` is at least 16, so that a hash slot starts empty;
/// - a string slice, rope or UTF-8 view: 0, which the caller must replace with the length in UTF-16 units;
/// - a hashed wrapper (`Tag_Hashed`): 0, which is final;
/// - a tensor: the number of 8-byte words after the fixed part;
/// - a Custom or Record: the number of fields. The extension kind words are zeroed. If the size fits only an object
///   with a hash slot, that slot is zeroed too and `kHashSlotFlag` is set;
/// - a dynamic record or closure: the number of 8-byte words after the fixed part;
/// - a field group: the number of entries that fit;
/// - any other tag: `size` itself, as `headerSizeIsBytes` says.
///
/// A Custom's or Record's fields are worked out from `size` alone, so an object with a hash slot can come out with
/// one field too many. Whoever allocates one must write its header again. `ecoFatalWideObject` is called for a size
/// that fits no number of fields, with or without a hash slot, or that gives too many.
///
/// In statistics builds the allocation is counted by tag while the allocation census is on.
inline void initHeaderForTag(Header* hdr, Tag tag, size_t size) {
    if (tag == Tag_StringUtf8Leaf) {
        initUtf8LeafHeader(hdr, size);
        GC_STATS_TLH_RECORD_ALLOC(size, tag);
        return;
    }
    if (headerSizeIsBytes(tag)) {
        zeroNewObject(hdr, size);
        Header h{};
        h.tag = tag;
        h.size = static_cast<u32>(size);
        std::memcpy(hdr, &h, sizeof(Header));
        GC_STATS_TLH_RECORD_ALLOC(size, tag);
        return;
    }
    if (tag == Tag_Custom || tag == Tag_Record) {
        const bool isC = tag == Tag_Custom;
        const u32 W = static_cast<u32>((size - (isC ? sizeof(Custom) : sizeof(Record))) / sizeof(Unboxable));
        if (W <= (isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS)) {
            zeroNewObject(hdr, size);
            Header h{};
            h.tag = tag;
            h.size = W;
            std::memcpy(hdr, &h, sizeof(Header));
            GC_STATS_TLH_RECORD_ALLOC(size, tag);
            return;
        }
    }
    initHeaderForTagSlow(hdr, tag, size);
}

/// Returns the size in bytes of a Custom, when `tag` is `Tag_Custom`, or otherwise of a Record, with `n` fields: the
/// fixed part, the fields, and the extension kind words that `n` fields need. A hash slot is not included.
inline size_t wideByteSize(Tag tag, u32 n) {
    const bool isC = tag == Tag_Custom;
    return (isC ? sizeof(Custom) : sizeof(Record))
         + size_t(n + extWords(n, isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS)) * sizeof(Unboxable);
}

/// Writes the header of a new Custom, when `tag` is `Tag_Custom`, or otherwise of a Record, with `n` fields at `hdr`.
/// It is for a caller that knows the number of fields; `initHeaderForTag` works it out from the size.
///
/// `header.size` becomes `n` and `header.unboxed` the number of extension kind words, which are zeroed. The rest is
/// left as `zeroNewObject` leaves it. There must be `wideByteSize(tag, n)` bytes at `hdr`. Calls `ecoFatalWideObject`
/// if `n` is over the limit for the kind of object. The allocation is not counted.
inline void initWideHeader(Header* hdr, Tag tag, u32 n) {
    const bool isC = tag == Tag_Custom;
    const u32 cap = isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS;
    if (n > (isC ? CUSTOM_MAX_FIELDS : RECORD_MAX_FIELDS)) ecoFatalWideObject("alloc", n);
    const u32 k = extWords(n, cap);
    const size_t base = isC ? sizeof(Custom) : sizeof(Record);
    zeroNewObject(hdr, base + size_t(n + k) * sizeof(Unboxable));
    Header h{};
    h.tag = tag;
    h.size = n;
    h.unboxed = k;
    std::memcpy(hdr, &h, sizeof(Header));
    if (k)
        std::memset(reinterpret_cast<char*>(hdr) + base + size_t(n) * sizeof(Unboxable), 0,
                    size_t(k) * sizeof(Unboxable));
}

/// The result of `ThreadLocalHeap::tryAllocByteBufferNoCollect`: a new Bytes value, and the address its bytes are to
/// be written at.
///
/// `bytes` is null when the allocation failed, and `hp` then means nothing. That function says how long `bytes` is
/// good. `hp` is not a root, so it is stale after a collection.
struct NoCollectBytes {
    HPointer hp;
    u8* bytes;
};

/// The heap of one mutator: it allocates the mutator's objects and collects the dead ones.
///
/// `Allocator::initThread` makes the heap, for the thread that calls it. That thread is the only one that may use it,
/// and no lock enforces this. In `ECO_HEAP_VALIDATE` builds the three collection functions abort when another thread
/// calls them, if the owner has been recorded. A heap can be neither copied nor moved. Destroying it finishes any
/// tenure job, on this thread if need be, drops its references to external buffers, which may run their release
/// functions on this thread, and gives its nursery memory back to the `Allocator`. The old-generation memory it still
/// holds stays counted as in use until `Allocator::reset`. Every address in the heap is then invalid.
///
/// The functions that allocate an object of a given size round the size up to a multiple of 8. Unless its comment
/// says otherwise, a function that cannot get the memory it needs prints a message and aborts the process, in every
/// build.
///
/// A function that may collect can move any object in the nursery, and can free any object that no root leads to. So
/// the caller must hold its heap pointers in roots across the call, and must take every raw address again afterwards.
/// Bodies, YLOS objects and old objects are not moved by a collection, but they are freed when nothing leads to them.
class ThreadLocalHeap {
public:
    /// Creates a heap that gets its memory from `parent` and its settings from `config`. Neither may be null
    /// (asserted). Both are kept, and must outlive the heap.
    ///
    /// The initial nursery and old generation are taken from `parent` at once. The process aborts if `parent` has no
    /// nursery slot free. A failure to commit the nursery aborts in region mode, and fails an assertion in semi-space
    /// mode. If the initial old generation cannot be had, the old generation starts empty.
    ///
    /// `nursery_base`, `nursery_size`, `old_gen_base`, `old_gen_initial_size` and `old_gen_max_size` are not used.
    ThreadLocalHeap(Allocator* parent,
                    char* nursery_base, size_t nursery_size,
                    char* old_gen_base, size_t old_gen_initial_size, size_t old_gen_max_size,
                    const HeapConfig* config);

    ~ThreadLocalHeap();

    ThreadLocalHeap(const ThreadLocalHeap&) = delete;
    ThreadLocalHeap& operator=(const ThreadLocalHeap&) = delete;
    ThreadLocalHeap(ThreadLocalHeap&&) = delete;
    ThreadLocalHeap& operator=(ThreadLocalHeap&&) = delete;

    // ========== Allocation ==========

    /// Allocates an object of `size` bytes for `tag` and writes its header with `initHeaderForTag`. May collect.
    ///
    /// A large object goes where `placeLarge` says. Any other goes to the nursery. If the nursery has no room, the
    /// attempts that the file comment describes follow, beginning with a minor collection. A large object placed
    /// outside the nursery causes no minor collection here, but a major one if the old generation has no room for it.
    void* allocate(size_t size, Tag tag);

    /// Allocates `size` bytes in the nursery and returns their address, or null if that is not possible. It never
    /// collects.
    ///
    /// It writes no header. The caller must write one before anything can collect. Null means that the bytes do not
    /// fit below the nursery's limit, which is normally the point at which a minor collection becomes due, or that
    /// `size` is above `NurserySpace::regionLargeCap`, which no collection changes. The caller should then use
    /// `allocateSlow`.
    void* allocateFast(size_t size) {
        size = (size + 7) & ~static_cast<size_t>(7);
        if (__builtin_expect(size > nursery_.regionLargeCap(), 0)) return nullptr;
        return nursery_.allocate(size);
    }

    /// Allocates an object of `size` bytes for `tag` and writes its header, for a caller whose `allocateFast` has
    /// just returned null.
    ///
    /// It differs from `allocate` in one way: it does not try the nursery before the minor collection. So an object
    /// that is meant for the nursery always causes one.
    void* allocateSlow(size_t size, Tag tag);

    /// Allocates `size` bytes in the nursery after a minor collection, for compiled code whose own attempt at the
    /// nursery failed. Always collects.
    ///
    /// It writes no header. The caller must write the whole header word, and store the fields, before anything can
    /// collect. `size` must be below the large-object threshold (asserted). The bytes are never outside the nursery,
    /// so the caller may store young references in them.
    void* allocateSlowRaw(size_t size);

    /// Makes sure that at least `n` bytes can be allocated in the nursery, without allocating them, so that compiled
    /// code can then make several allocations of at most `n` bytes in all without checking each. It collects only if
    /// the room is not there already.
    ///
    /// `n` must be a multiple of 8 and at most 4096 (asserted). The room lasts until it is allocated, a collection
    /// runs, or an allocation outside the nursery brings the debt to `directAllocBudget`, which
    /// `tryAllocByteBufferNoCollect` can do too.
    void ensureNursery(size_t n);

    /// Does what `ensureNursery` does, without its bound on `n`, for runtime code that makes several objects at once.
    void ensureNurseryRoom(size_t n);

    /// Allocates `total` contiguous bytes in the nursery after a minor collection, for a group of objects such as
    /// closures that refer to each other. Always collects. The caller must divide the bytes into objects that fill
    /// them, and write every header, before anything can collect. None of the objects may be larger than
    /// `NurserySpace::regionLargeCap`, which is not checked here.
    ///
    /// The YLOS holds single objects, so a group cannot go there. If the bytes do not fit in the nursery, this prints
    /// a message and aborts, in every build.
    void* allocateRegionSlow(size_t total);

    /// Allocates an object of `size` bytes for `tag` in the old generation and writes its header. It never collects.
    ///
    /// In spite of the name, a major collection frees the object when nothing leads to it, so the caller must root it
    /// to keep it. No collection moves it. The caller must not store in it a reference to a young object, because
    /// nothing would record that reference. The bytes do not count towards the debt. Aborts if the old generation has
    /// no room, without trying a collection.
    void* allocatePermanent(size_t size, Tag tag);

    /// Allocates a String of `length` UTF-16 units copied from `chars`, split into a `Tag_LargeStringHeader` object
    /// in the nursery and a body outside it, and returns the header object. May collect.
    ///
    /// The header object can move, and the body does not. The body lasts for as long as the header object is
    /// reachable, and a later collection frees it. If `chars` is null the body is left unwritten, for the caller to
    /// fill. `chars` is read after the last collection that this call can cause, so it must not point into the
    /// nursery, and if it points anywhere else in the heap, a root must keep that memory alive. `length` must be at
    /// most `UINT32_MAX`, which is not checked.
    ///
    /// If there is no room for the body, it tries again after a minor collection and once more after a major one, and
    /// then aborts in every build. The body counts towards the debt.
    HPointer allocLargeString(const u16* chars, size_t length);

    /// Allocates a Bytes value of `length` bytes copied from `data`, split into a `Tag_LargeByteHeader` object and a
    /// body, and returns the header object. May collect. The rules for `data` and `length`, the further attempts and
    /// the failure are those of `allocLargeString`.
    ///
    /// If `data` is null the body is zeroed, unless `blank` is true. Then the caller must write every byte, and in
    /// `ECO_HEAP_VALIDATE` builds the body is first filled with 0xD8, to show up any byte that was missed. The
    /// collector never reads a body's contents, so an unwritten one does it no harm.
    HPointer allocLargeByteBuffer(const u8* data, size_t length, bool blank = false);

    /// Allocates a large String of `length` UTF-16 units, if `isString`, or otherwise a large Bytes of `length`
    /// bytes, whose contents stay where they are, at `data`. Returns the header object, which has
    /// `kLargeExternalFlag` set. May collect. The limit on `length`, the further attempts and the failure are those
    /// of `allocLargeString`.
    ///
    /// `buf` is what keeps the memory at `data` lent, and must not be null. This call takes over the caller's
    /// reference on it, and the reference is dropped when the value is freed. Until then `data` must stay valid and
    /// its contents unchanged. The contents count towards the debt although they are not in the heap, so that dead
    /// values of this kind cause a minor collection, and are released, as soon as copied ones would be.
    HPointer allocExternalLarge(bool isString, ext::Buffer* buf, const void* data, size_t length);

    /// Allocates a Bytes value of `length` bytes, 1 to `UINT32_MAX` (asserted), without collecting. If that is not
    /// possible, it returns a result whose `bytes` is null.
    ///
    /// The value is one nursery object if its size, header included, is below the large-object threshold, and
    /// otherwise is split as `allocLargeByteBuffer` does it. The bytes are not written. It fails when the nursery has
    /// no room below its limit or the old generation has none for the body. The address of a small value's bytes is
    /// good until the next collection. That of a body is good for as long as the value is reachable.
    NoCollectBytes tryAllocByteBufferNoCollect(size_t length);

private:
    /// Allocates an object of `size` bytes for `tag` in the old generation, pinned, and writes its header. If there
    /// is no room it runs a major collection and tries once more. `size` must be a multiple of 8.
    /// `tagMayHoldPointers` must be false for `tag` (asserted).
    void* allocateLargePinned(size_t size, Tag tag);

    /// Allocates an object of `size` bytes for `tag` in the YLOS and writes its header. If there is no room it runs a
    /// major collection and tries once more. If the next minor collection does not reach the object, it is dead, and
    /// is freed then, or at the handoff if a mark cycle is running.
    ///
    /// It never runs a minor collection, so the address of a nursery object that a root refers to stays usable. A
    /// major collection can still free, in region mode, a nursery survivor that no root leads to. So a reference that
    /// the caller will store in the new object must be rooted across this call.
    void* allocateYoungLarge(size_t size, Tag tag);

    /// Prints that a group of objects of `total` bytes does not fit in the nursery, and aborts.
    [[noreturn]] void regionTooLarge(size_t total);

    /// Adds `bytes`, just allocated outside the nursery, to the debt, which starts again from 0 after each minor
    /// collection. If the debt then reaches a `directAllocBudget` that is not 0, lowers the nursery's limit so that
    /// the next allocation there fails and its caller can collect. It does not collect itself.
    void noteDirectAlloc(size_t bytes);

    /// Prints that a body of `body_size` bytes for a value of kind `kind` could not be allocated after a minor and a
    /// major collection, with the old generation's bytes in use and its cap, and aborts.
    [[noreturn]] void largeBodyExhausted(const char* kind, size_t body_size);
    /// Prints that `size` bytes for `what` could not be allocated, with the old generation's bytes in use and its
    /// cap, and aborts.
    [[noreturn]] void heapExhausted(const char* what, size_t size);

public:

    /// Returns the debt, in bytes, at which a minor collection is asked for, or 0 if
    /// `HeapConfig::direct_alloc_minor_budget` is not positive, which means that debt never asks for one.
    ///
    /// Otherwise it is that fraction of `NurserySpace::minorThresholdBytes`, but no more than a 32nd of the old
    /// generation's cap if there is one, and at least 1. It changes when the nursery grows.
    size_t directAllocBudget() const;
    /// Returns the least number of bytes for which a mark cycle is finished early because of the frees it has put off
    /// (`OldGenSpace::cycleDeferredFinishDue`). It is `HeapConfig::incremental_mark_deferred_floor` times
    /// `directAllocBudget`, or times `NurserySpace::minorThresholdBytes` if that is 0.
    uint64_t deferredFinishFloor() const;

    // ========== Garbage Collection ==========

    /// Runs a minor collection, and then whatever work on the old generation it makes due.
    ///
    /// If a mark cycle is running, that work is the cycle's next step, which may end it. Otherwise, if a trigger of
    /// the old generation holds, it starts a mark cycle or runs a stop-the-world major, as the file comment says. In
    /// region mode the tenure job of an earlier minor is merged first, and the job of this one is started last.
    ///
    /// Aborts in a no-collection region.
    void minorGC();

    /// Runs a stop-the-world major collection. `reason` is recorded in the statistics and changes nothing else.
    ///
    /// It first merges any tenure job and finishes any mark cycle. It then marks from every root, frees what it can
    /// at once, and leaves the rest of the sweep to be done as the program allocates (`OldGenSpace`). In region mode
    /// it also turns nursery survivors that it did not reach into fillers, because the old objects they refer to may
    /// be gone. `NurserySpace::zapDeadAfterMajor` says which ones it leaves alone. The address of a nursery object
    /// that a root refers to stays usable.
    ///
    /// Aborts in a no-collection region.
    void majorGC(GCStats::MajorReason reason = GCStats::MajorReason::Forced);

    /// What one `majorGCAndShrink` did: the time of each of its parts, in nanoseconds, and the memory it gave back.
    struct ReleaseTimings {
        uint64_t gc_ns = 0, sweep_ns = 0, shrink_ns = 0;
        size_t shrink_released = 0;   ///< The fall, in bytes, of the old-generation bytes in use during the shrink.
    };

    /// Runs a stop-the-world major collection, finishes its sweep, and gives empty old-generation memory back to the
    /// `Allocator` down to a floor, all in one pause. Returns what each part took.
    ///
    /// Pages given back may still be resident afterwards: the pause's sync point comes after the shrink, and
    /// discarding the pages is left to the caller. Aborts inside a pause and in a no-collection region.
    ReleaseTimings majorGCAndShrink();

    // ========== Accessors ==========

    /// Where an allocation of at least the large-object threshold goes.
    ///
    /// `Nursery` is the nursery, as for a small object. `Ylos` is the young large-object space. `PointerFree` is the
    /// old generation, pinned, for a tag for which `tagMayHoldPointers` is false. `Region` is a group of objects from
    /// `allocateRegionSlow`, which goes to the nursery; `placeLargeFor` never returns it. `noteLargeAlloc` indexes a
    /// table with the values, so their order matters.
    enum class LargePlacement : uint8_t { Nursery, Ylos, Region, PointerFree };

    /// Records that a large allocation of `size` bytes with `tag` is about to be tried in `where`. One that is then
    /// tried in a second place is recorded again. In statistics builds it is counted.
    ///
    /// In `ECO_HEAP_VALIDATE` builds the environment variable `ECO_LARGE_PTR_TRACE`, read once, can also have it
    /// logged. With the value `1`, a line and a backtrace go to stderr. Any other value that is not empty names a
    /// file to which a line is appended.
    void noteLargeAlloc(LargePlacement where, size_t size, uint32_t tag);

    /// Returns where a large allocation of `size` bytes with `tag` goes, for a nursery whose capacity is
    /// `nursery_capacity` bytes.
    ///
    /// It is `PointerFree` if `tagMayHoldPointers` is false for `tag`. Otherwise it is `Nursery` if `size` is within
    /// a cap, and `Ylos` if not. The cap is the smallest of `nursery_capacity / cfg.large_ptr_nursery_divisor`,
    /// `cfg.large_ptr_nursery_max_size` unless that is 0, and `region_cap`. A divisor of 0 means `Ylos` whatever the
    /// size. The answer depends only on the arguments, not on any heap.
    static LargePlacement placeLargeFor(size_t size, uint32_t tag,
                                        size_t nursery_capacity,
                                        const HeapConfig& cfg,
                                        size_t region_cap = SIZE_MAX) {
        if (!tagMayHoldPointers(tag)) return LargePlacement::PointerFree;
        if (cfg.large_ptr_nursery_divisor == 0) return LargePlacement::Ylos;
        size_t cap = nursery_capacity / cfg.large_ptr_nursery_divisor;
        if (cfg.large_ptr_nursery_max_size != 0)
            cap = std::min(cap, cfg.large_ptr_nursery_max_size);
        cap = std::min(cap, region_cap);
        return size <= cap ? LargePlacement::Nursery : LargePlacement::Ylos;
    }
    /// Returns where this heap puts a large allocation of `size` bytes with `tag`, as `placeLargeFor` decides from
    /// the nursery's present capacity. An object larger than the old generation's largest size class is kept out of
    /// the nursery, so that any object placed there can be promoted into a cell of a size class.
    LargePlacement placeLarge(size_t size, uint32_t tag) const {
        return placeLargeFor(size, tag, nursery_.capacityBytes(), *config_,
                             std::min(nursery_.regionLargeCap(),
                                      old_gen_.largestUniformClassBytes()));
    }

    /// Returns whether a mark cycle is running, from its t0 until its handoff.
    bool markCycleActive() const { return old_gen_.cycleActive(); }

    // Switches for tests. All but `test_force_major_trigger_` leave out something that the collector needs, as
    // negative controls.

    /// Whether t0 leaves out the objects in the nursery, and so the old objects that only they refer to.
    bool test_snapshot_skip_young_walk_ = false;
    /// Whether t0 leaves out the roots that external root scanners report.
    bool test_snapshot_skip_external_ = false;
    /// Whether the next minor collection that has no running mark cycle to step acts as if a major trigger held. It
    /// is then cleared.
    bool test_force_major_trigger_ = false;
    /// Whether a stack walk ignores the host boundary, and so starts at the collector's own frame even inside a host
    /// callback.
    bool test_walk_ignores_boundary_ = false;

    /// Returns whether the heap is inside a pause.
    bool inPause() const { return pause_depth_ > 0; }

    /// Opens a no-collection region, inside which a collection that starts aborts the process. Regions nest. Each
    /// call must be matched by one of `exitNoCollect`, which `NoCollectScope` (Allocator.hpp) sees to.
    void enterNoCollect() { ++no_collect_depth_; }
    /// Closes the innermost no-collection region. There must be one open; that is not checked.
    void exitNoCollect() { --no_collect_depth_; }
    /// Returns whether a no-collection region is open.
    bool inNoCollect() const { return no_collect_depth_ > 0; }
    /// Returns how many no-collection regions are open.
    int noCollectDepth() const { return no_collect_depth_; }
    /// Sets the number of open no-collection regions to `depth`. It is for `AllowCollectScope` (Allocator.hpp), which
    /// sets it to 0 for one call and then puts it back.
    void setNoCollectDepth(int depth) { no_collect_depth_ = depth; }

    /// Returns the host boundary, or null when there is none: the registers of the function that called the host
    /// callback now running, or of the outermost one if they are nested.
    ///
    /// While it is set, a stack walk starts there and not at the collector's own frame. The host's frames, which the
    /// walk may be unable to cross, are thereby left out, along with the runtime's own frames between them and the
    /// collector. So any heap pointer in those must be rooted in another way. The pointer is good until that function
    /// clears the boundary.
    StackUnwind::Context* hostBoundary() const { return host_boundary_; }
    /// Sets the host boundary to `ctx`, or clears it if `ctx` is null. `ctx` is kept. The function that captured it
    /// must not return before the boundary is cleared.
    void setHostBoundary(StackUnwind::Context* ctx) { host_boundary_ = ctx; }
    /// Sets the walk floor to `floor`, an address in a stack frame that was entered before any compiled code a walk
    /// must cover, or to 0 for none.
    ///
    /// A stack walk that has a floor stops before the first frame whose stack pointer is above it. Only the walks
    /// that `StackUnwind` makes in Fast mode, and all those of check mode (`checkStackWalkHere`), are given it. If
    /// such a walk runs out of frames or of unwind information before it reaches the floor, the process aborts,
    /// because roots may have been missed. The frame that holds the address must have a caller, and the floor must be
    /// cleared before that frame returns.
    void setStackWalkFloor(uintptr_t floor) { stack_walk_floor_ = floor; }
    /// Returns the walk floor, or 0 if there is none.
    uintptr_t stackWalkFloor() const { return stack_walk_floor_; }
    /// Checks that the calling thread's stack can be walked correctly from here, when *check mode* is on, and
    /// otherwise does nothing. The thread must be the mutator.
    ///
    /// Check mode is on in `ECO_HEAP_VALIDATE` builds, and otherwise if the environment variable `ECO_GC_WALK_CHECK`
    /// was neither empty nor `0` when it was first read. The stack is walked twice, once with each value of
    /// `StackUnwind::Cursor::Walk`, which says where the two are the same. The process aborts, naming `where`, if the
    /// two find different frames of compiled code or end differently, or if one ends in a way that
    /// `StackWalkCheck::classifyWalkEnd` does not accept. `where` must not be null.
    ///
    /// It reads no heap pointer from the stack, allocates nothing on the Elm heap, and never collects.
    void checkStackWalkHere(const char* where);
    /// Returns how many no-collection regions were open when the running host callback began, its own included, or -1
    /// outside one. `AllowCollectScope` (Allocator.hpp) allows a collection only while exactly that many are open, so
    /// a region opened later inside the callback still forbids it.
    int allowedDepth() const { return allowed_depth_; }
    /// Sets the depth that `allowedDepth` returns.
    void setAllowedDepth(int depth) { allowed_depth_ = depth; }

    /// Returns the roots that collections start from, apart from those a stack walk finds. The reference is good for
    /// the life of the heap.
    RootSet& getRootSet() { return nursery_.getRootSet(); }

    /// Returns the stack slots that the last stack walk kept as roots. The reference is good for the life of the
    /// heap, but the slots only for the pause in which they were found. For the collector only.
    StackMapRoots& getStackMapRoots() { return stack_map_roots_; }
    /// Returns the stack slots that the last stack walk kept as roots, as the other overload does.
    const StackMapRoots& getStackMapRoots() const { return stack_map_roots_; }

    /// Returns the nursery. The reference is good for the life of the heap.
    NurserySpace& getNursery() { return nursery_; }

    /// Returns the old generation. The reference is good for the life of the heap.
    OldGenSpace& getOldGen() { return old_gen_; }

    /// Returns the allocator that the heap was created with, which outlives the heap.
    Allocator* getParent() { return parent_; }

    /// Returns the settings that the heap was created with, which outlive the heap.
    const HeapConfig* getConfig() const { return config_; }

    // ========== Diagnostics ==========

    /// Returns whether `collectAtSafepoint` would collect.
    bool shouldCollectAtSafepoint() const;

    /// Collects if a collection is due: a minor one if `isNurseryNearFull` holds for
    /// `HeapConfig::nursery_gc_threshold`, otherwise a stop-the-world major if a trigger of the old generation holds.
    /// No trigger holds while a mark cycle runs.
    void collectAtSafepoint();

    /// Returns whether the objects in the nursery, fillers left out, fill at least the fraction `threshold` of
    /// `NurserySpace::capacityBytes`. `NurserySpace::objectBytesAllocated` says which objects count in region mode.
    bool isNurseryNearFull(float threshold) const;

    /// Returns whether `ptr` lies in the nursery's address range, whether or not an object, or even usable memory, is
    /// there. `ptr` may be any address.
    bool isInNursery(void* ptr) const { return nursery_.contains(ptr); }

    /// Returns whether `ptr` lies in the address range of the old generation, which also holds YLOS objects and
    /// bodies. That does not mean that an object is there. `ptr` may be any address.
    bool isInOldGen(void* ptr) const { return old_gen_.contains(ptr); }

    /// Returns the bytes allocated in the old generation, as `OldGenSpace::getAllocatedBytes` counts them.
    size_t getOldGenAllocatedBytes() const { return old_gen_.getAllocatedBytes(); }

#if ECO_HEAP_VALIDATE
    /// The thread that the heap belongs to, which whoever makes the heap must set. While it is the default id,
    /// `assertOwner` accepts any thread.
    std::thread::id owner_;
    /// Prints a message that names `where` and aborts, if `owner_` is set and is not the calling thread.
    void assertOwner(const char* where) const;

    /// Aborts if `ptr`, which must be an address in the nursery, is not in a part of it that holds objects.
    void debugAssertValidNurseryPointer(void* ptr) {
        nursery_.debugAssertValidNurseryPointer(ptr);
    }
#endif

#if ENABLE_GC_STATS
    /// Returns the heap's own statistics, for update. The nursery and the old generation keep theirs apart. The
    /// reference is good for the life of the heap.
    GCStats& getStats() { return stats_; }
    /// Returns the heap's own statistics, as the other overload does.
    const GCStats& getStats() const { return stats_; }
#endif

private:
    Allocator* parent_;           ///< Not owned. Never null, and must outlive the heap.
    const HeapConfig* config_;    ///< Not owned. Never null, and must outlive the heap.
    NurserySpace nursery_;
    OldGenSpace old_gen_;
    StackMapRoots stack_map_roots_;
    bool force_gc_ = false;       ///< Makes `shouldCollectAtSafepoint` return true. Nothing sets it.
    /// How many calls of `minorGC`, `majorGC` and `majorGCAndShrink` are running, one inside another. The pause ends
    /// when it returns to 0.
    int pause_depth_ = 0;
    /// How many no-collection regions are open, or 0 while an `AllowCollectScope` has lifted them.
    int no_collect_depth_ = 0;
    StackUnwind::Context* host_boundary_ = nullptr;   ///< See `hostBoundary`. Not owned.
    uintptr_t stack_walk_floor_ = 0;                  ///< See `setStackWalkFloor`.
    StackUnwind::StackBounds stack_bounds_;           ///< Valid once `stack_bounds_known_` is true.
    bool stack_bounds_known_ = false;
    /// Returns the bounds of the calling thread's stack, which must be the mutator's. They are read once and kept.
    /// Aborts if they cannot be read. The reference is good for the life of the heap.
    const StackUnwind::StackBounds& stackBoundsForWalk();
    int allowed_depth_ = -1;                          ///< See `allowedDepth`.
    bool pause_had_major_ = false;   ///< Whether the current pause ran a stop-the-world major or a handoff.

    /// Calls `f(slot, kind)` on every root apart from the long-lived and the JIT roots of `root_set`. `slot` is an
    /// `HPointer&`. `kind` is an int: 0 for a slot that the last stack walk found, 1 for one that runtime code
    /// registered on its shadow stacks, and 2 for a word that an external root scanner reports.
    ///
    /// For kind 2, `slot` is a copy that lasts only for the call, so a change to it is lost.
    template <typename F> void forEachMajorRoot(RootSet& root_set, F&& f);
    /// Returns whether a trigger found at the end of a minor collection starts a mark cycle and not a stop-the-world
    /// major. It does when incremental marking is on. It also does when there is more than one mark thread, because
    /// only a cycle marks on several threads.
    bool useMarkCycle() const {
        return config_->incremental_mark || old_gen_.markThreads() > 1;
    }
    /// Starts a mark cycle, recording `reason` in the statistics, and does its t0 work. If the cycle has no steps, as
    /// when incremental marking is off, also finishes it before returning. It must be called just after a minor
    /// collection, in the same pause, with no cycle running.
    void startMarkCycle(GCStats::MajorReason reason);
    /// Does the running cycle's part of a minor collection's end. If the mark is done, that is the handoff. If the
    /// old generation is close to its cap, or the cycle has put off too many frees (`deferredFinishFloor`), it is the
    /// rest of the mark and the handoff. Otherwise it is one step of marking.
    void stepMarkCycle();
    /// Finishes the running cycle in this pause: does the rest of its mark, if there is any, and then the handoff.
    /// `why` is recorded in the statistics.
    void finishMarkCycleNow(OldGenSpace::CycleFinish why);
    /// Does the handoff of the running cycle, whose mark must be done, and records the whole cycle in the statistics
    /// as one major collection that ended because of `why`.
    void completeMarkCycle(OldGenSpace::CycleFinish why);
    /// Records, for the pause log, that this pause did cycle work: t0 if `what` is 0, a step if 1, a handoff
    /// otherwise. Does nothing in a build without the phase timers.
    void notePauseCycleWork(int what);
    uint64_t cycle_t0_wall_ns_ = 0;   ///< The steady clock's time, in nanoseconds, when the running cycle began.
    uint64_t cycle_mark_ns_ = 0;      ///< The time charged to the running cycle for t0 and for marking in pauses.
    uint64_t cycle_inpause_ns_ = 0;   ///< As `cycle_mark_ns_`, with the time of the handoff.
#if ECO_HEAP_VALIDATE
    /// Returns the address of everything in the old generation that the roots lead to, found without the mark bits.
    /// Sets `*complete` to whether the search was finished. It is given up, with what it has found so far returned,
    /// once it has seen more than five million objects. `complete` must not be null.
    std::vector<void*> traceOldReachableForValidation(bool* complete);
#endif
    friend struct PauseEndHook;

    /// See `gcEpoch`. Only the owning thread uses it, so it is not atomic.
    uint64_t gc_epoch_ = 0;

public:
    /// Returns how many collection calls (`minorGC`, `majorGC`, `majorGCAndShrink`) this heap has begun, nested ones
    /// included. A collection may have moved or freed objects since the number was lower, so code that keeps an
    /// address into the heap can compare it to learn whether the address may be stale.
    uint64_t gcEpoch() const { return gc_epoch_; }

private:

    /// The debt: the bytes allocated outside the nursery since the minor collection with number `direct_debt_seq_`.
    /// If the nursery's number has moved on, the figure is out of date, and `noteDirectAlloc` starts again from 0.
    size_t direct_debt_bytes_ = 0;
    uint64_t direct_debt_seq_ = 0;

#if ENABLE_GC_STATS
    GCStats stats_;

#if ENABLE_GC_PHASE_TIMERS
    // The pause being timed
    /// How many timed collection calls are running, one inside another.
    int      gc_depth_ = 0;
    /// When the outermost call began, in nanoseconds since the process started.
    uint64_t pause_start_ns_ = 0;
    bool     pause_saw_minor_ = false;
    bool     pause_saw_major_ = false;
    bool     pause_saw_t0_ = false;
    bool     pause_saw_slice_ = false;
    bool     pause_saw_handoff_ = false;
    uint64_t pause_cpu_start_ns_ = 0;     ///< The mutator's CPU time when the pause began.
    friend struct GCPauseScope;

    /// Records, in the statistics and in the event log if that is on, a pause that began at `start_ns`, in
    /// nanoseconds since the process started, and took `dur_ns`. `kind` is 0 for a minor, 1 for a minor with a
    /// stop-the-world major, 2 for a major alone, 3 for a minor with a t0, 4 for a minor with a cycle step, and 5 for
    /// a minor with a handoff.
    void recordPause(uint64_t start_ns, uint64_t dur_ns, uint8_t kind);

    /// Sets the pause length of `rec`, which holds the phase times of the minor collection just run, to the time
    /// since its start, and records it in the statistics and in the event log if that is on. Any major work that
    /// follows in the pause is not included.
    void recordMinorPhases(MinorGCRecord& rec);
#endif
#endif

    /// Returns the long-lived roots. The reference is to the root set's own set, which changes as roots are added and
    /// removed.
    const std::unordered_set<HPointer*>& collectRoots();

    /// What one stack walk saw: the frames visited, those with a stack-map record, and the slots kept as roots.
    struct StackWalkCounts {
        uint64_t frames_walked = 0;
        uint64_t frames_matched = 0;
        uint64_t slots = 0;
    };
    /// Finds the references in the calling thread's stack frames, by a stack walk, and makes their slots the heap's
    /// stack-map roots in place of those of the last walk. Returns the counts of the walk.
    ///
    /// A slot is kept only if the stack map lists it for the return address of its frame and it holds an address in
    /// the heap. Null and embedded constants are left out. The slots are not added to the `RootSet`. If the stack map
    /// holds no records, nothing is walked, the roots of the last walk are left in place, and the counts are 0.
    ///
    /// Aborts if the walk ends in a way that `StackWalkCheck::classifyWalkEnd` does not accept, and in check mode
    /// (`checkStackWalkHere`) if a second walk differs.
    StackWalkCounts collectStackRootsFromStackMap();
};

/// Calls `ThreadLocalHeap::checkStackWalkHere` on the calling thread's heap. Does nothing when check mode is off or
/// when the thread has no heap. It is a free function so that JIT code's resolver need not name the `Allocator`.
void checkStackWalkHereIfMutator(const char* where);

} // namespace Elm

#endif // ECO_THREAD_LOCAL_HEAP_H
