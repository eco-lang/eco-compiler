#ifndef ECO_ALLOCATOR_H
#define ECO_ALLOCATOR_H

// A compiled Elm program needs one heap whose every address fits in an `HPointer` word, and this component is the
// process-wide owner of that heap's address space and of the heap of the thread that runs Elm code.
//
// Three facts shape it.
//
// The first is that an `HPointer` to a heap object holds the object's address in its low 43 bits, so the whole
// heap must lie below 2^43 (`HPOINTER_ADDRESS_LIMIT`; `Heap.hpp` states the encoding, and what the bits above
// may hold). `initialize` therefore reserves one range of `max_heap_size` bytes below that limit, without
// committing it, and every address the collector manages lies in it. The range is split once: the old
// generation gets [base, base + `nursery_offset`) and the nursery region the top
// `HeapConfig::nurseryRegionBytes()` bytes. The first `initialize` in a process decides the reservation and the
// split, and nothing moves them afterwards; a `reset` rebuilds only what is laid out inside them.
//
// The second is that a process has one *mutator*: one thread that runs Elm code, allocates and starts every
// collection. Its heap is a `ThreadLocalHeap`, created by `initThread` and destroyed by `cleanupThread`, and the
// allocation and collection calls here pass straight to the calling thread's heap. `initThread` aborts when
// another thread's heap is still live. The exceptions are a harness that has called
// `allowMultipleMutators(true)`, mutators that follow one another (one cleans up, then the next starts), and a
// forked child, where only the forking thread's heap counts as live. Collection work also runs on other threads,
// and those that promote objects in parallel during a pause call the old-generation block supply below.
//
// The third is that the address space is shared even though a heap's spaces are not. The nursery region and the
// old-generation range are handed out from here, under `thread_mutex_`, to whichever heap asks:
//
// - The nursery region is cut into *slots*, and a heap holds one slot. In the region layout (`nursery_regions` =
//   1, which is what the default configuration resolves to) a slot is a run of equal extents at a power-of-two
//   stride (a `NurserySliceSet`). In the semi-space layout (`nursery_regions` = 0) each half of the region is cut
//   into equal slices, and a slot is the low and the high slice at one index, giving the heap two contiguous
//   semi-spaces (a `NurserySlicePair`). Either way a slot keeps its *retained commit*, the bytes from the start
//   of each of its extents that have ever been committed, after it is released, so that the next heap to take it
//   does not commit those pages again.
// - The old generation takes its memory as blocks. A block comes from a list of extents released earlier, or else
//   from a bump pointer, `old_gen_committed`, which only a `reset` lowers. A release does not lower it, because a
//   fresh block is committed at a fixed address, and committing over a block that is still in use would destroy
//   live data. So there are two figures for the old generation: the bytes *in use* (acquired minus released),
//   which some collection triggers read, and the *high-water mark* of the bump, whose hard limit is
//   `nursery_offset`.
//
// When `gc_thread_mode` is 1 or 2, a `gc::PageWork` puts off discarding the pages of released extents, and
// commits a window of pages ahead of the bump and has them faulted in. The configuration can turn either off,
// and the window is not used where the system cannot fault pages in on request. The discarding and the
// faulting-in are normally helper jobs, which run on helper threads in mode 2 and on the thread that posts them
// in mode 1; `collectMajorAndRelease` and `reset` discard what is still pending on the calling thread. Its
// clock is the *sync point*, the end of the outermost collection pause, which `onGCPauseEnd` reports.
//
// What a caller of the public functions may rely on:
//
// - *Threads.* The allocation, collection and root-set calls act on the calling thread's heap, so they are for
//   the mutator. No public function needs a lock to be held, but `dumpHeapState`, `pageWork` and the commit
//   figures read shared state without one, so no other thread may be changing the block supply or the nursery
//   slots meanwhile, unless the caller holds `thread_mutex_`.
// - *Collections.* These may collect: `allocate`, `allocateSlow`, `allocateSlowRaw`, `ensureNursery`,
//   `allocateRegionSlow`, `allocLargeString`, `allocLargeByteBuffer`, `allocExternalLarge`, and the calls whose
//   names say so. These never do: `resolve`, `resolveFast`, `wrap`, `allocateFast`, `allocatePermanent`,
//   `tryAllocByteBufferNoCollect` and the queries. A collection that starts inside a `NoCollectScope` aborts the
//   process, unless an `AllowCollectScope` has lifted it.
// - *Lifetimes.* A collection may move any nursery object, and may free any heap object that no root reaches. So
//   unless a declaration below promises longer, treat a raw address or an `HPointer` in an ordinary variable as
//   stale after a call that may collect. An `HPointer` registered as a root is updated by the collection
//   (`RootSet.hpp`, `HeapHelpers.hpp`). An embedded constant never goes stale.
//
// `thread_mutex_` is recursive, because the block supply calls itself. It is taken by the block and slot calls,
// by `initThread`, `cleanupThread`, `reset`, the destructor, `allowMultipleMutators`, `drainHelperWork`, the
// explicit collections and `getCombinedStats`, and at each sync point when there is page work. A holder may wait
// for a helper job, and helper jobs never take it. A heap is destroyed with it released, because destroying a
// heap joins GC threads whose own locks come before `thread_mutex_` in the process lock order: the gangs' locks,
// then `thread_mutex_`, then the census mutexes, then the helper pool's. A `fork` takes them in that order
// (`GCFork.hpp`), and a fork from a thread that holds `thread_mutex_` is not supported.

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include "AllocatorCommon.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "RootSet.hpp"
#include "GCStats.hpp"
#include "GCReport.hpp"

namespace Elm {

namespace ext {
struct Buffer;   // ExternalBody.hpp
}
class ThreadLocalHeap;
struct NoCollectBytes;
namespace gc { class PageWork; }

class Allocator;
/// The storage of the one `Allocator`. `Allocator::instance` returns it directly, so that reaching the allocator
/// costs no call and no check of a function-local static.
///
/// It is an ordinary static object, so it must not be used from another file's static initializer, which may run
/// before its constructor, or after static destruction has destroyed it.
extern Allocator g_allocator_storage;

/// The process's heap: the owner of its address reservation, of the old-generation block supply and the nursery
/// slots, and of the `ThreadLocalHeap` of each mutator.
///
/// There is one, `g_allocator_storage`, and code reaches it through `instance`; nothing prevents another being
/// constructed, but nothing here supports one. Construction reserves nothing. `initialize` reserves the address
/// space, and must run before any allocation; `initThread` calls it if nothing has. The allocation and collection
/// calls require `initThread` to have been called on the calling thread first. Destruction waits for the page
/// work's helper jobs, destroys the heaps (a forked child's dead heaps are leaked instead) and releases the
/// reservation, so every heap address is then invalid.
class Allocator {
public:
    /// Returns the process's allocator. The reference is valid until static destruction.
    static inline Allocator &instance() noexcept {
        return g_allocator_storage;
    }

    // ========== Safe Public Pointer API ==========

    /// Returns the address of the object `ptr` refers to, following forward headers to where it now lives.
    ///
    /// `ptr` must refer to an object in the heap, `PermanentSpace` or `SnapshotSpace`, and must not be null or an
    /// embedded constant. For a value that may be a constant, use `alloc::resolveOrNull` (HeapHelpers.hpp). A
    /// constant fails an assertion; a build without assertions reads memory at an address that is not an
    /// object's. `ECO_HEAP_VALIDATE` builds also check that the address is in one of the three spaces and, if it
    /// is in the calling thread's nursery, that it is not in a free part of it.
    ///
    /// The result is never null, so a null test of it is dead code. The file comment says how long an address
    /// stays good. This call takes no lock and never collects.
    ///
    /// Outside a collection, a word that is not stale already holds the object's own address, except during a
    /// compaction, which only unit tests start. A forward header left where a moved object was does not make a
    /// stale word safe to resolve, because that memory may have been reused.
    void* resolve(HPointer ptr);

    /// Returns the address of the object `ptr` refers to, as `resolve` does and with the same requirements,
    /// inline.
    ///
    /// When the object's header is not a forward header this is the address in the low 43 bits of the word;
    /// otherwise it calls `resolve`. In `ECO_HEAP_VALIDATE` builds it always calls `resolve`, so that every
    /// caller gets its checks.
    static inline void* resolveFast(HPointer ptr) {
#if ECO_HEAP_VALIDATE
        return Allocator::instance().resolve(ptr);
#else
        void* obj = fromPointerRaw(ptr);
        if (__builtin_expect(getHeader(obj)->tag == Tag_Forward, 0))
            return Allocator::instance().resolve(ptr);
        return obj;
#endif
    }

    /// Returns the `HPointer` for the object at `obj`, which is the address as a word. The word has no
    /// constructor index or view bit, so it can differ from the word `obj` was resolved from; `retarget`
    /// (`Heap.hpp`) makes one that keeps them. Never collects.
    ///
    /// `obj` must be non-null, 8-byte aligned and inside the heap, `PermanentSpace` or `SnapshotSpace`.
    /// `ECO_HEAP_VALIDATE` builds check all of this; other builds with assertions check only the alignment and that
    /// the address is below 2^43. The word is not rooted, so it is stale after a call that may collect, unless the
    /// caller has rooted it.
    HPointer wrap(void* obj) {
#if ECO_HEAP_VALIDATE
        wrapCheck(obj);
#endif
        return toPointerRaw(obj);
    }

    /// Asserts what `wrap` requires of `obj`.
    void wrapCheck(void* obj);

    // ========== Lifecycle ==========

    /// Reserves the heap's address space and adopts `environmentConfig(config)` as the configuration.
    ///
    /// Once a call has succeeded, later ones leave the heap and its configuration alone, whatever `config` says;
    /// only `reset` reconfigures. Throws what `environmentConfig` throws for an invalid configuration,
    /// `std::invalid_argument` for a `max_heap_size` above the `HPointer` address limit, and `std::bad_alloc` if
    /// the reservation fails. No part of the heap is committed. In `gc_thread_mode` 1 or 2 it also configures the
    /// GC helper pool. The first call that gets past `environmentConfig` builds the shared one-character ASCII
    /// Strings in `PermanentSpace`.
    ///
    /// Nothing serialises two calls, so two threads must not make the first call at once. Call it with no
    /// runtime lock held, because it registers the allocator's fork handlers and takes locks of other
    /// components.
    void initialize(const HeapConfig& config = HeapConfig());
    /// Returns the configuration a process runs with: `base`, overridden by the JSON file `$ECO_HEAP_CONFIG`
    /// names, then by the GC, nursery and tenure environment variables that `applyGcThreadEnv` lists, then
    /// resolved and validated.
    ///
    /// Writes the helper jitter in microseconds from `ECO_GC_HELPER_JITTER_US` to `helper_jitter_us`, 0 when it
    /// is unset. Throws `std::invalid_argument` for an invalid configuration, and may throw what the JSON reader
    /// throws (`HeapConfigJson.hpp`). Changes no state of the allocator.
    static HeapConfig environmentConfig(const HeapConfig& base, uint32_t& helper_jitter_us);

    /// Returns the configuration in force. The reference stays valid while the allocator exists. What it refers
    /// to is written by `initialize` and by a `reset` given a configuration, without synchronising with readers.
    const HeapConfig& getConfig() const { return config_; }

    /// Makes the calling thread the mutator, creating its heap, and initializes the allocator first if nothing
    /// has.
    ///
    /// A thread that already has a heap is left as it is. If another thread's heap is live, this prints a
    /// message and aborts, unless `allowMultipleMutators(true)` is in force. In a forked child only the heap of
    /// the thread that forked counts as live: a call from a thread with no heap drops every other one, even a
    /// heap that another thread created in the child.
    ///
    /// The new heap claims a nursery slot and commits its initial nursery and initial old generation here. Never
    /// collects. Takes `thread_mutex_`, but tests whether the allocator is initialized without it, so if threads
    /// may race here, one of them must have called `initialize` first.
    ///
    /// Aborts if no slot is free, if the old generation's metadata cannot be reserved, or if the initial nursery
    /// cannot be committed, which in the semi-space layout is only asserted. If the initial old generation cannot
    /// be committed, the heap starts without it. Throws `std::bad_alloc` if the root stacks cannot be mapped, and
    /// what `initialize` throws when it calls it.
    void initThread();

    /// Lets `initThread` create a heap while another is live, when `on` is true. For benchmark and test harnesses
    /// only.
    ///
    /// Two live heaps share the block supply, the released-extent list and the page work, so what one heap's
    /// collections do then depends on the other heap too. `reset` turns it off. May be called on any thread;
    /// takes `thread_mutex_`.
    void allowMultipleMutators(bool on) {
        std::lock_guard<std::recursive_mutex> l(thread_mutex_);
        multi_mutator_opt_in_ = on;
    }

    /// Destroys the calling thread's heap, after finishing its last tenure job and, in statistics builds, keeping
    /// its statistics. Does nothing on a thread with no heap.
    ///
    /// Every pointer to the thread's objects, its heap and its root set is invalid afterwards, and
    /// `heapGeneration` does not change to show it. The heap's nursery slot is freed for the next heap, but the
    /// old-generation blocks it still held are not released: they stay counted as in use, and cannot be acquired
    /// again, until a `reset`. The caller must not hold `thread_mutex_` or be inside a collection pause: this
    /// joins the heap's collector threads.
    void cleanupThread();
    /// Finishes the calling thread's last tenure job, stopping or joining its collector, so that the run's
    /// statistics include it. Does nothing on a thread with no heap.
    ///
    /// For the end of a run. The heap stays live and its objects may be read, but references to the objects the
    /// job promoted are left pointing at the old copies, so no collection may run on the heap afterwards. The
    /// caller must not hold `thread_mutex_`.
    void finishTenureForExit();

    // ========== Allocation ==========

    // Each call from here to `tryAllocByteBufferNoCollect` acts on the calling thread's heap, as the
    // `ThreadLocalHeap` function of the same name describes, and requires `initThread` to have been called on the
    // thread (asserted only).
    //
    // The file comment says which calls may collect and how long a returned address or `HPointer` is good. To
    // keep an object across a call that may collect, hold an `HPointer` to it in a root, and take its address
    // again from the root afterwards. A request the heap cannot satisfy aborts the process, except where a call
    // is said to return null.

    /// Allocates an object of `size` bytes with tag `tag` and writes its header. May collect.
    ///
    /// An object of at least `getLargeObjectThreshold()` bytes may be placed outside the nursery, where it does
    /// not move.
    void *allocate(size_t size, Tag tag);

    /// Allocates `size` bytes from the nursery by bumping its pointer. Returns null if they do not fit below the
    /// nursery's limit, normally the point at which a collection is due, or if `size` is above the largest object
    /// the nursery takes (`NurserySpace::regionLargeCap`), which no collection changes. Never collects, and
    /// writes no header: the caller must write one before the next call that may collect.
    void *allocateFast(size_t size);

    /// Allocates an object of `size` bytes with tag `tag` and writes its header, for a caller whose
    /// `allocateFast` returned null. Always runs a minor collection first when the object is for the nursery, and
    /// may collect otherwise.
    void *allocateSlow(size_t size, Tag tag);

    /// Allocates `size` bytes in the nursery for compiled code's inline allocation after its bump failed. Always
    /// collects.
    ///
    /// Writes no header: the caller must write the whole header word before the next call that may collect.
    /// `size` must be below the large-object threshold (asserted).
    void *allocateSlowRaw(size_t size);

    /// Returns the address of the calling thread's nursery bump state, the `{ptr, end}` pair that compiled code
    /// allocates from (`NurserySpace::NurseryBump`). Never collects.
    ///
    /// The address stays the same while the thread's heap lives; only its contents change.
    void *bumpState();

    /// Makes at least `n` bytes free in the nursery's bump range without allocating them, collecting only if they
    /// are not already free, so that allocations totalling at most `n` bytes need no further check.
    ///
    /// `n` must be a multiple of 8 and at most 4096 (asserted). The room lasts until it is allocated, a
    /// collection runs, or an allocation placed outside the nursery makes a collection due, which can happen even
    /// in `tryAllocByteBufferNoCollect`.
    void ensureNursery(size_t n);

    /// Allocates `total` contiguous bytes in the nursery, which the caller divides into several objects and gives
    /// headers. Always collects. The caller must write every header before the next call that may collect.
    void *allocateRegionSlow(size_t total);

    /// Allocates an object of `size` bytes with tag `tag` directly in the old generation and writes its header.
    /// Never collects.
    ///
    /// Despite the name, it is an ordinary old-generation object, which a major collection frees when nothing
    /// refers to it; the caller must root it to keep it. No collection moves it; only a compaction, which only
    /// unit tests start, does. The collector keeps no record of references from old objects to young ones, so
    /// the caller must not store in it a reference to a young object: one in the nursery, or a large object
    /// that `allocate` or `allocateSlow` placed outside it, whose tag may hold pointers (`tagMayHoldPointers`),
    /// and that no collection has yet promoted.
    void *allocatePermanent(size_t size, Tag tag);

    /// Allocates a String of `length` UTF-16 units copied from `chars`, with its body in the old generation,
    /// pinned, and its header object in the nursery. Returns the header object, which may move; the body does
    /// not. May collect.
    ///
    /// `chars` is read after the calls that may collect, so it must not point into a nursery object or a body
    /// that only an unrooted value keeps alive. If it is null the body is left uninitialised for the caller to
    /// fill.
    HPointer allocLargeString(const u16* chars, size_t length);
    /// Allocates a byte buffer of `length` bytes copied from `data`, laid out as `allocLargeString` lays out a
    /// String, with the same rule for `data`. Returns the header object. May collect. A null `data` zeroes the
    /// body, or with `blank` leaves it for the caller to fill completely.
    HPointer allocLargeByteBuffer(const u8* data, size_t length, bool blank = false);
    /// Allocates a large String (`isString`, `length` UTF-16 units) or Bytes (`length` bytes) whose contents stay
    /// at `data`, memory that `buf` keeps lent. Returns the header object. May collect.
    ///
    /// Takes over the caller's reference on `buf`, which must not be null, and drops it when the collector frees
    /// the value or the heap is destroyed. `data` must stay valid, and its contents unchanged, until then.
    HPointer allocExternalLarge(bool isString, ext::Buffer* buf, const void* data, size_t length);
    /// Allocates a Bytes value of `length` bytes (1 to `UINT32_MAX`, asserted) without collecting, and returns it
    /// with the address its bytes are to be written through. When that is impossible without a collection,
    /// returns one whose `bytes` is null.
    ///
    /// The bytes are not initialised. The address is good until the next call that may collect, or, for a value
    /// large enough to have a separate body, for as long as the value is reachable.
    NoCollectBytes tryAllocByteBufferNoCollect(size_t length);

    /// Returns the large-object threshold in bytes: the size from which an allocation takes the large-object
    /// path, as `HeapConfig::large_object_threshold` describes.
    size_t getLargeObjectThreshold() const {
        return config_.large_object_threshold;
    }

    /// Returns a count that rises at every `reset`, and at each `initialize` that finds the allocator
    /// uninitialized.
    ///
    /// A `reset` destroys every heap and root set, so a cache that keeps heap pointers across calls can compare
    /// this value with the one it saw and drop its contents when they differ. `cleanupThread` destroys a heap
    /// without raising it. The count is a plain integer, read without a lock, so no `reset` or first `initialize`
    /// may be running on another thread.
    uint64_t heapGeneration() const { return heap_generation_; }

    /// Returns the calling thread's heap, or null if the thread has none. Any thread may ask.
    ///
    /// The heap lives until this thread's `cleanupThread` or a `reset` on any thread. A `reset` on another thread
    /// does not clear this thread's pointer, so this must not be used after one until the thread has called
    /// `cleanupThread`.
    ThreadLocalHeap* getCurrentThreadHeap() const noexcept { return tl_heap_; }

    // ========== GC helper threads ==========

    /// Reports a sync point: the end of the calling thread's outermost collection pause, with `had_major` true if
    /// the pause ran a major collection or a mark cycle's handoff. For `ThreadLocalHeap` to call.
    ///
    /// Advances the page work's clocks, which may post jobs to the helper pool, commit pages ahead of the bump,
    /// and wait for the oldest job when every job slot is busy. Takes `thread_mutex_`. Does nothing in
    /// `gc_thread_mode` 0. `heap` is not used.
    void onGCPauseEnd(ThreadLocalHeap& heap, bool had_major);

    /// Waits for the page work's helper jobs to finish, leaving released extents whose discard has not been
    /// posted pending. Does nothing in `gc_thread_mode` 0. May be called on any thread; holds `thread_mutex_`
    /// while it waits.
    void drainHelperWork();

    /// Returns the calling thread's nursery capacity in bytes, or 0 if the thread has no heap: that of one
    /// semi-space, or in the region layout of one extent. It rises as the nursery grows.
    size_t nurseryCapacityBytes() const;

    /// Returns the page work, for tests and validation, or null when there is none, as in `gc_thread_mode` 0 and
    /// before `initialize`. The pointer is valid until the next `reset`. A `PageWork` is not synchronised, so use
    /// it only while no other thread can acquire or release blocks.
    gc::PageWork* pageWork() const { return page_work_.get(); }

    /// A hook for tests, null unless a test sets it, called with every range of the old generation about to be
    /// committed: a commit-ahead window, or as much of a fresh block or region as no such window already covers.
    /// It is called on the committing thread with `thread_mutex_` held.
    static void (*commit_observer_for_testing)(char* p, size_t n);

    // ========== Garbage Collection ==========

    /// Runs a minor collection on the calling thread's heap, and any major work that makes due, as
    /// `ThreadLocalHeap::minorGC` describes. The thread must have a heap (asserted).
    void minorGC();

    /// Runs a stop-the-world major collection on the calling thread's heap, as `ThreadLocalHeap::majorGC`
    /// describes. The thread must have a heap (asserted).
    void majorGC();

    // ========== Explicit collections ==========

    /// Runs a major collection, finishes its sweep and shrinks the old generation, then discards every pending
    /// released extent at once, then, on glibc, returns free `malloc` memory to the system. Returns what
    /// happened, measured before and after.
    ///
    /// The calling thread must have a heap and be outside any collection pause; otherwise this prints a message
    /// and aborts. The caller must not hold `thread_mutex_`, which this takes for the discard, waiting for helper
    /// jobs under it, but does not hold across the collection. With `decommit_on_oldgen_release` off nothing is
    /// discarded.
    ///
    /// In the report, the `rss_*` figures, the `*_ns` timings and `trim_result` vary from run to run, so no
    /// decision may be based on them.
    GCReport collectMajorAndRelease();

    /// Runs a minor collection, which may go on to run major ones (`majors_run` says how many), and returns what
    /// happened, measured before and after.
    ///
    /// It has the requirements of `collectMajorAndRelease`, and the same report fields vary from run to run.
    /// There is no forced sweep, shrink, discard or trim, and the timings and trim result for those keep their
    /// defaults.
    GCReport collectMinor();

    // ========== Root Management ==========

    /// Returns the calling thread's root set, calling `initThread` first if the thread has no heap, which makes
    /// it the mutator; that call may throw or abort, as `initThread` describes. For callers that may run before
    /// `initThread`. Never collects. The reference is valid while the thread's heap lives.
    RootSet &getRootSetSlow();

    /// Returns the calling thread's root set. The reference is valid while the thread's heap lives.
    ///
    /// The thread must have a heap; nothing checks it, and on a thread without one the behaviour is undefined.
    /// Use `getRootSetSlow` where that may be so.
    inline RootSet &getRootSet() noexcept;

    // ========== Diagnostics ==========

    /// Returns whether `collectAtSafepoint` would collect: whether the calling thread's nursery has reached its
    /// collection threshold or an old-generation trigger holds. False if the thread has no heap. Never collects.
    bool shouldCollectAtSafepoint();

    /// Runs the collection the calling thread's heap wants at a safepoint, or none if it wants none. The thread
    /// must have a heap (asserted).
    void collectAtSafepoint();

    /// Returns whether the calling thread's nursery has reached the fraction `threshold` of its capacity, as
    /// `ThreadLocalHeap::isNurseryNearFull` measures it; false if the thread has no heap.
    bool isNurseryNearFull(float threshold);

    /// Returns whether `ptr` lies in the address range of the calling thread's nursery; false if the thread has
    /// no heap. It does not say that an object is there.
    bool isInNursery(void *ptr);

    /// Returns whether `ptr` lies in the address range of the calling thread's old generation, gaps between its
    /// blocks included; false if the thread has no heap. Young large objects lie in this range too.
    bool isInOldGen(void *ptr);

    /// Returns whether `ptr` lies anywhere in the reserved heap range, whichever space or heap it is in.
    /// `PermanentSpace` and `SnapshotSpace` are outside the range. Any thread may ask once the allocator is
    /// initialized. Before the first call of `initialize` it is false; after a call that threw, the answer
    /// means nothing until one succeeds.
    bool isInHeap(void *ptr) const {
        char* p = static_cast<char*>(ptr);
        return p >= heap_base && p < heap_base + heap_reserved;
    }

    /// Checks, in `ECO_HEAP_VALIDATE` builds, that `hp` does not point into a free part of the calling thread's
    /// nursery, aborting if it does. Does nothing otherwise.
    ///
    /// `hp` may be any 64-bit value, such as an unboxed Int read as an `HPointer`: an embedded constant, null,
    /// and any address outside the nursery are passed over, and nothing is read through an address before it is
    /// found to be in the nursery. A value that is not a pointer still aborts if its low 43 bits happen to be
    /// an address in a free part of the nursery.
    void validateInNurserySafe(HPointer hp);

    /// Returns the bytes allocated in the calling thread's old generation, as `OldGenSpace::getAllocatedBytes`
    /// counts them, or 0 if the thread has no heap.
    size_t getOldGenAllocatedBytes() const;

    /// Returns the old-generation bytes in use across the process: bytes acquired as blocks and regions, minus
    /// bytes released. Not the commit high-water mark, despite the name; that is `getOldGenCommitHighWaterBytes`.
    ///
    /// Any thread may call it. The read takes no lock and is a relaxed atomic load, so it is safe while another
    /// thread updates the figure.
    size_t getOldGenCommittedBytes() const { return old_gen_in_use_bytes_.load(std::memory_order_relaxed); }
    /// Returns the helper jitter in microseconds (`ECO_GC_HELPER_JITTER_US`, 0 for none), as read at
    /// `initialize`. Tests use it to delay helper work by random amounts.
    uint32_t helperJitterUs() const { return helper_jitter_us_; }

    // The figures below, down to `getNurseryHighCommittedBytes`, are plain integers read without `thread_mutex_`,
    // so they are for a caller that knows no other thread is acquiring memory. All restart at a `reset`.

    /// Returns the highest value `getOldGenCommittedBytes` has reached since the last `reset`.
    size_t getOldGenInUsePeakBytes() const { return old_gen_in_use_peak_; }
    /// Returns the old-generation bump's high-water mark: the bytes from the heap base that have been handed out
    /// at least once since the last `reset`. Pages committed ahead of the bump are not in it. It is at most the
    /// size of the old-generation range.
    size_t getOldGenCommitHighWaterBytes() const { return old_gen_committed; }

    /// Returns the bytes committed since the last `reset` in the low half of the nursery region by the semi-space
    /// layout, plus every byte the region layout commits, which is counted here too.
    size_t getNurseryLowCommittedBytes() const { return nursery_low_committed_; }
    /// Returns the bytes committed since the last `reset` in the high half of the nursery region by the
    /// semi-space layout.
    size_t getNurseryHighCommittedBytes() const { return nursery_high_committed_; }

    /// Returns the old generation's cap in bytes: the smaller of the configured cap,
    /// `HeapConfig::oldGenCapBytes()`, and the size of the old-generation range reserved at the first
    /// `initialize`.
    ///
    /// The reservation never changes, but a `reset` may configure a smaller heap, and the cap follows it down.
    /// Code that needs the old generation's cap should take it from here rather than from the configuration.
    size_t getOldGenMaxBytes() const {
        const size_t config_cap = config_.oldGenCapBytes();
        return config_cap < nursery_offset ? config_cap : nursery_offset;
    }

    /// Writes one line describing the heap, labelled `label`, to stderr: the old-generation and nursery commit
    /// figures, the released extents, and the calling thread's old generation, with `pending_size` added when it
    /// is not 0. `label` must not be null.
    ///
    /// Compiled to nothing unless the build sets `ECO_HEAP_TRACE`. When compiled in, it writes whether or not
    /// `heapTraceEnabled()` is true. It takes no lock, so either the caller holds `thread_mutex_` or no other
    /// thread may be changing the block supply.
    void dumpHeapState(const char* label, size_t pending_size = 0) const;

    /// Returns whether heap tracing is on: compiled in with `ECO_HEAP_TRACE`, and the `ECO_HEAP_TRACE` variable
    /// set to something other than empty or "0" when this is first called. Always false in a build without it.
    static bool heapTraceEnabled();

#if ENABLE_GC_STATS
    /// Returns the statistics of every heap destroyed by `cleanupThread` or `reset`, combined with those of every
    /// live heap (in a forked child, only the forking thread's), together with the allocator's own figures: the
    /// old-generation peak and high-water mark, the page supply, and, when there is page work, the helper pool.
    /// The large-object-space counters come from the live heaps only.
    ///
    /// Takes `thread_mutex_`, which does not stop a mutator. It reads live heaps' statistics unsynchronised, and
    /// first adds pending counts to their blocks, so call it on the mutator or while no mutator runs.
    GCStats getCombinedStats() const;
#endif

    /// Creates an allocator with no reservation and no heaps. `initialize` does the rest.
    Allocator();
    ~Allocator();

private:

    // ========== Unified Heap ==========

    HeapConfig config_;
    char *heap_base;              ///< Start of the reservation; null before `initialize`.
    size_t heap_reserved;         ///< Bytes reserved.
    /// The old-generation bump: the next fresh block or region starts at `heap_base + old_gen_committed`. Only
    /// `reset` lowers it, so a fresh commit never lands on a block that is in use.
    size_t old_gen_committed;
    /// Old-generation bytes acquired minus bytes released. Written only under `thread_mutex_`, by a relaxed load
    /// and store, and read without the lock by the collection triggers.
    std::atomic<size_t> old_gen_in_use_bytes_;
    /// Adds `n` to the in-use figure. The caller holds `thread_mutex_`.
    void addOldGenInUse(size_t n) {
        old_gen_in_use_bytes_.store(old_gen_in_use_bytes_.load(std::memory_order_relaxed) + n,
                                    std::memory_order_relaxed);
    }
    /// Subtracts `n` from the in-use figure. The caller holds `thread_mutex_`.
    void subOldGenInUse(size_t n) {
        old_gen_in_use_bytes_.store(old_gen_in_use_bytes_.load(std::memory_order_relaxed) - n,
                                    std::memory_order_relaxed);
    }
    /// The highest value of the in-use figure since the last `reset`, kept by `noteOldGenInUsePeak`.
    size_t old_gen_in_use_peak_;
    size_t nursery_offset;        ///< The nursery region's offset from `heap_base`; the old-gen range's size.
    size_t nursery_low_committed_;    ///< See `getNurseryLowCommittedBytes`.
    size_t nursery_high_committed_;   ///< See `getNurseryHighCommittedBytes`.
    // ---- Nursery slots, semi-space layout ----

    /// One slot of the semi-space layout.
    ///
    /// `retained_low` and `retained_high` are its retained commit: the bytes from each slice's base that have
    /// ever been committed, kept while the slot is free. They are kept per side because a grow that fails half
    /// way raises one side only, and they may exceed the capacity of the heap holding the slot; the pages beyond
    /// it are committed and unused. `rebuildNurserySliceTable` drops them, because slot bases move when the
    /// geometry changes.
    struct NurserySliceSlot {
        bool   in_use        = false;
        size_t retained_low  = 0;
        size_t retained_high = 0;
    };
    std::vector<NurserySliceSlot> nursery_slots_;
    /// The size of one slice; in the region layout, the most one extent may grow to. 0 before `initialize`.
    size_t nursery_slice_bytes_;
    // ---- Nursery slots, region layout. Empty unless `config_.nursery_regions` is 1. ----

    /// One slot of the region layout: `region_extents_` extents at a stride of 2^`region_stride_log2_` bytes.
    /// `retained[k]` is extent k's retained commit.
    struct NurseryRegionSlot {
        bool   in_use = false;
        size_t retained[8] = {};
    };
    std::vector<NurseryRegionSlot> region_slots_;
    size_t   region_stride_log2_ = 0;
    unsigned region_extents_ = 0;
    size_t   region_growth_bytes_ = 0;   ///< The most one extent may grow to; at most the stride.
    /// Old-generation extents released and not yet reused, as (base, size). Their address range stays reserved;
    /// their pages may have been discarded, or have a discard pending or posted in `page_work_`.
    std::vector<std::pair<char*, size_t>> old_gen_free_blocks_;
    bool initialized;             ///< Set by the first `initialize` to succeed, and never cleared.
    uint32_t helper_jitter_us_ = 0;   ///< See `helperJitterUs`.
    // Page work, the sync-point and major counts it is clocked by, and the page-supply counters, all guarded by
    // `thread_mutex_`. The counters are kept in every mode.
    std::unique_ptr<gc::PageWork> page_work_;   ///< Null in `gc_thread_mode` 0 and before `initialize`.
    uint64_t sync_epoch_ = 0;
    uint64_t major_epoch_ = 0;       ///< Sync points reported with `had_major`.
    PageSupplyStats page_supply_;
    /// Replaces `page_work_` with one built from `config_`, or with null in `gc_thread_mode` 0. Otherwise also
    /// configures the helper pool to match, first shutting it down if it was configured differently.
    ///
    /// The current page work, if any, must have been drained, since destroying one with a job in flight aborts.
    void rebuildPageWork();
    /// Returns whether the calling thread is inside a collection pause: its heap is in one, or it is a
    /// `GCMarkGang` member running a job, which happens only inside its owner's pause. `acquireOldGenBlock` and
    /// `releaseOldGenBlock` use it to count a wait for a helper job as a stall inside or outside a pause; the
    /// waits at a sync point and in a drain always count as inside one. No decision depends on it.
    bool callerInPause() const;
#if ECO_HEAP_VALIDATE
    /// Checks the page work against the heaps and aborts, naming `where`, on the first breach: every extent it
    /// tracks must be in `old_gen_free_blocks_` exactly once, with the same size, and overlap no block a live
    /// heap holds, and every populate in flight must lie in the old-generation range. The caller holds
    /// `thread_mutex_`.
    void validatePageWork(const char* where) const;
#endif
    uint64_t heap_generation_ = 0;   ///< See `heapGeneration`.

#if ENABLE_GC_STATS
    /// The statistics of the heaps destroyed so far, by `cleanupThread` or `reset`.
    GCStats accumulated_stats_;
#endif

    /// The steady-clock time, in nanoseconds, near the end of the first successful `initialize`; 0 before.
    /// `getCombinedStats` measures the run's wall time from it.
    uint64_t runtime_start_ns_ = 0;

    // ========== Thread-Local Heaps ==========

    /// Guards the reads and writes of `thread_heaps_`, `multi_mutator_opt_in_`, the slot tables,
    /// `old_gen_free_blocks_`, `old_gen_committed`, `old_gen_in_use_peak_`, the nursery commit counters,
    /// `page_work_`, the epochs, `page_supply_`, `accumulated_stats_` and the two fork fields, and the writes of
    /// `old_gen_in_use_bytes_`.
    ///
    /// The exceptions are the functions here that say they take no lock, `onGCPauseEnd`'s first test of
    /// `page_work_`, `initialize`, which runs before any heap exists, and `forkChild`, which runs with one
    /// thread. Recursive, because `acquireOldGenBlock` releases a split-off tail through `releaseOldGenBlock`,
    /// and creating a heap under the lock acquires its memory. Mutable so that `getCombinedStats` can lock it.
    mutable std::recursive_mutex thread_mutex_;
    /// The live heaps, and in a forked child the dead ones until they are dropped, by the id of the thread each
    /// was made for.
    std::unordered_map<std::thread::id, std::unique_ptr<ThreadLocalHeap>> thread_heaps_;
    bool multi_mutator_opt_in_ = false;   ///< Set by `allowMultipleMutators`.
    /// Set in a forked child, with `fork_owner_` the id of the thread that forked (it keeps its id in the child).
    ///
    /// Only the heap keyed by `fork_owner_` counts as live there. The others are taken to belong to threads
    /// that do not exist in the child, and that may have been part way through an update at the fork, so they
    /// are treated as dead, as is a heap that another thread creates in the child: `initThread` and the
    /// destructor leak them through `dropForkDeadHeapsLocked`, and `getCombinedStats` passes over them. `reset`
    /// makes no such distinction.
    bool fork_child_ = false;
    std::thread::id fork_owner_;
    // The allocator's layer of the process's fork handling, `gc::kForkAllocator`, which `fork` runs in the lock
    // order the file comment gives.

    /// Locks `thread_mutex_` before a fork.
    static void forkPrepare();
    /// Unlocks `thread_mutex_` in the parent after a fork.
    static void forkParent();
    /// Makes a forked child's allocator usable: constructs a fresh, unlocked `thread_mutex_` in place, since
    /// unlocking the inherited one fails a check of its owner, and records the child's thread as the fork owner.
    static void forkChild();
    /// Removes every heap but the fork owner's from `thread_heaps_` without destroying it, in a forked child;
    /// does nothing otherwise. The caller holds `thread_mutex_`.
    void dropForkDeadHeapsLocked();

    /// The calling thread's heap, or null. `thread_heaps_` owns the heaps `initThread` makes; this only refers to
    /// one.
    ///
    /// Constant initialization and the initial-exec TLS model make reading it a plain thread-local load with no
    /// call where the platform supports that model, even in position-independent code.
    static constinit thread_local ThreadLocalHeap* tl_heap_
        __attribute__((tls_model("initial-exec")));

    /// Sets the calling thread's heap to `h`, or to none when `h` is null, together with the thread-local words
    /// compiled code reads beside it: `eco_tl_bump_state`, and the root stacks' cursors, bases and limits. The
    /// cursors are set to the start of `h`'s root stacks.
    ///
    /// This is the only code that writes `tl_heap_`, and writing it anywhere else would leave compiled code
    /// allocating from the wrong nursery. The calling thread must have no root pushed on its root stacks, since
    /// the cursors are reset. Changes nothing on any other thread. `h` must outlive its time as the thread's
    /// heap.
    static void setThreadHeap(ThreadLocalHeap* h);

    // ========== Internal Methods ==========

    /// Returns the calling thread's heap, or null if it has none, as `getCurrentThreadHeap` does.
    ThreadLocalHeap* getThreadHeap() const { return tl_heap_; }

    /// Returns the allocator to its state after `initialize`: waits for the page work's helper jobs and discards
    /// every pending extent, destroys every heap after keeping its statistics, and empties the block supply and
    /// its counters.
    ///
    /// With `new_config`, that configuration (resolved and validated, but without the environment) replaces the
    /// current one; throws `std::invalid_argument` if it is invalid, by then having raised `heapGeneration` and
    /// drained and dropped the page work, but not touched any heap. The nursery slot tables are rebuilt either
    /// way. The reservation and its split stay as the first `initialize` made them.
    ///
    /// Every heap pointer, root set and `ThreadLocalHeap` is invalid afterwards. The calling thread is left with
    /// no heap; any other thread that had one keeps a dangling pointer to it, so no other mutator may be running.
    /// The caller must not hold `thread_mutex_` or be inside a collection pause, because destroying a heap joins
    /// its collector threads.
    void reset(const HeapConfig* new_config = nullptr);

    /// Returns the start of the reservation, or null before `initialize`. It never changes after that.
    char *getHeapBase() const { return heap_base; }

    /// Returns the size of the old-generation range, [`heap_base`, `heap_base` + `nursery_offset`), in which
    /// every old-generation block lies. Fixed at the first `initialize`.
    size_t getOldGenReservationBytes() const { return nursery_offset; }

    /// Returns the bytes reserved, which the first `initialize` fixed.
    size_t getHeapReserved() const { return heap_reserved; }

    /// Raises `old_gen_in_use_peak_` to the in-use figure if that is higher. The caller holds `thread_mutex_`.
    void noteOldGenInUsePeak() {
        const size_t v = old_gen_in_use_bytes_.load(std::memory_order_relaxed);
        if (v > old_gen_in_use_peak_) {
            old_gen_in_use_peak_ = v;
        }
    }

    // ---- Nursery slots, semi-space layout ----

    /// Rebuilds both slot tables from the current configuration within the nursery region fixed at the first
    /// `initialize`, dropping every retained commit. The region table is left empty unless
    /// `config_.nursery_regions` is 1.
    ///
    /// No heap may hold a slot, `config_` and `nursery_offset` must be final, and no other thread may be using
    /// the tables: this takes no lock.
    void rebuildNurserySliceTable();

    /// Claims the first free slot and returns its two slices with capacity `initial`, clamped to the slice size.
    /// Commits on each side only what lies beyond the slot's retained commit.
    ///
    /// The slot is the caller's until `releaseNurserySlicePair`. Prints a message naming the settings that size
    /// the slots and aborts if every slot is taken. If a commit fails, returns a pair with capacity 0 and leaves
    /// the slot free. Takes `thread_mutex_`.
    NurserySlicePair acquireNurserySlicePair(size_t initial);

    /// Raises `pair`'s capacity by `delta` on both sides, committing only what lies beyond the retained commit,
    /// and returns true. The extents grow in place.
    ///
    /// Returns false with `pair.capacity` unchanged if `delta` is 0, the new capacity exceeds the slice,
    /// `pair.slot` is not in the table, or a commit fails. A low side committed before the high side failed stays
    /// committed, as retained commit. Takes `thread_mutex_`.
    bool growNurserySlicePair(NurserySlicePair& pair, size_t delta);

    /// Frees `pair`'s slot for another heap, keeping its retained commit. The caller must not use the slices
    /// afterwards. Takes `thread_mutex_`.
    void releaseNurserySlicePair(const NurserySlicePair& pair);

    /// Returns the slice size of the current geometry, or in the region layout the most one extent may grow to. 0
    /// before `initialize`. Takes no lock.
    size_t getNurserySliceBytes() const { return nursery_slice_bytes_; }

    // ---- Nursery slots, region layout. The `get` functions take no lock. ----

    /// Claims the first free region slot and returns it with every extent at capacity `initial`, clamped to
    /// `getRegionGrowthBytes()`. Commits in each extent only what lies beyond its retained commit.
    ///
    /// The slot is the caller's until `releaseNurserySliceSet`. Prints a message and aborts if every slot is
    /// taken. If a commit fails, returns a set with capacity 0 and leaves the slot free. Takes `thread_mutex_`.
    NurserySliceSet acquireNurserySliceSet(size_t initial);
    /// Raises the capacity of every extent of `set` by `delta`, in place, and returns true, or returns false with
    /// `set.capacity` unchanged: for a `delta` of 0, a capacity past `getRegionGrowthBytes()`, a `set.slot` not
    /// in the table, or a failed commit, after which extents committed earlier keep it as retained commit. Takes
    /// `thread_mutex_`.
    bool growNurserySliceSet(NurserySliceSet& set, size_t delta);
    /// Frees `set`'s slot for another heap, keeping its retained commit. The caller must not use the extents
    /// afterwards. Takes `thread_mutex_`.
    void releaseNurserySliceSet(const NurserySliceSet& set);
    /// Returns log2 of the region stride in bytes; 0 when `nursery_regions` is not 1.
    size_t getRegionStrideLog2() const { return region_stride_log2_; }
    /// Returns the number of extents in a region slot; 0 when `nursery_regions` is not 1.
    unsigned getRegionExtents() const { return region_extents_; }
    /// Returns the largest capacity one extent may grow to; 0 when `nursery_regions` is not 1.
    size_t getRegionGrowthBytes() const { return region_growth_bytes_; }
    /// Returns the number of region slots; 0 when `nursery_regions` is not 1.
    size_t getRegionSlotCount() const { return region_slots_.size(); }

    /// Returns the number of slots in the semi-space table, which is built under either layout. Takes no lock.
    size_t getNurserySliceSlotCount() const { return nursery_slots_.size(); }

    // ---- The old-generation block supply ----

    /// The wait policy of `acquireOldGenBlock`, under the name `Allocator::AcquireWait`.
    using AcquireWait = ::Elm::AcquireWait;
    /// Returns the base of `size` committed old-generation bytes, `size` rounded up to 8, or null when the
    /// old-generation range has no room left or a commit fails. The block counts as in use, and is the caller's
    /// until `releaseOldGenBlock`.
    ///
    /// `size` must be a multiple of the OS page size, which keeps the released extents and the bump page-aligned.
    /// That is asserted only for a request of exactly `alloc_buffer_size` and when a larger extent is split. The
    /// contents are unspecified: a reused extent may hold old data.
    ///
    /// The first released extent that fits is reused, any part of it beyond `size` being released again as an
    /// extent of its own; otherwise the block is taken from the bump. A request of exactly `alloc_buffer_size` is
    /// never given an extent at `heap_base` or one whose size is not a multiple of the page. If the page work has
    /// a discard of the extent pending, it is cancelled; if the discard is already posted to a helper, this waits
    /// for it.
    ///
    /// With `w` = `AvoidUnderPromo`, for a caller holding `OldGenSpace`'s promotion lock in a parallel promotion
    /// with more than one worker, and with deferred discards on, the choice avoids waiting on a helper: a fitting
    /// extent whose discard is still pending first, else the bump, and only when the bump has no room the first
    /// fit, which may wait. The choice never depends on how far a helper has got.
    ///
    /// Takes `thread_mutex_`, which the caller may already hold, and may wait for a helper job under it. Never
    /// collects.
    char* acquireOldGenBlock(size_t size, AcquireWait w = AcquireWait::Allowed);

    /// Returns the `size` bytes at `block`, `size` rounded up to 8, to the released extents, for a later
    /// `acquireOldGenBlock`, and takes them off the in-use figure. The bump is not lowered. The caller must not
    /// touch the memory afterwards.
    ///
    /// The range must be in use and lie in what this allocator handed out; it may be part of a block or region.
    /// The pages are discarded only when `decommit_on_oldgen_release` is set: at once in `gc_thread_mode` 0, and
    /// otherwise later, as the page work decides. On Windows a discard does nothing.
    ///
    /// Takes `thread_mutex_`, which the caller may already hold. When there is page work it first waits for any
    /// helper job still populating part of the range. Never collects.
    void releaseOldGenBlock(char* block, size_t size);

    /// Grows `space`'s address range toward `new_capacity_bytes` by acquiring blocks of `alloc_buffer_size` and
    /// adding them to its unassigned blocks, stopping early when acquisition fails. The caller must not rely on
    /// reaching the capacity asked for.
    ///
    /// The capacity is the length of the range from the lowest to the highest block `space` holds, which may
    /// include addresses that belong to no block of `space`. Does nothing if it is already large enough. Takes
    /// `thread_mutex_`, which does not guard `space`: the caller must be a thread that may change it. Never
    /// collects.
    void ensureOldGenCapacityFor(OldGenSpace& space, size_t new_capacity_bytes);

    /// Returns the base of `initial_size` committed bytes, rounded up to 8, taken from the old-generation bump,
    /// or null for a size of 0, when the range has no room, or when the commit fails. The bytes count as in use,
    /// and are given back, whole or in parts, through `releaseOldGenBlock`.
    ///
    /// `initial_size` must be a multiple of the OS page size, which keeps the bump page-aligned; this is not
    /// checked. `max_size` is not used. Takes `thread_mutex_`, which the caller may already hold. Never collects.
    char* acquireOldGenRegion(size_t initial_size, size_t max_size);

    /// Commits `size` bytes at `nursery_base`, throwing `std::bad_alloc` if the commit fails. Takes no lock and
    /// records nothing in the slot tables. Nothing calls it.
    void commitNursery(char *nursery_base, size_t size);

    // ========== Internal Pointer Conversion ==========

    /// Returns the address `ptr` holds, without following a forward header. `ptr` must not be an embedded
    /// constant (asserted). A null word gives a null address.
    static inline void* fromPointerRaw(HPointer ptr) {
        assert(ptr.ptr_ind == 0 && "Cannot convert an embedded constant HPointer to a pointer");
        // The word is the address itself: the `ptr` field sits at bit 3, so masking the low 43 bits gives the
        // 8-byte-aligned address.
        return hpToAddr(ptr);
    }

    /// Returns the `HPointer` for the address `obj`, which must be 8-byte aligned and below 2^43 (both asserted).
    /// Nothing checks that it is in the heap.
    static inline HPointer toPointerRaw(void* obj) {
        // Given such an address, its low 3 bits are 0, which marks a pointer, and the bits above the address are
        // 0, so the address read as the word is the exact `HPointer`.
        uintptr_t addr = reinterpret_cast<uintptr_t>(obj);
        assert((addr & 0x7ULL) == 0 && "heap object must be 8-byte aligned");
        assert(addr < (1ULL << (POINTER_BITS + 3)) && "heap address exceeds HPointer range");
        return hpFromBits(static_cast<u64>(addr));
    }

    friend class NurserySpace;
    friend class OldGenSpace;
    friend class ThreadLocalHeap;
    friend class AllocatorTestAccess;
};

// ============================================================================
// Test Access Helper
// ============================================================================

/// Access to the allocator's private calls and state, for tests and for harnesses that must `reset` the heap. A
/// function that forwards to an `Allocator` member has that member's contract, including its locking.
class AllocatorTestAccess {
public:
    /// Returns the address `ptr` holds, as `Allocator::fromPointerRaw` does.
    static void* fromPointer(HPointer ptr) {
        return Allocator::fromPointerRaw(ptr);
    }

    /// Returns the `HPointer` for `obj`, as `Allocator::toPointerRaw` does.
    static HPointer toPointer(void* obj) {
        return Allocator::toPointerRaw(obj);
    }

    /// Resets `alloc`, with `new_config` if it is not null, as `Allocator::reset` describes.
    static void reset(Allocator& alloc, const HeapConfig* new_config = nullptr) {
        alloc.reset(new_config);
    }

    /// Returns the calling thread's nursery, or null if the thread has no heap. Valid while the heap lives.
    static NurserySpace* getNursery(Allocator& alloc);

    /// Returns the calling thread's old generation, or null if the thread has no heap. Valid while the heap
    /// lives.
    static OldGenSpace* getOldGen(Allocator& alloc);

    /// Returns the calling thread's heap, or null if it has none, as `Allocator::getCurrentThreadHeap` does.
    static ThreadLocalHeap* getThreadHeap(Allocator& alloc) {
        return alloc.getThreadHeap();
    }

    /// Returns whether the calling thread is inside a collection pause, as `Allocator::callerInPause` does.
    static bool callerInPause(const Allocator& alloc) { return alloc.callerInPause(); }

    /// Grows `space` toward `bytes` of capacity, as `Allocator::ensureOldGenCapacityFor` does. With `SIZE_MAX` it
    /// takes blocks until acquisition fails, which spends the old-generation range.
    static void ensureOldGenCapacityFor(Allocator& alloc, OldGenSpace& space, size_t bytes) {
        alloc.ensureOldGenCapacityFor(space, bytes);
    }

    /// Acquires `n` old-generation bytes with waiting allowed, as `Allocator::acquireOldGenBlock` does.
    static char* acquireOldGenBlock(Allocator& a, size_t n) { return a.acquireOldGenBlock(n); }
    /// Releases the `n` bytes at `p`, as `Allocator::releaseOldGenBlock` does.
    static void releaseOldGenBlock(Allocator& a, char* p, size_t n) { a.releaseOldGenBlock(p, n); }
    /// Returns the released old-generation extents. Reads them without the lock, so use the reference only while
    /// no other thread can acquire or release. It is valid until `a` is destroyed, but its contents change at
    /// each acquire and release.
    static const std::vector<std::pair<char*, size_t>>& freeBlocks(const Allocator& a) {
        return a.old_gen_free_blocks_;
    }
    /// Returns whether a thread other than the caller holds `thread_mutex_`, without waiting. The answer may be
    /// out of date by the time it is returned.
    static bool threadMutexHeldElsewhere(Allocator& a) {
        if (!a.thread_mutex_.try_lock()) return true;
        a.thread_mutex_.unlock();
        return false;
    }
    /// Makes `h` the calling thread's heap without registering the thread as a mutator, for a test in a forked
    /// child whose only thread takes over a heap whose mutator stayed in the parent.
    ///
    /// This is outside the one-mutator rule, and sound only if that mutator was outside any pause and any
    /// root-set update at the fork. The calling thread must have no root pushed. In `ECO_HEAP_VALIDATE` builds
    /// the calling thread also becomes `h`'s owner. `h` is not owned by the thread and must outlive its use here.
    /// It may be null, which leaves the thread with no heap.
    static void adoptThreadHeap(Allocator&, ThreadLocalHeap* h);

    /// Claims a region slot, as `Allocator::acquireNurserySliceSet` does.
    static NurserySliceSet acquireSliceSet(Allocator& a, size_t initial) { return a.acquireNurserySliceSet(initial); }
    /// Grows `s` by `d`, as `Allocator::growNurserySliceSet` does.
    static bool growSliceSet(Allocator& a, NurserySliceSet& s, size_t d) { return a.growNurserySliceSet(s, d); }
    /// Frees `s`'s slot, as `Allocator::releaseNurserySliceSet` does.
    static void releaseSliceSet(Allocator& a, const NurserySliceSet& s) { a.releaseNurserySliceSet(s); }
    /// Returns the number of region slots, as `Allocator::getRegionSlotCount` does.
    static size_t regionSlotCount(Allocator& a) { return a.getRegionSlotCount(); }
    /// Returns the slice size, as `Allocator::getNurserySliceBytes` does.
    static size_t sliceBytes(Allocator& a) { return a.getNurserySliceBytes(); }
    /// Returns the number of slots in the semi-space table, as `Allocator::getNurserySliceSlotCount` does.
    static size_t sliceSlotCount(Allocator& a) { return a.getNurserySliceSlotCount(); }
    /// Returns the size of the nursery region, which the first `initialize` fixed.
    static size_t liveNurseryRegionBytes(Allocator& a) { return a.heap_reserved - a.nursery_offset; }
    /// Returns the size of the old-generation range, which the first `initialize` fixed.
    static size_t oldGenReservationBytes(Allocator& a) { return a.nursery_offset; }

    /// Returns the start of the reservation, or null before `initialize`.
    static char* getHeapBase(Allocator& alloc) {
        return alloc.getHeapBase();
    }
};

} // namespace Elm

// The inline definitions below need `ThreadLocalHeap` complete, so they follow its header.
#include "ThreadLocalHeap.hpp"

namespace Elm {

/// A region of the calling thread, from construction to destruction, in which no collection may start: a pause
/// that starts inside one prints a message and aborts the process, in every build, unless an `AllowCollectScope`
/// has lifted it.
///
/// It is for a call into host code, whose frames the collector's stack walk may be unable to cross, so that a
/// collection there could miss roots. Inside one, a call that may collect is safe only if it happens not to need
/// to; use `Allocator::tryAllocByteBufferNoCollect`, or lift the region with an `AllowCollectScope`.
///
/// Scopes nest. A scope acts on the heap the thread had when it was constructed, which must outlive it, and must
/// be destroyed on the same thread. It does nothing on a thread with no heap. It cannot be copied or moved.
class NoCollectScope {
public:
    /// Opens the region on the calling thread's heap.
    NoCollectScope() : heap_(Allocator::instance().getCurrentThreadHeap()) {
        if (heap_) heap_->enterNoCollect();
    }
    ~NoCollectScope() {
        if (heap_) heap_->exitNoCollect();
    }
    NoCollectScope(const NoCollectScope&) = delete;
    NoCollectScope& operator=(const NoCollectScope&) = delete;
private:
    ThreadLocalHeap* heap_;   ///< The heap the region is open on, or null. Not owned.
};

/// Whether the calling thread is running a host's fill or segment callback, which writes or reads a value's bytes
/// in place. While it is set, an `AllowCollectScope` is refused, because a collection could move those bytes. Set
/// it with `HostFillScope`.
inline thread_local bool t_inHostFill = false;

/// Marks the calling thread as running a host's fill or segment callback, from construction until destruction,
/// when the mark returns to what it was. Scopes nest. Works on any thread, with or without a heap. It cannot be
/// copied or moved, and must be destroyed on the thread that made it.
class HostFillScope {
public:
    /// Sets the mark, remembering its previous value.
    HostFillScope() : saved_(t_inHostFill) { t_inHostFill = true; }
    ~HostFillScope() { t_inHostFill = saved_; }
    HostFillScope(const HostFillScope&) = delete;
    HostFillScope& operator=(const HostFillScope&) = delete;
private:
    bool saved_;
};

/// Permission for one direct-builder call to collect inside a host callback, which otherwise runs in a
/// `NoCollectScope`.
///
/// The constructor grants it only when all of these hold: the thread is not in a `HostFillScope`; it has a heap;
/// that heap has a host boundary set (`ThreadLocalHeap::hostBoundary`), so that a stack walk starts at the code
/// that called the host and skips the host's own frames; as many no-collection regions are open as when the
/// callback began (`ThreadLocalHeap::allowedDepth`); and no pause is running. The no-collection depth is then 0
/// until the destructor restores it, and a collection may move nursery objects, so the caller must hold its heap
/// pointers in roots. Otherwise nothing changes, so a collection inside a `NoCollectScope` still aborts, and
/// `refusal` says why; a caller must check it.
///
/// A scope must be destroyed on the thread that made it, before the callback returns. It cannot be copied or
/// moved.
class AllowCollectScope {
public:
    /// Why permission was refused, or `None` if it was granted. `InFill`: the thread is in a `HostFillScope`.
    /// `NotInCallback`: any other condition failed.
    enum class Refusal { None, InFill, NotInCallback };
    /// Asks for permission for the calling thread.
    AllowCollectScope() : heap_(Allocator::instance().getCurrentThreadHeap()) {
        if (t_inHostFill) {
            refusal_ = Refusal::InFill;
        } else if (heap_ == nullptr || heap_->hostBoundary() == nullptr ||
                   heap_->noCollectDepth() != heap_->allowedDepth() || heap_->inPause()) {
            refusal_ = Refusal::NotInCallback;
        } else {
            saved_ = heap_->noCollectDepth();
            heap_->setNoCollectDepth(0);
        }
    }
    ~AllowCollectScope() {
        if (refusal_ == Refusal::None) heap_->setNoCollectDepth(saved_);
    }
    AllowCollectScope(const AllowCollectScope&) = delete;
    AllowCollectScope& operator=(const AllowCollectScope&) = delete;
    /// Returns whether permission was granted, and if not, why.
    Refusal refusal() const { return refusal_; }
private:
    ThreadLocalHeap* heap_;   ///< The calling thread's heap, or null. Not owned.
    Refusal refusal_ = Refusal::None;
    int saved_ = 0;   ///< The no-collection depth to restore.
};

inline RootSet &Allocator::getRootSet() noexcept {
    return tl_heap_->getRootSet();
}

inline bool Allocator::isInNursery(void *ptr) {
    return tl_heap_ && tl_heap_->isInNursery(ptr);
}

inline void AllocatorTestAccess::adoptThreadHeap(Allocator&, ThreadLocalHeap* h) {
    Allocator::setThreadHeap(h);
#if ECO_HEAP_VALIDATE
    if (h != nullptr) h->owner_ = std::this_thread::get_id();
#endif
}

} // namespace Elm

#endif // ECO_ALLOCATOR_H
