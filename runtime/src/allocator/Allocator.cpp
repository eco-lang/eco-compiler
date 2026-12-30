// The locking here rests on one rule: a heap is taken out of `thread_heaps_` under `thread_mutex_` but torn down
// after the mutex is released. Teardown takes the locks of the GC gangs, and a `fork` in progress may hold those
// while it waits for `thread_mutex_`, so tearing a heap down under the mutex could deadlock. The dying heap takes
// the mutex again itself, to give back its nursery slot.

#include "Allocator.hpp"
#include "GCFork.hpp"
#include "GCHelperPool.hpp"
#include "HeapConfigJson.hpp"
#include "PageWork.hpp"
#include "OldGenSpace.hpp"
#include "PermanentSpace.hpp"
#include "ObjectStack.hpp"
#include "PlatformVirtualMemory.hpp"
#include "SnapshotSpace.hpp"
#include "ThreadLocalHeap.hpp"
#include "TlaTrace.hpp"   // hooks compiled in only in trace builds, for the fork harness
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>
#include <stdexcept>
// Where the C library has no <execinfo.h> (musl, Windows), the backtrace functions are no-ops returning nothing.
// Nothing in this file calls them.
#if defined(__has_include) && __has_include(<execinfo.h>)
#  include <execinfo.h>
#else
/// Returns 0: no frames are captured.
[[maybe_unused]] static inline int backtrace(void**, int) { return 0; }
/// Returns null: there are no names.
[[maybe_unused]] static inline char** backtrace_symbols(void* const*, int) { return nullptr; }
/// Writes nothing.
[[maybe_unused]] static inline void backtrace_symbols_fd(void* const*, int, int) {}
#endif

// On Windows there is no `madvise`, so it is a no-op here and its advice constants are placeholders. No caller
// reads its result. Releasing an extent in `gc_thread_mode` 0 therefore discards nothing on Windows.
#if !defined(_WIN32)
#include <sys/mman.h>
#if defined(__GLIBC__)
#include <malloc.h>   // malloc_trim (collectMajorAndRelease)
#endif
#else
namespace {
/// A placeholder for the advice that a range will be used soon.
[[maybe_unused]] constexpr int MADV_WILLNEED = 0;
/// A placeholder for the advice that a range's pages may be dropped.
[[maybe_unused]] constexpr int MADV_DONTNEED = 0;
/// Does nothing and reports success.
[[maybe_unused]] inline int madvise(void*, std::size_t, int) { return 0; }
}
#endif

/// The flag compiled code loads to learn whether UTF-8 Strings are enabled, defined in RuntimeExports.cpp.
/// Written each time a configuration is adopted.
extern "C" uint8_t eco_g_utf8_strings_enabled;
/// Builds the shared one-character ASCII Strings in `PermanentSpace` on the first call in the process, and does
/// nothing on later ones. Defined in RuntimeExports.cpp.
extern "C" void eco_build_ascii_unit_strings();

namespace Elm {
ECO_TLA_TRACE_ONLY(namespace gc { extern bool tla_m6; })   // GCHelperPool.cpp: the fork harness's probes fire while set

/// The start of the heap reservation: null until the first `Allocator::initialize` sets it, and never changed
/// after that. `OldGenSpace` passes it to the forward-word functions in `Heap.hpp`, which do not use it.
char* g_heap_base = nullptr;

namespace {

/// The step in the old-generation bump, in bytes, at which a heap trace reports growth: a fresh block is traced
/// only when the bump crosses a multiple of it, since one line per block would be too many.
constexpr size_t HEAP_TRACE_OLDGEN_INTERVAL   = 32 * 1024 * 1024;  // 32 MB.
/// The matching step for nursery growth, in bytes. Nothing uses it.
constexpr size_t HEAP_TRACE_NURSERY_INTERVAL  = 16 * 1024 * 1024;  // 16 MB.

}  // namespace

bool Allocator::heapTraceEnabled() {
#if ECO_HEAP_TRACE
    static const bool enabled = []{
        const char* e = std::getenv("ECO_HEAP_TRACE");
        if (e == nullptr || e[0] == '\0') return false;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return enabled;
#else
    // A constant, so the compiler can drop the code behind each `if (heapTraceEnabled())`.
    return false;
#endif
}

void Allocator::dumpHeapState([[maybe_unused]] const char* label,
                              [[maybe_unused]] size_t pending_size) const {
#if ECO_HEAP_TRACE
    size_t free_blocks_bytes = 0;
    for (const auto& fb : old_gen_free_blocks_) free_blocks_bytes += fb.second;

    std::fprintf(stderr,
        "[heap-trace] %s oldgen_committed=%.2f MB nursery_low=%.2f MB "
        "nursery_high=%.2f MB (oldgen_cap=%.2f GB, heap_reserved=%.2f GB) "
        "freed_oldgen_blocks=%zu (%.2f MB)",
        label,
        old_gen_committed / (1024.0 * 1024.0),
        nursery_low_committed_ / (1024.0 * 1024.0),
        nursery_high_committed_ / (1024.0 * 1024.0),
        nursery_offset / (1024.0 * 1024.0 * 1024.0),
        heap_reserved / (1024.0 * 1024.0 * 1024.0),
        old_gen_free_blocks_.size(),
        free_blocks_bytes / (1024.0 * 1024.0));

    if (pending_size != 0) {
        std::fprintf(stderr, " pending_size=%zu B (%.2f KB)",
                     pending_size, pending_size / 1024.0);
    }

    // Only the calling thread's heap: walking the others would need the lock, which this function does not take.
    if (tl_heap_) {
        const OldGenSpace& og = tl_heap_->getOldGen();
        const auto& meta = OldGenSpaceTestAccess::getBufferMeta(og);
        size_t free_pages = 0;
        for (const auto& m : meta) {
            if (m.fully_swept && m.live_bytes == 0) ++free_pages;
        }
        const auto& frag = OldGenSpaceTestAccess::getFragStats(og);
        const double util = frag.heap_bytes > 0
            ? static_cast<double>(frag.live_bytes) / frag.heap_bytes
            : 0.0;
        std::fprintf(stderr,
                     " tl.oldgen_allocated=%.2f MB tl.committed=%.2f MB"
                     " tl.live=%.2f MB tl.heap=%.2f MB tl.util=%.2f"
                     " tl.free_large=%zu tl.free_pages=%zu tl.unassigned=%zu",
                     tl_heap_->getOldGenAllocatedBytes() / (1024.0 * 1024.0),
                     og.getCommittedBytes() / (1024.0 * 1024.0),
                     frag.live_bytes / (1024.0 * 1024.0),
                     frag.heap_bytes / (1024.0 * 1024.0),
                     util,
                     OldGenSpaceTestAccess::getFreeLargeBlocks(og).size(),
                     free_pages,
                     OldGenSpaceTestAccess::getUnassignedBlocks(og).size());
    }
    std::fputc('\n', stderr);
#endif  // ECO_HEAP_TRACE
}

constinit thread_local ThreadLocalHeap* Allocator::tl_heap_ = nullptr;

/// The address of the calling thread's nursery bump state, the address `Allocator::bumpState` returns. Null until
/// the thread is first given a heap, and again after it gives the heap up. An `Allocator::reset` on another
/// thread destroys the heap but leaves this address behind.
///
/// Compiled code reads it with one thread-local load where it would otherwise call for the address, and refers to
/// it by this unmangled name. The address stays the same while the heap lives, because the bump state is held by
/// value inside the heap; only its contents change. `Allocator::setThreadHeap` is the only writer, and a value
/// that disagrees with the thread's heap makes compiled code allocate from the wrong nursery.
extern "C" constinit thread_local void* eco_tl_bump_state
    __attribute__((tls_model("initial-exec"))) = nullptr;

void Allocator::setThreadHeap(ThreadLocalHeap* h) {
    tl_heap_ = h;
    eco_tl_bump_state = h ? static_cast<void*>(h->getNursery().bumpState())
                          : nullptr;

    // The root-stack words follow the heap, as the bump state does. Resetting the cursors to the start loses
    // nothing, because no frame has a root pushed when a thread gains or loses its heap.
    if (h) {
        RootSet& rs = h->getRootSet();
        StackRootRangeRec* storage = rs.rangeStorage();
        eco_tl_root_base = storage;
        eco_tl_root_limit = storage + kRootRangeStackSlots;
        eco_tl_root_sp = storage;
        HPointer** one = rs.root1Storage();
        eco_tl_root1_base = one;
        eco_tl_root1_limit = one + kRoot1StackSlots;
        eco_tl_root1_sp = one;
    } else {
        eco_tl_root_base = nullptr;
        eco_tl_root_limit = nullptr;
        eco_tl_root_sp = nullptr;
        eco_tl_root1_base = nullptr;
        eco_tl_root1_limit = nullptr;
        eco_tl_root1_sp = nullptr;
    }
}

Allocator::Allocator() :
    heap_base(nullptr), heap_reserved(0),
    old_gen_committed(0), old_gen_in_use_bytes_(0), old_gen_in_use_peak_(0),
    nursery_offset(0),
    nursery_low_committed_(0), nursery_high_committed_(0),
    nursery_slice_bytes_(0), initialized(false) {
}

// TLA-REGION(AL.destructor) begin
Allocator::~Allocator() {
    std::unordered_map<std::thread::id, std::unique_ptr<ThreadLocalHeap>> doomed;
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        // No helper job may outlive the `PageWork` that holds it.
        if (page_work_) page_work_->drainAll(/*discard_pending=*/false);
        dropForkDeadHeapsLocked();   // a dead heap is never torn down
        doomed.swap(thread_heaps_);
    }
    // Teardown joins the heap's collector threads, so it runs without `thread_mutex_`; the heap takes the mutex
    // again to give back its nursery slot.
    doomed.clear();

    if (heap_base) {
        Elm::platform::releaseReservation(heap_base, heap_reserved);
    }
}
// TLA-REGION(AL.destructor) end

HeapConfig Allocator::environmentConfig(const HeapConfig& base, uint32_t& helper_jitter_us) {
    HeapConfig c = base;
    applyHeapConfigFromEnv(c);
    applyGcThreadEnv(c, helper_jitter_us);
    c.resolveNurseryRegions();   // before `validate`, which does not check the automatic setting
    c.validate();
    return c;
}

void Allocator::initialize(const HeapConfig& config) {
    // Registered on every call, before any runtime lock is taken; registering the same layer again changes
    // nothing.
    static const gc::ForkHooks kAllocatorHooks{&Allocator::forkPrepare, &Allocator::forkParent,
                                               &Allocator::forkChild};
    gc::registerForkLayer(gc::kForkAllocator, kAllocatorHooks);
    if (initialized) {
        return;
    }
    ++heap_generation_;

    config_ = environmentConfig(config, helper_jitter_us_);
    eco_g_utf8_strings_enabled = config_.utf8_strings_enabled ? 1 : 0;
    // The shared one-character Strings must exist before any code can read them.
    eco_build_ascii_unit_strings();

    heap_reserved = config_.max_heap_size;

    // An `HPointer` holds a heap address in its low 43 bits, so the whole reservation must lie below 2^43.
    if (heap_reserved > HPOINTER_ADDRESS_LIMIT) {
        throw std::invalid_argument(
            "max_heap_size exceeds the 8 TB HPointer address limit");
    }

    heap_base = static_cast<char *>(
        Elm::platform::reserveAddressSpaceBelow(heap_reserved,
                                                HPOINTER_ADDRESS_LIMIT));

    if (heap_base == nullptr) {
        throw std::bad_alloc();
    }

    assert(reinterpret_cast<uintptr_t>(heap_base) + heap_reserved
               <= HPOINTER_ADDRESS_LIMIT &&
           "heap reservation must fit below 2^43 for HPointer encoding");

    g_heap_base = heap_base;

    // The nursery region is the top of the reservation and the old generation the rest. Only this first
    // `initialize` sets the split; `reset` rebuilds the slots within it.
    nursery_offset = heap_reserved - config_.nurseryRegionBytes();

    rebuildNurserySliceTable();

    runtime_start_ns_ = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());

    rebuildPageWork();

    initialized = true;
}

// A dead heap's tables (its root set, its tenure job, its gangs' state) may have been part way through an update
// at the fork, so even its destructor must not run.
void Allocator::dropForkDeadHeapsLocked() {
    if (!fork_child_) return;
    for (auto it = thread_heaps_.begin(); it != thread_heaps_.end();) {
        if (it->first != fork_owner_) {
            (void)it->second.release();
            it = thread_heaps_.erase(it);
        } else {
            ++it;
        }
    }
}

// This layer runs after the gangs' layer, because a gang member may wait for `thread_mutex_` while its run holds
// the gang's run lock. It runs before the census and the pool: page work is posted and waited for under
// `thread_mutex_`, so while the mutex is held no page job can land between the pool's drain and its lock.
void Allocator::forkPrepare() { instance().thread_mutex_.lock(); }
void Allocator::forkParent() { instance().thread_mutex_.unlock(); }
void Allocator::forkChild() {
    Allocator& a = instance();
    // Re-created in place: unlocking it here would fail, because glibc checks the owner's thread id, which
    // differs in the child.
    new (&a.thread_mutex_) std::recursive_mutex();
    a.fork_child_ = true;
    a.fork_owner_ = std::this_thread::get_id();
}

void Allocator::commitNursery(char *nursery_base, size_t size) {
    void *result = Elm::platform::commitAt(nursery_base, size);

    if (result == nullptr) {
        throw std::bad_alloc();
    }
}

// Declared in the header, with the limits on using it during static initialization and destruction.
Allocator g_allocator_storage;

void Allocator::initThread() {
    if (!initialized) {
        initialize();
    }

    if (tl_heap_ != nullptr) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    // In a forked child the dead heaps are dropped first, so they do not count as live mutators below.
    dropForkDeadHeapsLocked();

    // Reached with `tl_heap_` null but a heap registered for this thread, as after `adoptThreadHeap(nullptr)`.
    auto thread_id = std::this_thread::get_id();
    if (thread_heaps_.find(thread_id) != thread_heaps_.end()) {
        setThreadHeap(thread_heaps_[thread_id].get());
        return;
    }

    if (!thread_heaps_.empty() && !multi_mutator_opt_in_) {
        std::fprintf(stderr, "[eco] FATAL: a second mutator thread called initThread while "
            "another ThreadLocalHeap is live (HEAP_007: one mutator per process; CR-012). "
            "Only benchmark/test harnesses may call Allocator::allowMultipleMutators(true).\n");
        std::fflush(stderr);
        std::abort();
    }

    // The constructor claims the nursery slot and commits the initial spaces through this allocator, locking
    // `thread_mutex_` again. It ignores the bases and sizes passed here.
    auto heap = std::make_unique<ThreadLocalHeap>(
        this,
        nullptr, 0,    // nursery base and size
        nullptr, 0, 0, // old-generation base, initial size and maximum
        &config_
    );

#if ECO_HEAP_VALIDATE
    heap->owner_ = thread_id;   // checked at each collection
#endif
    setThreadHeap(heap.get());
    thread_heaps_[thread_id] = std::move(heap);
}

// TLA-REGION(AL.cleanupThread) begin
void Allocator::cleanupThread() {
    if (tl_heap_ == nullptr) {
        return;
    }

    // Taken out of the table under the lock and torn down outside it: a fork's prepare takes the gangs' locks and
    // then asks for `thread_mutex_`, so holding that mutex while asking for a gang lock could deadlock.
    std::unique_ptr<ThreadLocalHeap> doomed;
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        auto it = thread_heaps_.find(std::this_thread::get_id());
        if (it != thread_heaps_.end()) {
            doomed = std::move(it->second);
            thread_heaps_.erase(it);
        }
    }
    if (doomed) {
        // The tenure job is finished and merged before the heap's statistics are added.
        doomed->getNursery().tenureTeardown(doomed->getOldGen());
#if ENABLE_GC_STATS
        {
            std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
            accumulated_stats_.combine(doomed->getNursery().getStats());
            accumulated_stats_.combine(doomed->getOldGen().getStats());
            accumulated_stats_.combine(doomed->getStats());
        }
#endif
        doomed.reset();
    }

    setThreadHeap(nullptr);
}
// TLA-REGION(AL.cleanupThread) end

// TLA-REGION(AL.finishTenureForExit) begin
void Allocator::finishTenureForExit() {
    if (tl_heap_ == nullptr) return;
    // No `thread_mutex_` around this: it joins the tenure collector.
    tl_heap_->getNursery().tenureTeardown(tl_heap_->getOldGen());
}
// TLA-REGION(AL.finishTenureForExit) end

RootSet &Allocator::getRootSetSlow() {
    if (!tl_heap_) {
        initThread();
    }
    return tl_heap_->getRootSet();
}

void *Allocator::allocate(size_t size, Tag tag) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocate(size, tag);
}

void *Allocator::allocateFast(size_t size) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocateFast(size);
}

void *Allocator::allocateSlow(size_t size, Tag tag) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocateSlow(size, tag);
}

void *Allocator::allocateSlowRaw(size_t size) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocateSlowRaw(size);
}

void *Allocator::bumpState() {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->getNursery().bumpState();
}

void Allocator::ensureNursery(size_t n) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    tl_heap_->ensureNursery(n);
}

void *Allocator::allocateRegionSlow(size_t total) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocateRegionSlow(total);
}

void *Allocator::allocatePermanent(size_t size, Tag tag) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocatePermanent(size, tag);
}

HPointer Allocator::allocLargeString(const u16* chars, size_t length) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocLargeString(chars, length);
}

HPointer Allocator::allocLargeByteBuffer(const u8* data, size_t length, bool blank) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocLargeByteBuffer(data, length, blank);
}

HPointer Allocator::allocExternalLarge(bool isString, ext::Buffer* buf, const void* data, size_t length) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->allocExternalLarge(isString, buf, data, length);
}

NoCollectBytes Allocator::tryAllocByteBufferNoCollect(size_t length) {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    return tl_heap_->tryAllocByteBufferNoCollect(length);
}

void Allocator::minorGC() {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    tl_heap_->minorGC();
}

void Allocator::majorGC() {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    tl_heap_->majorGC();
}

bool Allocator::shouldCollectAtSafepoint() {
    return tl_heap_ && tl_heap_->shouldCollectAtSafepoint();
}

void Allocator::collectAtSafepoint() {
    assert(tl_heap_ && "Thread not initialized - call initThread() first");
    tl_heap_->collectAtSafepoint();
}

bool Allocator::isNurseryNearFull(float threshold) {
    if (tl_heap_) {
        return tl_heap_->isNurseryNearFull(threshold);
    }
    return false;
}

void Allocator::validateInNurserySafe(HPointer hp) {
#if ECO_HEAP_VALIDATE
    if (hp.ptr_ind != 0 || hp.ptr == 0) return;
    void* obj = fromPointerRaw(hp);
    if (tl_heap_ && tl_heap_->isInNursery(obj)) {
        tl_heap_->debugAssertValidNurseryPointer(obj);
    }
#else
    (void)hp;
#endif
}

bool Allocator::isInOldGen(void *ptr) {
    return tl_heap_ && tl_heap_->isInOldGen(ptr);
}

size_t Allocator::getOldGenAllocatedBytes() const {
    if (tl_heap_) {
        return tl_heap_->getOldGenAllocatedBytes();
    }
    return 0;
}

// Nursery slots. In the semi-space layout each semi-space is one contiguous extent, so the bump range can span a
// whole one.

void Allocator::rebuildNurserySliceTable() {
    const size_t nursery_space = heap_reserved - nursery_offset;
    const size_t per_side      = nursery_space / 2;

    size_t want = (config_.nursery_max_block_count / 2) * config_.alloc_buffer_size;
    if (want > per_side) want = per_side;
    if (config_.alloc_buffer_size != 0) {
        want -= want % config_.alloc_buffer_size;  // growth is in whole allocation buffers
    }
    nursery_slice_bytes_ = want;

    const size_t slots = (want == 0) ? 0 : (per_side / want);
    // `assign` also drops every retained commit, as it must: slot bases move whenever `alloc_buffer_size` or the
    // block caps change.
    nursery_slots_.assign(slots, NurserySliceSlot{});

    // The two tables describe the same addresses, and a heap uses one of them, as the configuration says. Both
    // drop their retained commits here.
    region_slots_.clear();
    region_stride_log2_ = 0;
    region_extents_ = 0;
    region_growth_bytes_ = 0;
    if (config_.nursery_regions == 1) {
        const size_t stride = config_.regionStrideBytes();
        size_t lg = 0;
        while ((size_t{1} << lg) < stride) ++lg;
        region_stride_log2_ = lg;
        region_extents_ = config_.regionExtents();
        size_t g = (config_.nursery_max_block_count / 2) * config_.alloc_buffer_size;
        if (config_.alloc_buffer_size != 0) g -= g % config_.alloc_buffer_size;
        region_growth_bytes_ = g;
        const size_t per_slot = static_cast<size_t>(region_extents_) << lg;
        region_slots_.assign(per_slot == 0 ? 0 : nursery_space / per_slot, NurseryRegionSlot{});
        // In the region layout the slice size reported is the most one extent may grow to, `NurserySpace`'s
        // growth ceiling.
        nursery_slice_bytes_ = region_growth_bytes_;
    }
}

NurserySliceSet Allocator::acquireNurserySliceSet(size_t initial) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    if (initial > region_growth_bytes_) initial = region_growth_bytes_;
    size_t slot = SIZE_MAX;
    for (size_t i = 0; i < region_slots_.size(); ++i) {
        if (!region_slots_[i].in_use) { slot = i; break; }
    }
    if (slot == SIZE_MAX) {
        std::fprintf(stderr,
            "[eco] FATAL: region nursery heap slots exhausted (%zu slot(s) of %u extents x "
            "%zu MiB, region %zu MiB). Raise max_heap_size (or nursery_region_bytes) to "
            "widen the region, or lower nursery_max_block_count to shrink each extent "
            "(threaded-gc-07 HEAP_069: region mode has half the legacy slots).\n",
            region_slots_.size(), region_extents_,
            (size_t{1} << region_stride_log2_) / (1024 * 1024),
            (heap_reserved - nursery_offset) / (1024 * 1024));
        std::fflush(stderr);
        std::abort();
    }
    NurseryRegionSlot& s = region_slots_[slot];
    NurserySliceSet set;
    set.slot_base = heap_base + nursery_offset +
                    slot * (static_cast<size_t>(region_extents_) << region_stride_log2_);
    set.stride_log2 = region_stride_log2_;
    set.n = region_extents_;
    set.slot = slot;
    set.capacity = 0;
    for (unsigned k = 0; k < region_extents_; ++k) {
        if (initial > s.retained[k]) {
            const size_t add = initial - s.retained[k];
            if (Elm::platform::commitAt(set.extent(k) + s.retained[k], add) == nullptr) {
                if (heapTraceEnabled()) dumpHeapState("nursery region commit failed", add);
                return set;                      // capacity 0 reports the failure
            }
            s.retained[k] = initial;
            nursery_low_committed_ += add;
        }
    }
    s.in_use = true;
    set.capacity = initial;
    if (heapTraceEnabled()) dumpHeapState("nursery region set acquired", initial);
    return set;
}

bool Allocator::growNurserySliceSet(NurserySliceSet& set, size_t delta) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    if (delta == 0) return false;
    const size_t new_cap = set.capacity + delta;
    if (new_cap > region_growth_bytes_) return false;
    if (set.slot >= region_slots_.size()) return false;
    NurseryRegionSlot& s = region_slots_[set.slot];
    for (unsigned k = 0; k < set.n; ++k) {
        if (new_cap > s.retained[k]) {
            const size_t add = new_cap - s.retained[k];
            if (Elm::platform::commitAt(set.extent(k) + s.retained[k], add) == nullptr) {
                return false;   // earlier extents keep what they gained as retained commit
            }
            s.retained[k] = new_cap;
            nursery_low_committed_ += add;
        }
    }
    set.capacity = new_cap;
    if (heapTraceEnabled()) dumpHeapState("nursery region set grew", delta);
    return true;
}

void Allocator::releaseNurserySliceSet(const NurserySliceSet& set) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    if (set.slot < region_slots_.size()) region_slots_[set.slot].in_use = false;
}

NurserySlicePair Allocator::acquireNurserySlicePair(size_t initial) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    if (initial > nursery_slice_bytes_) initial = nursery_slice_bytes_;

    size_t slot = SIZE_MAX;
    for (size_t i = 0; i < nursery_slots_.size(); ++i) {
        if (!nursery_slots_[i].in_use) { slot = i; break; }
    }
    if (slot == SIZE_MAX) {
        // Fatal, because a heap without a nursery cannot run. The message names the settings that size the slots.
        std::fprintf(stderr,
            "[eco] FATAL: nursery slice slots exhausted (%zu slot(s) of "
            "%zu MiB per side, region %zu MiB per side). Raise max_heap_size "
            "(or nursery_region_bytes) to widen the region, or lower "
            "nursery_max_block_count to shrink each slice.\n",
            nursery_slots_.size(), nursery_slice_bytes_ / (1024 * 1024),
            ((heap_reserved - nursery_offset) / 2) / (1024 * 1024));
        std::fflush(stderr);
        std::abort();
    }

    const size_t nursery_space     = heap_reserved - nursery_offset;
    const size_t high_region_start = nursery_space / 2;

    NurserySliceSlot& s = nursery_slots_[slot];
    NurserySlicePair pair;
    pair.low_base  = heap_base + nursery_offset + slot * nursery_slice_bytes_;
    pair.high_base = heap_base + nursery_offset + high_region_start
                                + slot * nursery_slice_bytes_;
    pair.slot      = slot;
    pair.capacity  = 0;

    // Only what this slot has never had committed. On POSIX, committing a range again discards its pages, which
    // are what the retained commit exists to keep.
    if (initial > s.retained_low) {
        const size_t add = initial - s.retained_low;
        if (Elm::platform::commitAt(pair.low_base + s.retained_low, add) == nullptr) {
            if (heapTraceEnabled()) dumpHeapState("nursery slice low commit failed", add);
            return pair;                     // capacity 0 reports the failure
        }
        s.retained_low = initial;
        nursery_low_committed_ += add;
    }
    if (initial > s.retained_high) {
        const size_t add = initial - s.retained_high;
        if (Elm::platform::commitAt(pair.high_base + s.retained_high, add) == nullptr) {
            if (heapTraceEnabled()) dumpHeapState("nursery slice high commit failed", add);
            return pair;                     // capacity 0 reports the failure
        }
        s.retained_high = initial;
        nursery_high_committed_ += add;
    }

    s.in_use     = true;
    pair.capacity = initial;

    if (heapTraceEnabled()) {
        dumpHeapState("nursery slice acquired", initial);
    }
    return pair;
}

bool Allocator::growNurserySlicePair(NurserySlicePair& pair, size_t delta) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    if (delta == 0) return false;
    const size_t new_cap = pair.capacity + delta;
    if (new_cap > nursery_slice_bytes_) return false;
    if (pair.slot >= nursery_slots_.size()) return false;

    NurserySliceSlot& s = nursery_slots_[pair.slot];

    if (new_cap > s.retained_low) {
        const size_t add = new_cap - s.retained_low;
        if (Elm::platform::commitAt(pair.low_base + s.retained_low, add) == nullptr) {
            return false;
        }
        s.retained_low = new_cap;
        nursery_low_committed_ += add;
    }
    if (new_cap > s.retained_high) {
        const size_t add = new_cap - s.retained_high;
        if (Elm::platform::commitAt(pair.high_base + s.retained_high, add) == nullptr) {
            // The low side may have grown already. That stays as retained commit, and the capacity stays where it
            // was, so both extents remain equal.
            return false;
        }
        s.retained_high = new_cap;
        nursery_high_committed_ += add;
    }

    pair.capacity = new_cap;

    if (heapTraceEnabled()) {
        dumpHeapState("nursery slice grew", delta);
    }
    return true;
}

void Allocator::releaseNurserySlicePair(const NurserySlicePair& pair) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    if (pair.slot < nursery_slots_.size()) {
        nursery_slots_[pair.slot].in_use = false;   // the retained commit stays
    }
}

// TLA-REGION(AL.acquireOldGenBlock) begin
char* Allocator::acquireOldGenBlock(size_t size, AcquireWait w) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    size = (size + 7) & ~7;

    // A page request is for one of `OldGenSpace`'s blocks, which must be page-aligned and page-sized. It is never
    // given the extent at `heap_base`, because `OldGenSpace` never gives back an unassigned page that starts
    // there. Larger requests arrive page-aligned (`OldGenSpace::allocateLargeBlock` rounds them up), which keeps
    // the bump page-aligned; committing at a fixed address needs that.
    constexpr size_t kPageSize = OS_PAGE_SIZE;
    const bool page_request = (size == config_.alloc_buffer_size);
    if (page_request) {
        assert(size % kPageSize == 0 &&
               "acquireOldGenBlock: page request size must be OS-page-multiple");
    }
    auto fits = [&](const std::pair<char*, size_t>& e) {
        if (page_request) {
            if (e.first == heap_base) return false;
            if (e.second % kPageSize != 0) return false;
        }
        return e.second >= size;
    };

    // Takes the free-list extent at `it` by swapping the last one into its place, clears it with the page work
    // before its pages are touched, accounts for it, and releases any part beyond `size`.
    auto takeFreeAt = [&](std::vector<std::pair<char*, size_t>>::iterator it) -> char* {
            char* block = it->first;
            size_t block_size = it->second;
            *it = old_gen_free_blocks_.back();
            old_gen_free_blocks_.pop_back();

            // A pending discard is cancelled and a posted one is waited for, before the pages are touched. Which
            // extent was chosen does not depend on this.
            if (page_work_) {
                const auto r = page_work_->onReuse(block, block_size, callerInPause());
#if ECO_HEAP_VALIDATE
                // The extent handed out must be neither pending nor posted.
                if (page_work_->isPendingOrPosted(block)) {
                    std::fprintf(stderr, "[heap-validate] V1: reused extent %p still tracked\n",
                                 static_cast<void*>(block));
                    std::abort();
                }
#endif
                if (r == gc::PageWork::Reuse::AfterDiscard) {
                    page_supply_.reuse_after_discard_bytes += block_size;
                } else {
                    page_supply_.reuse_resident_bytes += block_size;
#if ECO_HEAP_VALIDATE
                    // Nothing may rely on a reused extent reading as zero, so its old contents are overwritten,
                    // with a byte that differs from the nursery's poison byte, 0xDD.
                    std::memset(block, 0xD8, block_size);
#endif
                }
            } else if (config_.decommit_on_oldgen_release) {
                page_supply_.reuse_after_discard_bytes += block_size;
            } else {
                page_supply_.reuse_resident_bytes += block_size;
            }

            // The range stayed mapped, and at most its pages were dropped. This hints that it will be touched
            // soon.
            madvise(block, block_size, MADV_WILLNEED);

            // `old_gen_committed` does not change: the block already lies below the bump.
            addOldGenInUse(block_size);
            noteOldGenInUsePeak();

            if (heapTraceEnabled()) {
                dumpHeapState("oldgen reused released block", block_size);
            }

            // The caller records only `size` bytes and will release only those, so the tail of a larger extent
            // would be lost from the free list and stay counted as in use. It is handed back as an ordinary
            // release (`thread_mutex_` is recursive), which the page work sees as a reuse followed by a release.
            if (block_size > size) {
                assert(size % kPageSize == 0 && block_size % kPageSize == 0 &&
                       "acquireOldGenBlock: extents and requests are OS-page multiples");
#if ECO_HEAP_VALIDATE
                // The tail lies below the bump, any populate over it was waited for when the extent was released,
                // and populates are posted only above the bump, so this release never waits. A caller that asked
                // not to wait relies on that.
                const uint64_t waits0 = page_work_ ? page_work_->counters().release_waits : 0;
#endif
                releaseOldGenBlock(block + size, block_size - size);
#if ECO_HEAP_VALIDATE
                if (page_work_ && page_work_->counters().release_waits != waits0) {
                    std::fprintf(stderr, "[heap-validate] O7: the tail release of a reused extent waited\n");
                    std::abort();
                }
#endif
            }
            return block;
    };

    // A caller holding the promotion lock with other workers running must not wait on a helper job unless the cap
    // forces it. (1) Take the first fitting extent whose discard is pending, since cancelling it needs no wait.
    // (2) Else use the bump. (3) Else the bump has no room, and the ordinary first fit below may wait. The test
    // is whether the discard is pending, never the state of a job, so the choice does not depend on helper
    // timing.
    bool skip_reuse = false;
    if (w == AcquireWait::AvoidUnderPromo && page_work_ && page_work_->decommitOn()) {
        char* first_fit = nullptr;
        for (auto it = old_gen_free_blocks_.begin(); it != old_gen_free_blocks_.end(); ++it) {
            if (!fits(*it)) continue;
            if (!page_work_->isPending(it->first)) {
                if (first_fit == nullptr) first_fit = it->first;
                page_work_->noteNoWaitSkip();
                continue;
            }
            page_work_->noteNoWait(gc::PageWork::NoWaitPick::PendingReuse, it->first, it->second);
#if ECO_HEAP_VALIDATE
            const uint64_t waits0 = page_work_->counters().reuse_waits;
#endif
            char* const b = takeFreeAt(it);   // cancels the discard, so never waits
#if ECO_HEAP_VALIDATE
            if (page_work_->counters().reuse_waits != waits0) {
                std::fprintf(stderr, "[heap-validate] CR-007: a no-wait reuse of a Pending extent waited\n");
                std::abort();
            }
#endif
            return b;
        }
        if (old_gen_committed + size <= nursery_offset) {
            page_work_->noteNoWait(gc::PageWork::NoWaitPick::Fresh, heap_base + old_gen_committed, size);
            skip_reuse = true;                    // (2)
        } else if (first_fit != nullptr) {
            // (3) If the discard of this extent has not finished, the reuse waits for it.
            page_work_->noteNoWait(gc::PageWork::NoWaitPick::Fallback, first_fit, size);
        }
    }

    // First fit among the released extents.
    if (!skip_reuse) {
        for (auto it = old_gen_free_blocks_.begin();
             it != old_gen_free_blocks_.end(); ++it) {
            if (fits(*it)) return takeFreeAt(it);
        }
    }

    if (old_gen_committed + size > nursery_offset) {
        // Printed in every heap-trace build, whether or not tracing was asked for.
        dumpHeapState("acquireOldGenBlock OUT OF SPACE (returning nullptr)", size);
        return nullptr;
    }

    char* block_base = heap_base + old_gen_committed;

    // The part inside the commit-ahead window is already mapped, and may be populated or being populated, so it
    // must not be mapped again.
    char* commit_from = block_base;
    size_t commit_bytes = size;
    if (page_work_) commit_bytes = page_work_->onFreshBump(block_base, size, &commit_from);
    void* result = block_base;
    if (commit_bytes > 0) {
        if (commit_observer_for_testing) commit_observer_for_testing(commit_from, commit_bytes);
        if (Elm::platform::commitAt(commit_from, commit_bytes) == nullptr) result = nullptr;
    }
    page_supply_.fresh_bytes += size;

    if (result == nullptr) {
        if (heapTraceEnabled()) {
            dumpHeapState("acquireOldGenBlock commit failed", size);
        }
        return nullptr;
    }

    size_t before = old_gen_committed;
    old_gen_committed += size;
    addOldGenInUse(size);
    noteOldGenInUsePeak();

    if (page_request) {
        assert(old_gen_committed % kPageSize == 0 &&
               "acquireOldGenBlock: committed misaligned after page bump");
    }

    if (heapTraceEnabled() &&
        before / HEAP_TRACE_OLDGEN_INTERVAL !=
            old_gen_committed / HEAP_TRACE_OLDGEN_INTERVAL) {
        dumpHeapState("oldgen grew", size);
    }

    return block_base;
}
// TLA-REGION(AL.acquireOldGenBlock) end

// TLA-REGION(AL.releaseOldGenBlock) begin
void Allocator::releaseOldGenBlock(char* block, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    size = (size + 7) & ~7;

    page_supply_.released_bytes += size;
    page_supply_.released_extents += 1;
    if (page_work_) {
        // The page work puts the discard off and posts it to the helper pool later.
        page_work_->onRelease(block, size, callerInPause());
    } else if (config_.decommit_on_oldgen_release) {
#if ENABLE_GC_STATS
        const auto t0 = std::chrono::steady_clock::now();
#endif
        madvise(block, size, MADV_DONTNEED);
#if ENABLE_GC_STATS
        page_supply_.discard_inline_ns += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0).count());
#endif
        page_supply_.discarded_bytes += size;
        page_supply_.discarded_extents += 1;
    }

    // `old_gen_committed` is not lowered. It is where the next fresh block is committed, and blocks are released
    // in any order, so lowering it could put the bump back over a block that is still in use, and the next commit
    // there would replace that block's pages. The released bytes come back through the first fit in
    // `acquireOldGenBlock`.
    old_gen_free_blocks_.emplace_back(block, size);

    assert(old_gen_in_use_bytes_.load(std::memory_order_relaxed) >= size &&
           "releaseOldGenBlock: in-use underflow");
    subOldGenInUse(size);

    if (heapTraceEnabled()) {
        dumpHeapState("oldgen released block", size);
    }
}
// TLA-REGION(AL.releaseOldGenBlock) end

void Allocator::ensureOldGenCapacityFor(OldGenSpace& space,
                                        size_t new_capacity_bytes) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    auto currentCapacity = [&]() -> size_t {
        char* const base = space.regionBase();
        char* const end = space.regionEnd();
        if (base == nullptr || end == nullptr) {
            return 0;
        }
        return static_cast<size_t>(end - base);
    };

    if (new_capacity_bytes <= currentCapacity()) return;

    // `acquireOldGenBlock` enforces the limit at `nursery_offset`, so the loop stops when it refuses.
    const size_t block_size = config_.alloc_buffer_size;

    while (currentCapacity() < new_capacity_bytes) {
        char* block_base = acquireOldGenBlock(block_size);
        if (block_base == nullptr) {
            break;
        }

        // The page waits in the bag of unassigned pages; `OldGenSpace` makes a block of it on first use.
        space.unassigned_blocks_.emplace_back(block_base, block_base + block_size);

        if (char* const rb = space.regionBase(); rb == nullptr || block_base < rb) {
            space.setRegionBase(block_base);
        }
        if (block_base + block_size > space.regionEnd()) {
            space.setRegionEnd(block_base + block_size);
        }
    }

    // The page index must cover the grown range. The new pages get their entries when they are made into blocks.
    space.resizePageIndexForRegion();
}

// TLA-REGION(AL.acquireOldGenRegion) begin
char* Allocator::acquireOldGenRegion(size_t initial_size, size_t /*max_size*/) {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    initial_size = (initial_size + 7) & ~7;

    if (initial_size == 0) return nullptr;

    if (old_gen_committed + initial_size > nursery_offset) {
        if (heapTraceEnabled()) {
            dumpHeapState("acquireOldGenRegion OUT OF SPACE", initial_size);
        }
        return nullptr;
    }

    char* region_base = heap_base + old_gen_committed;

    // As in `acquireOldGenBlock`, the part inside the commit-ahead window is already mapped, and may be populated
    // or being populated, so it must not be mapped again. This matters with mutators in sequence too: a later
    // heap's region starts at the bump, over which an earlier heap's pause end may have opened a window.
    char* commit_from = region_base;
    size_t commit_bytes = initial_size;
    if (page_work_) commit_bytes = page_work_->onFreshBump(region_base, initial_size, &commit_from);
    void* result = region_base;
    if (commit_bytes > 0) {
        if (commit_observer_for_testing) commit_observer_for_testing(commit_from, commit_bytes);
        if (Elm::platform::commitAt(commit_from, commit_bytes) == nullptr) result = nullptr;
    }

    if (result == nullptr) {
        if (heapTraceEnabled()) {
            dumpHeapState("acquireOldGenRegion commit failed", initial_size);
        }
        return nullptr;
    }

    old_gen_committed += initial_size;
    addOldGenInUse(initial_size);
    noteOldGenInUsePeak();
    return region_base;
}
// TLA-REGION(AL.acquireOldGenRegion) end

void Allocator::reset(const HeapConfig* new_config) {
    std::unique_lock<std::recursive_mutex> lock(thread_mutex_);

    ++heap_generation_;

    // Every helper job finishes and every pending extent is discarded before the heaps and the free list go away.
    if (page_work_) {
        page_work_->drainAll(/*discard_pending=*/true);
#if ECO_HEAP_VALIDATE
        if (page_work_->trackedCount() != 0 || !page_work_->allSlotsIdle()) {
            std::fprintf(stderr, "[heap-validate] V5: page work not drained at reset\n");
            std::abort();
        }
#endif
        page_work_.reset();
    }

    if (new_config) {
        HeapConfig c = *new_config;
        c.resolveNurseryRegions();   // before `validate`, which does not check the automatic setting
        c.validate();
        config_ = c;
        eco_g_utf8_strings_enabled = config_.utf8_strings_enabled ? 1 : 0;
    }

#if ENABLE_GC_STATS
    for (const auto& [thread_id, heap] : thread_heaps_) {
        accumulated_stats_.combine(heap->getNursery().getStats());
        accumulated_stats_.combine(heap->getOldGen().getStats());
        accumulated_stats_.combine(heap->getStats());
    }
#endif

    // The heaps are swapped out under the lock and destroyed after unlocking, because a heap's teardown joins its
    // gangs. Each heap takes the mutex again to give back its nursery slot, against the tables as they still are.
    {
        std::unordered_map<std::thread::id, std::unique_ptr<ThreadLocalHeap>> doomed;
        doomed.swap(thread_heaps_);
        setThreadHeap(nullptr);
        lock.unlock();
        doomed.clear();
        lock.lock();
    }

    old_gen_committed = 0;
    old_gen_in_use_bytes_.store(0, std::memory_order_relaxed);
    multi_mutator_opt_in_ = false;
    old_gen_in_use_peak_ = 0;
    nursery_low_committed_ = 0;
    nursery_high_committed_ = 0;

    old_gen_free_blocks_.clear();
    page_supply_ = PageSupplyStats{};
    sync_epoch_ = 0;
    major_epoch_ = 0;
    rebuildPageWork();

    // A retained commit from the old geometry would make the next acquire skip committing pages that were never
    // committed at the new slot base, so all are dropped. This runs after the heaps are destroyed above, because
    // a nursery releases its slot against the old table.
    rebuildNurserySliceTable();
}

// ============================================================================
// Safe Public Pointer API
// ============================================================================

// Most checks on `ptr` are only in `ECO_HEAP_VALIDATE` builds, because this runs on many dereferences and the
// standard build keeps assertions on. `fromPointerRaw`'s assertion and the tag assertion after the loop stay in
// every build that has assertions.
void* Allocator::resolve(HPointer ptr) {
    void* obj = fromPointerRaw(ptr);

#if ECO_HEAP_VALIDATE
    assert(ptr.ptr_ind == 0 && "Cannot resolve an embedded constant HPointer");
    assert(obj && "Null pointer from valid HPointer");
    // A nursery address must point into an allocated part of the nursery; otherwise the word is stale.
    {
        ThreadLocalHeap* heap = getThreadHeap();
        if (heap != nullptr && heap->isInNursery(obj)) {
            heap->debugAssertValidNurseryPointer(obj);
        }
    }
    // Objects in permanent and snapshot space lie outside the heap range and resolve like any other; they are
    // never forwarded.
    assert(((static_cast<char*>(obj) >= heap_base &&
             static_cast<char*>(obj) < heap_base + heap_reserved) ||
            PermanentSpace::instance().contains(obj) || SnapshotSpace::instance().contains(obj)) &&
           "Pointer outside heap, permanent space and snapshot space");
#endif

    Header* hdr = getHeader(obj);
    while (__builtin_expect(hdr->tag == Tag_Forward, 0)) {
        Forward* fwd = static_cast<Forward*>(obj);
        obj = decodeForwardPtr(fwd->header.forward_ptr, heap_base);
        hdr = getHeader(obj);
    }

    assert(hdr->tag < Tag_Forward && "Invalid tag after forward resolution");
    return obj;
}

void Allocator::wrapCheck(void* obj) {
    assert(obj && "Cannot wrap null pointer - Elm never produces null pointers");
    assert((reinterpret_cast<uintptr_t>(obj) & 7) == 0 && "Pointer must be 8-byte aligned");
    // The word is the raw address in all of these.
    assert((isInHeap(obj) || PermanentSpace::instance().contains(obj) || SnapshotSpace::instance().contains(obj) ||
            ObjectStack::contains(obj)) &&
           "Pointer must be within heap, permanent space, snapshot space or the object stack");
    (void)obj;
}


// ============================================================================
// GC helper threads
// ============================================================================

void (*Allocator::commit_observer_for_testing)(char* p, size_t n) = nullptr;

namespace {

/// Discards the `n` bytes of pages at `p` for the page work, returning whether that succeeded.
bool pageOpDiscard(void*, char* p, size_t n) {
    return Elm::platform::discardPages(p, n);
}
/// Faults in the `n` bytes of committed pages at `p` as writable, for the page work, returning whether that
/// succeeded.
bool pageOpPopulate(void*, char* p, size_t n) {
    return Elm::platform::populatePagesWrite(p, n);
}
/// Commits the `n` bytes at `p` for the page work, after showing them to `commit_observer_for_testing`, returning
/// whether the commit succeeded.
bool pageOpCommit(void*, char* p, size_t n) {
    if (Allocator::commit_observer_for_testing) Allocator::commit_observer_for_testing(p, n);
    return Elm::platform::commitAt(p, n) != nullptr;
}

/// Records a wait on a helper job of `dur_ns` nanoseconds starting at `start_ns` on the steady clock: in the GC event
/// log, when it is on, and, in phase-timer builds, in the calling thread's stall list when `in_pause` is false. Does
/// nothing without GC statistics.
void pageHookStall(void*, uint64_t start_ns, uint64_t dur_ns, gc::HelperClient client,
                   bool in_pause) {
#if ENABLE_GC_STATS
    const uint64_t origin = GCStats::processStartSteadyNs();
    const uint64_t rel = start_ns > origin ? start_ns - origin : 0;
#if ENABLE_GC_PHASE_TIMERS
    if (!in_pause) {
        if (ThreadLocalHeap* h = Allocator::instance().getCurrentThreadHeap()) {
            h->getStats().tg.addStall(rel, dur_ns);
        }
    }
#endif
    if (gcEventLogEnabled()) gcEventLogStall(rel, dur_ns, gc::helperClientName(client), in_pause);
#else
    (void)start_ns; (void)dur_ns; (void)client; (void)in_pause;
#endif
}

/// Records a finished helper job in the GC event log, when GC statistics are built and the log is on.
void pageHookJobReaped(void*, const gc::HelperJob& job) {
#if ENABLE_GC_STATS
    if (!gcEventLogEnabled()) return;
    const uint64_t origin = GCStats::processStartSteadyNs();
    auto rel = [&](uint64_t t) { return t > origin ? t - origin : 0; };
    gcEventLogJob(rel(job.post_ns), rel(job.start_ns), rel(job.end_ns), job.bytes,
                  gc::helperClientName(job.client));
#else
    (void)job;
#endif
}

}  // namespace

size_t Allocator::nurseryCapacityBytes() const {
    return tl_heap_ != nullptr ? tl_heap_->getNursery().capacityBytes() : 0;
}

// TLA-REGION(AL.callerInPause) begin
bool Allocator::callerInPause() const {
    // A gang member, such as a parallel promotion worker waiting on a helper job, has no `ThreadLocalHeap` of its
    // own, but every gang run is inside its owner's pause.
    return (tl_heap_ != nullptr && tl_heap_->inPause()) || gc::GCMarkGang::onMemberRun();
}
// TLA-REGION(AL.callerInPause) end

// TLA-REGION(AL.rebuildPageWork) begin
void Allocator::rebuildPageWork() {
    page_work_.reset();
    if (config_.gc_thread_mode == 0) return;
    auto& pool = gc::GCHelperPool::instance();
    const auto mode = static_cast<gc::HelperMode>(config_.gc_thread_mode);
    if (pool.configured() &&
        (pool.mode() != mode || pool.threads() != config_.gc_helper_threads ||
         pool.pinCpu() != config_.gc_helper_cpu)) {
        // The pool was configured earlier for other settings. The page work before this one, if any, has been
        // drained and destroyed, so its jobs are done.
        pool.shutdownForTesting();
    }
    // The jitter belongs to the process, not to the configuration: a pool a test configured with its own jitter
    // keeps it.
    const unsigned jitter = pool.configured() ? pool.jitterUs() : helper_jitter_us_;
    pool.configure(mode, config_.gc_helper_threads, config_.gc_helper_cpu, jitter);
    gc::PageOps ops;
    ops.discard = &pageOpDiscard;
    ops.populate = &pageOpPopulate;
    ops.commit = &pageOpCommit;
    gc::PageWorkConfig cfg;
    cfg.decommit = config_.decommit_on_oldgen_release;
    cfg.delay = config_.decommit_delay_syncs;
    cfg.pending_cap = config_.decommit_pending_max_bytes;
    cfg.delay_majors = config_.decommit_delay_majors;
    cfg.ahead_bytes = config_.commit_ahead_bytes;
    gc::PageWorkHooks hooks;
    hooks.on_stall = &pageHookStall;
    hooks.on_job_reaped = &pageHookJobReaped;
    page_work_ = std::make_unique<gc::PageWork>(ops, cfg, pool, hooks);
}
// TLA-REGION(AL.rebuildPageWork) end

// TLA-REGION(AL.onGCPauseEnd) begin
void Allocator::onGCPauseEnd(ThreadLocalHeap& heap, bool had_major) {
    (void)heap;
#if ECO_HEAP_VALIDATE
    // In mode 0 no page work exists.
    if (config_.gc_thread_mode == 0 && page_work_) {
        std::fprintf(stderr, "[heap-validate] V6: page work alive in gc_thread_mode 0\n");
        std::abort();
    }
#endif
    if (!page_work_) return;   // mode 0: one branch per pause, and no lock
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    // A fork's prepare may be waiting for `thread_mutex_`, so this hold must be bounded.
    ECO_TLA_TRACE_ONLY(if (::Elm::gc::tla_m6) ::Elm::tlatrace::probe("m6.tm.held");)
    if (!page_work_) return;
    ++sync_epoch_;
    if (had_major) ++major_epoch_;
    page_work_->syncPoint(sync_epoch_, major_epoch_, heap_base + old_gen_committed,
                          heap_base + nursery_offset, /*in_pause=*/true);
#if ECO_HEAP_VALIDATE
    validatePageWork("onGCPauseEnd");
#endif
}
// TLA-REGION(AL.onGCPauseEnd) end

// TLA-REGION(AL.drainHelperWork) begin
void Allocator::drainHelperWork() {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
    if (page_work_) page_work_->drainAll(/*discard_pending=*/false);
}
// TLA-REGION(AL.drainHelperWork) end

// ========== Explicit collections ==========

namespace {
/// Returns the steady clock's reading in nanoseconds.
uint64_t explicitNowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// Prints `what` as a fatal explicit-collection error and aborts.
[[noreturn]] void explicitFatal(const char* what) {
    std::fprintf(stderr, "[gc] FATAL: %s (HEAP_076)\n", what);
    std::fflush(stderr);
    std::abort();
}
}  // namespace

GCReport Allocator::collectMajorAndRelease() {
    ThreadLocalHeap* h = tl_heap_;
    if (h == nullptr) explicitFatal("collectMajorAndRelease without a thread heap");
    if (h->inPause()) explicitFatal("collectMajorAndRelease inside a GC pause");
    GCReport r;
    r.kind = GCReport::Kind::Major;
    const uint64_t t0 = explicitNowNs();
    r.rss_before = platform::processResidentBytes();
    uint64_t rel0 = 0, dis0 = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        rel0 = page_supply_.released_bytes;
        dis0 = page_work_ ? page_work_->counters().discard_posted_bytes
                          : page_supply_.discarded_bytes;
        r.old_pending_before = page_work_ ? page_work_->counters().pending_bytes : 0;
    }
    r.old_in_use_before = getOldGenCommittedBytes();
    const uint64_t ep0 = h->getOldGen().majorEpoch();
    // No lock is held across the collection and the shrink.
    const ThreadLocalHeap::ReleaseTimings t = h->majorGCAndShrink();
    const uint64_t td = explicitNowNs();
    // TLA-REGION(AL.releaseDiscard) begin
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        // Waits for every helper job of the page work, then discards every pending extent. With decommit off
        // nothing is pending.
        if (page_work_) page_work_->drainAll(/*discard_pending=*/page_work_->decommitOn());
#if ECO_HEAP_VALIDATE
        validatePageWork("collectMajorAndRelease");
#endif
        r.released_bytes = page_supply_.released_bytes - rel0;
        r.discarded_bytes = (page_work_ ? page_work_->counters().discard_posted_bytes
                                        : page_supply_.discarded_bytes) - dis0;
        r.old_pending_after = page_work_ ? page_work_->counters().pending_bytes : 0;
        r.nursery_committed = nursery_low_committed_ + nursery_high_committed_;
        r.old_high_water = old_gen_committed;
    }
    // TLA-REGION(AL.releaseDiscard) end
    r.discard_ns = explicitNowNs() - td;
    r.rss_after_discard = platform::processResidentBytes();
#if defined(__GLIBC__)
    {   // outside thread_mutex_: it can take milliseconds
        const uint64_t tt = explicitNowNs();
        r.trim_result = malloc_trim(0);
        r.trim_ns = explicitNowNs() - tt;
    }
#endif
    r.gc_ns = t.gc_ns;
    r.sweep_ns = t.sweep_ns;
    r.shrink_ns = t.shrink_ns;
    r.shrink_released_bytes = t.shrink_released;
    r.old_in_use_after = getOldGenCommittedBytes();
    r.major_count = h->getOldGen().majorEpoch();
    r.majors_run = r.major_count - ep0;
    if (r.majors_run > 0) r.live_after_mark = h->getOldGen().majorLiveBytes();
    r.minor_count = h->getNursery().minorSeq();
    r.rss_after = platform::processResidentBytes();
    r.total_ns = explicitNowNs() - t0;
    return r;
}

GCReport Allocator::collectMinor() {
    ThreadLocalHeap* h = tl_heap_;
    if (h == nullptr) explicitFatal("collectMinor without a thread heap");
    if (h->inPause()) explicitFatal("collectMinor inside a GC pause");
    GCReport r;
    r.kind = GCReport::Kind::Minor;
    const uint64_t t0 = explicitNowNs();
    r.rss_before = platform::processResidentBytes();
    uint64_t rel0 = 0, dis0 = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        rel0 = page_supply_.released_bytes;
        dis0 = page_work_ ? page_work_->counters().discard_posted_bytes
                          : page_supply_.discarded_bytes;
        r.old_pending_before = page_work_ ? page_work_->counters().pending_bytes : 0;
    }
    r.old_in_use_before = getOldGenCommittedBytes();
    const uint64_t ep0 = h->getOldGen().majorEpoch();
    h->minorGC();                                // may run a major too, which `majors_run` counts
    r.gc_ns = explicitNowNs() - t0;
    {
        std::lock_guard<std::recursive_mutex> lock(thread_mutex_);
        r.released_bytes = page_supply_.released_bytes - rel0;
        r.discarded_bytes = (page_work_ ? page_work_->counters().discard_posted_bytes
                                        : page_supply_.discarded_bytes) - dis0;
        r.old_pending_after = page_work_ ? page_work_->counters().pending_bytes : 0;
        r.nursery_committed = nursery_low_committed_ + nursery_high_committed_;
        r.old_high_water = old_gen_committed;
    }
    r.old_in_use_after = getOldGenCommittedBytes();
    r.major_count = h->getOldGen().majorEpoch();
    r.majors_run = r.major_count - ep0;
    if (r.majors_run > 0) r.live_after_mark = h->getOldGen().majorLiveBytes();
    r.minor_count = h->getNursery().minorSeq();
    r.rss_after_discard = r.rss_after = platform::processResidentBytes();
    r.total_ns = explicitNowNs() - t0;
    return r;
}

#if ECO_HEAP_VALIDATE
void Allocator::validatePageWork(const char* where) const {
    if (!page_work_) return;
    auto fail = [&](const char* what, char* p) {
        std::fprintf(stderr, "[heap-validate] page-work %s at %s: extent %p\n", what,
                     where, static_cast<void*>(p));
        std::fflush(stderr);
        std::abort();
    };
    // The ranges every live heap holds, sorted: its blocks and its unassigned pages.
    std::vector<std::pair<char*, char*>> used;
    for (const auto& [tid, h] : thread_heaps_) {
        if (fork_child_ && tid != fork_owner_) continue;   // a dead heap is never read
        const OldGenSpace& og = h->getOldGen();
        for (size_t pos = 0; pos < og.blocks_.size(); ++pos) {
            const BlockInfo& bi = og.blocks_.info(og.blocks_.idAt(pos));
            used.emplace_back(bi.start, bi.end);
        }
        for (const auto& e : og.unassigned_blocks_) used.emplace_back(e.first, e.second);
    }
    std::sort(used.begin(), used.end());
    page_work_->forEachTracked([&](char* p, size_t n, int) {
        // Each tracked extent is in the free list exactly once, with the same size.
        size_t hits = 0;
        for (const auto& fb : old_gen_free_blocks_) {
            if (fb.first == p) {
                ++hits;
                if (fb.second != n) fail("size differs from the free-list extent", p);
            }
        }
        if (hits != 1) fail("tracked extent not exactly once in old_gen_free_blocks_", p);
        // It overlaps no range a heap holds.
        auto it = std::upper_bound(used.begin(), used.end(), std::make_pair(p + n, p + n));
        if (it != used.begin()) {
            --it;
            if (it->second > p && it->first < p + n) fail("tracked extent overlaps a heap block", p);
        }
    });
    // Populate jobs stay inside the old-generation range.
    char* lo_bound = heap_base;
    char* hi_bound = heap_base + nursery_offset;
    page_work_->forEachPopulateInFlight([&](char* lo, char* hi) {
        if (lo < lo_bound || hi > hi_bound || lo >= hi) fail("populate range out of bounds", lo);
    });
}
#endif

#if ENABLE_GC_STATS
GCStats Allocator::getCombinedStats() const {
    std::lock_guard<std::recursive_mutex> lock(thread_mutex_);

    GCStats combined = accumulated_stats_;

    for (const auto& [thread_id, heap] : thread_heaps_) {
        if (fork_child_ && thread_id != fork_owner_) continue;   // a dead heap is never read
        combined.combine(heap->getNursery().getStats());
        // The allocation cursors' pending counts are added to their blocks first.
        heap->getOldGen().syncCursorLiveBytes();
        combined.combine(heap->getOldGen().getStats());
        {
            const LargeObjectSpace& los = heap->getOldGen().largeObjectSpace();
            const LargeObjectSpace::Stats& ls = los.stats();
            combined.los.allocs += ls.allocs;
            combined.los.frees += ls.frees;
            combined.los.alloc_bytes += ls.alloc_bytes;
            combined.los.free_bytes += ls.free_bytes;
            combined.los.object_bytes += ls.object_bytes;
            combined.los.blocks_added += ls.blocks_added;
            combined.los.blocks_removed += ls.blocks_removed;
            combined.los.fit_misses += ls.fit_misses;
            combined.los.aligned_allocs += ls.aligned_allocs;
            combined.los.blocks_now += los.blockCount();
            combined.los.used_bytes_now += los.usedBytesTotal();
        }
        combined.combine(heap->getStats());
    }
    if (runtime_start_ns_ != 0) {
        const uint64_t now_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        combined.wall_time_ns = now_ns - runtime_start_ns_;
    }
    // Both old-generation figures belong to the allocator, not to a heap, so they are read here, not merged.
    combined.oldgen_inuse_peak_bytes = old_gen_in_use_peak_;
    combined.oldgen_hiwater_bytes    = old_gen_committed;

    // The page supply and the helper pool also belong to the allocator.
    combined.page_supply = page_supply_;
    if (page_work_) {
        const gc::PageWorkCounters& c = page_work_->counters();
        combined.page_supply.discarded_bytes = c.discard_posted_bytes;
        combined.page_supply.discarded_extents = c.discard_posted_extents;
        combined.page_supply.fresh_ahead_hit_bytes = c.fresh_ahead_hit_bytes;
        combined.page_supply.fresh_ahead_miss_bytes = c.fresh_ahead_miss_bytes;
        combined.page_supply.pending_peak_bytes = c.pending_peak_bytes;
        const auto& pool = gc::GCHelperPool::instance();
        const auto& ps = pool.stats();
        HelperStatsSnapshot& h = combined.helper;
        h.mode = config_.gc_thread_mode;
        h.threads = pool.threads();
        h.pin_cpu = pool.pinCpu();
        h.jitter_us = pool.jitterUs();
        for (int i = 0; i < HelperStatsSnapshot::kClients; ++i) {
            h.jobs[i] = ps.client[i].jobs.load(std::memory_order_relaxed);
            h.bytes[i] = ps.client[i].bytes.load(std::memory_order_relaxed);
            h.cpu_ns[i] = ps.client[i].cpu_ns.load(std::memory_order_relaxed);
            h.inline_cpu_ns[i] = ps.client[i].inline_cpu_ns.load(std::memory_order_relaxed);
        }
        h.posts = ps.posts.load(std::memory_order_relaxed);
        h.stall_count = ps.stall_count.load(std::memory_order_relaxed);
        h.stall_ns = ps.stall_ns.load(std::memory_order_relaxed);
        h.stall_max_ns = ps.stall_max_ns.load(std::memory_order_relaxed);
        h.stall_outside_pause = ps.stall_outside_pause.load(std::memory_order_relaxed);
        h.stall_outside_pause_ns = ps.stall_outside_pause_ns.load(std::memory_order_relaxed);
        h.reuse_waits = c.reuse_waits;
        h.release_waits = c.release_waits;
        h.slot_full_waits = c.slot_full_waits;
        h.cancelled_bytes = c.cancelled_bytes;
        h.cancelled_extents = c.cancelled_extents;
        h.discard_jobs = c.discard_jobs;
        h.discard_failures = c.discard_failures;
        h.populate_jobs = c.populate_jobs;
        h.populate_bytes = c.populate_posted_bytes;
        h.populate_failures = c.populate_failures;
        h.window_commit_failures = c.window_commit_failures;
        h.populate_supported = c.populate_supported;
        h.commit_ahead_bytes = config_.commit_ahead_bytes;
        h.decommit_delay = config_.decommit_delay_syncs;
        h.pending_cap = config_.decommit_pending_max_bytes;
        h.decommit_delay_majors = config_.decommit_delay_majors;
#if !defined(_WIN32)
        timespec ts;
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) {
            h.process_cpu_ns = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull +
                               static_cast<uint64_t>(ts.tv_nsec);
        }
#endif
    }
    return combined;
}
#endif

// ============================================================================
// Test Access Helper
// ============================================================================

NurserySpace* AllocatorTestAccess::getNursery(Allocator& alloc) {
    ThreadLocalHeap* heap = alloc.getThreadHeap();
    return heap ? &heap->getNursery() : nullptr;
}

OldGenSpace* AllocatorTestAccess::getOldGen(Allocator& alloc) {
    ThreadLocalHeap* heap = alloc.getThreadHeap();
    return heap ? &heap->getOldGen() : nullptr;
}

} // namespace Elm
