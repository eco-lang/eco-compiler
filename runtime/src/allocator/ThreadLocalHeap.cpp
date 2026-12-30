#include "ThreadLocalHeap.hpp"
#include "P1Census.hpp"
#include "Allocator.hpp"
#include "ObjectStack.hpp"
#include "Scopes.hpp"
#include "StackMap.hpp"
#include "StackUnwind.hpp"
#include "StackUnwindCapture.hpp"
#include "StackWalkCheck.hpp"
#include "HeapChildWalk.hpp"
#include "TlaTrace.hpp"   // compiled-out hooks (trace builds only)
#include <unordered_set>
#include <cassert>
#include <cstdio>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if ECO_HEAP_VALIDATE
#include <execinfo.h>   // ECO_LARGE_PTR_TRACE backtraces
#include <fcntl.h>
#include <unistd.h>
#endif
// A C library without <execinfo.h>, such as musl, gets the stand-ins below, with which a backtrace has no frames.
#if defined(__has_include) && __has_include(<execinfo.h>)
#  include <execinfo.h>
#else
/// Stands in for the C library's `backtrace`: writes nothing and returns 0, the number of frames.
[[maybe_unused]] static inline int backtrace(void**, int) { return 0; }
/// Stands in for the C library's `backtrace_symbols`: returns null, which there means failure.
[[maybe_unused]] static inline char** backtrace_symbols(void* const*, int) { return nullptr; }
/// Stands in for the C library's `backtrace_symbols_fd`: writes nothing.
[[maybe_unused]] static inline void backtrace_symbols_fd(void* const*, int, int) {}
#endif
#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace {

/// Returns whether the environment variable `ECO_GC_PHASE_PROFILE` was set to anything but an empty text or `0` when
/// this was first called. If so, each stop-the-world major and each handoff of a mark cycle prints a line that begins
/// with `[gc-profile]` to stderr.
inline bool gcPhaseProfileEnabled() {
    static const bool enabled = []{
        const char* e = std::getenv("ECO_GC_PHASE_PROFILE");
        if (e == nullptr || e[0] == '\0') return false;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return enabled;
}

/// Returns whether check mode is on, as `ThreadLocalHeap::checkStackWalkHere` defines it. The environment variable is
/// read at the first call. In check mode a collection that walks its stack also walks it a second time, and aborts if
/// the two walks differ.
inline bool walkCheckEnabled() {
#if ECO_HEAP_VALIDATE
    return true;
#else
    static const bool enabled = []{
        const char* e = std::getenv("ECO_GC_WALK_CHECK");
        if (e == nullptr || e[0] == '\0') return false;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return enabled;
#endif
}

/// Returns the nanoseconds from `a` to `b`.
inline uint64_t nsBetween(
        const std::chrono::high_resolution_clock::time_point& a,
        const std::chrono::high_resolution_clock::time_point& b) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

}  // namespace

namespace Elm {
ECO_TLA_TRACE_ONLY(namespace gc { extern bool tla_m6; })   // Defined in GCHelperPool.cpp; the fork probe tests it.

#if ENABLE_GC_STATS
/// Adds one to the counter in `stats` for the major-collection trigger `reason`. `Headroom` shares the counter of
/// `GlobalPressure`, and `LiveBudget` that of `GarbageFraction`. `None` counts nothing.
static inline void
recordMajorTriggerReason(GCStats& stats,
                         OldGenSpace::MajorGCTriggerReason reason) {
    switch (reason) {
        case OldGenSpace::MajorGCTriggerReason::Occupancy:
            stats.major_gc_occupancy_triggers++;
            break;
        case OldGenSpace::MajorGCTriggerReason::GlobalPressure:
        case OldGenSpace::MajorGCTriggerReason::Headroom:
            stats.major_gc_global_pressure_triggers++;
            break;
        case OldGenSpace::MajorGCTriggerReason::GarbageFraction:
        case OldGenSpace::MajorGCTriggerReason::LiveBudget:
            stats.major_gc_garbage_triggers++;
            break;
        case OldGenSpace::MajorGCTriggerReason::None:
            break;
    }
}
#endif

/// Returns the recorded reason that stands for the trigger `reason`, or `Unknown` for `None`. There are two
/// enumerations because a major can also have causes that are not triggers, such as a failed allocation.
static inline GCStats::MajorReason
majorReasonTag(OldGenSpace::MajorGCTriggerReason reason) {
    switch (reason) {
        case OldGenSpace::MajorGCTriggerReason::Occupancy:
            return GCStats::MajorReason::Occupancy;
        case OldGenSpace::MajorGCTriggerReason::GlobalPressure:
            return GCStats::MajorReason::GlobalPressure;
        case OldGenSpace::MajorGCTriggerReason::GarbageFraction:
            return GCStats::MajorReason::GarbageFraction;
        case OldGenSpace::MajorGCTriggerReason::LiveBudget:
            return GCStats::MajorReason::LiveBudget;
        case OldGenSpace::MajorGCTriggerReason::Headroom:
            return GCStats::MajorReason::Headroom;
        case OldGenSpace::MajorGCTriggerReason::None:
            break;
    }
    return GCStats::MajorReason::Unknown;
}

[[noreturn]] void ecoFatalWideObject(const char* where, u32 n) {
    std::fprintf(stderr, "[eco] FATAL: %s: %u slots exceeds the wide-object limit (HEAP_019)\n",
                 where, n);
    std::fflush(stderr);
    std::abort();
}

void initHeaderForTagSlow(Header* hdr, Tag tag, size_t size) {
    if (tag == Tag_StringUtf8Leaf) {
        initUtf8LeafHeader(hdr, size);
        GC_STATS_TLH_RECORD_ALLOC(size, tag);
        return;
    }
    zeroNewObject(hdr, size);
    Header h{};
    h.tag = tag;

    switch (tag) {
        case Tag_String:
            // A String of at least `kStringHashSlotMinUnits` units ends in a 4-byte hash slot, which is not room for
            // units.
            h.size = (size >= 12 && (size - 12) / sizeof(u16) >= kStringHashSlotMinUnits)
                ? static_cast<u32>((size - 12) / sizeof(u16))
                : static_cast<u32>((size - sizeof(ElmString)) / sizeof(u16));
            if (size >= 16) std::memset(reinterpret_cast<char*>(hdr) + size - 8, 0, 8);
            break;
        case Tag_StringSlice:
        case Tag_StringRope:
        case Tag_StringUtf8View:
            // The size in bytes does not give the length.
            h.size = 0;
            break;
        case Tag_Hashed:
            // An object of fixed size, with nothing to count.
            h.size = 0;
            break;
        case Tag_Tensor:
            // Final, because `size` is a multiple of 8 and a tensor's words fill it.
            h.size = static_cast<u32>((size - sizeof(ElmTensor)) / 8);
            break;
        case Tag_Custom:
        case Tag_Record: {
            // `W` counts the fields, the extension kind words and the hash slot if there is one.
            const bool isC = tag == Tag_Custom;
            const size_t base = isC ? sizeof(Custom) : sizeof(Record);
            const u32 cap  = isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS;
            const u32 maxN = isC ? CUSTOM_MAX_FIELDS : RECORD_MAX_FIELDS;
            const u32 W = static_cast<u32>((size - base) / sizeof(Unboxable));
            u32 n = 0, k = 0;
            bool slot = false;
            if (!splitPhysicalSlots(W, cap, n, k)) {
                // Perhaps the last word is a hash slot. A `W` that does split can also be such an object, which
                // cannot be told here, so whoever allocates one must write the header again.
                slot = W > 0 && splitPhysicalSlots(W - 1, cap, n, k);
                if (!slot) ecoFatalWideObject(isC ? "initHeaderForTag(Custom)" : "initHeaderForTag(Record)", W);
            }
            if (n > maxN)
                ecoFatalWideObject(isC ? "initHeaderForTag(Custom)" : "initHeaderForTag(Record)", W);
            h.size = n;
            h.unboxed = k;
            if (slot) h.refcount = kHashSlotFlag;
            if (k + slot)
                std::memset(reinterpret_cast<char*>(hdr) + base + size_t(n) * sizeof(Unboxable), 0,
                            size_t(k + slot) * sizeof(Unboxable));
            break;
        }
        case Tag_DynRecord:
            h.size = (size - sizeof(DynRecord)) / sizeof(HPointer);
            break;
        case Tag_FieldGroup:
            h.size = (size - sizeof(FieldGroup)) / sizeof(u32);
            break;
        case Tag_Closure:
            h.size = (size - sizeof(Closure)) / sizeof(Unboxable);
            break;
        default:
            h.size = static_cast<u32>(size);
            break;
    }
    std::memcpy(hdr, &h, sizeof(Header));

    GC_STATS_TLH_RECORD_ALLOC(size, tag);
}

ThreadLocalHeap::ThreadLocalHeap(Allocator* parent,
                                 char* nursery_base, size_t nursery_size,
                                 char* old_gen_base, size_t old_gen_initial_size,
                                 size_t old_gen_max_size,
                                 const HeapConfig* config)
    : parent_(parent)
    , config_(config)
    , nursery_()
    , old_gen_()
{
    assert(parent && "Parent allocator must not be null");
    assert(config && "Config must not be null");
    old_gen_.initialize(parent_, config_);
    nursery_.initialize(this, config_);
    // Marking must tell young objects from old by this heap's nursery, whichever thread it runs on.
    old_gen_.bindNursery(&nursery_);
}

void ThreadLocalHeap::noteLargeAlloc(LargePlacement where, size_t size, uint32_t tag) {
#if ENABLE_GC_STATS
    LargePtrStats& lp = stats_.lp;
    switch (where) {
        case LargePlacement::Nursery:     lp.nursery_allocs++;     lp.nursery_bytes += size; break;
        case LargePlacement::Ylos:        lp.ylos_allocs++;        lp.ylos_bytes += size; break;
        case LargePlacement::Region:      lp.region_allocs++;      lp.region_bytes += size; break;
        case LargePlacement::PointerFree: lp.pointerfree_allocs++; lp.pointerfree_bytes += size; break;
    }
#endif
#if ECO_HEAP_VALIDATE
    // Opened for appending, so that several processes, such as a test's forked children, can write to one file.
    // Closed on exec, so that a program that replaces this one does not inherit it. If the file cannot be opened,
    // nothing is logged.
    static const int trace_fd = [] {
        const char* e = std::getenv("ECO_LARGE_PTR_TRACE");
        if (e == nullptr || e[0] == '\0') return -1;
        if (e[0] == '1' && e[1] == '\0') return 2;
        return ::open(e, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    }();
    if (trace_fd >= 0) {
        static const char* kNames[] = {"nursery", "ylos", "region", "pointer-free"};
        char line[128];
        const int len = std::snprintf(line, sizeof line, "[large-ptr] %s tag=%u size=%zu\n",
                                      kNames[static_cast<int>(where)], tag, size);
        if (len > 0) (void)!::write(trace_fd, line, static_cast<size_t>(len));
        if (trace_fd == 2) {
            void* frames[8];
            const int n = backtrace(frames, 8);
            backtrace_symbols_fd(frames, n, 2);
        }
    }
#else
    (void)size; (void)tag; (void)where;
#endif
}

// TLA-REGION(TLH.destructor) begin
ThreadLocalHeap::~ThreadLocalHeap() {
    // For trace builds: records that the exit of a forked child reached this destructor.
    ECO_TLA_TRACE_ONLY(if (::Elm::gc::tla_m6) ::Elm::tlatrace::probe("m6.tlh.dtor");)
    // The members are destroyed in reverse order, so the old generation goes before the nursery. The tenure job
    // writes into it, so the job must be finished here, while both exist.
    nursery_.tenureTeardown(old_gen_);
    p1::forget(old_gen_);
}
// TLA-REGION(TLH.destructor) end

// ============================================================================
// Allocation.
// ============================================================================

void* ThreadLocalHeap::allocate(size_t size, Tag tag) {
    size = (size + 7) & ~static_cast<size_t>(7);

    if (size >= config_->large_object_threshold) {
        switch (placeLarge(size, tag)) {
            case LargePlacement::PointerFree: return allocateLargePinned(size, tag);
            case LargePlacement::Ylos:        return allocateYoungLarge(size, tag);
            default:
                noteLargeAlloc(LargePlacement::Nursery, size, tag);
                break;
        }
    }

    // The nursery's limit is normally where a collection becomes due, so this one test covers both questions.
    void* obj = nursery_.allocate(size);
    if (obj) {
        initHeaderForTag(getHeader(obj), tag, size);
        return obj;
    }

    minorGC();
    obj = nursery_.allocate(size);
    if (obj) {
        initHeaderForTag(getHeader(obj), tag, size);
        return obj;
    }

    // The survivors left less room below the nursery's limit than this object needs. A second minor collection might
    // make more room, by promoting some of them, but the rest of the extent is there to be used at no such cost.
    nursery_.failSoftUnclamp();
    obj = nursery_.allocate(size);
    if (obj) {
        initHeaderForTag(getHeader(obj), tag, size);
        return obj;
    }

    // An ordinary old object will not do, because its fields may be given young references after this returns, and
    // nothing would record them. A YLOS object is young, so a large object can still go there.
    if (size >= config_->large_object_threshold) {
        return allocateYoungLarge(size, tag);
    }
    heapExhausted("an object in the nursery", size);
}

void* ThreadLocalHeap::allocateSlow(size_t size, Tag tag) {
    size = (size + 7) & ~static_cast<size_t>(7);

    if (size >= config_->large_object_threshold) {
        switch (placeLarge(size, tag)) {
            case LargePlacement::PointerFree: return allocateLargePinned(size, tag);
            case LargePlacement::Ylos:        return allocateYoungLarge(size, tag);
            default:
                noteLargeAlloc(LargePlacement::Nursery, size, tag);
                break;
        }
    }

    minorGC();

    void* obj = nursery_.allocate(size);
    if (obj) {
        initHeaderForTag(getHeader(obj), tag, size);
        return obj;
    }

    nursery_.failSoftUnclamp();
    obj = nursery_.allocate(size);
    if (obj) {
        initHeaderForTag(getHeader(obj), tag, size);
        return obj;
    }

    if (size >= config_->large_object_threshold) {
        return allocateYoungLarge(size, tag);
    }
    heapExhausted("an object in the nursery", size);
}

void* ThreadLocalHeap::allocateSlowRaw(size_t size) {
    size = (size + 7) & ~static_cast<size_t>(7);
    assert(size < config_->large_object_threshold &&
           "allocateSlowRaw: inline-alloc size must be below the LOT threshold");

    minorGC();

    void* obj = nursery_.allocate(size);
    if (obj) {
        return obj;
    }

    nursery_.failSoftUnclamp();
    obj = nursery_.allocate(size);
    if (obj) {
        return obj;
    }

    heapExhausted("an inline allocation in the nursery", size);
}

void ThreadLocalHeap::ensureNursery(size_t n) {
    assert(n <= 4096 && (n & 7) == 0 &&
           "ensureNursery: budget out of inline-alloc bounds");
    GC_STATS_ENSURE_SLOW_CALL(stats_);
    ensureNurseryRoom(n);
}

void ThreadLocalHeap::ensureNurseryRoom(size_t n) {
    if (nursery_.ensureHeadroom(n)) {
        return;
    }

    minorGC();
    if (nursery_.ensureHeadroom(n)) {
        return;
    }

    // In a very small nursery the limit after a collection can be less than `n` bytes away, so use the rest of the
    // extent.
    nursery_.failSoftUnclamp();
    if (nursery_.ensureHeadroom(n)) {
        return;
    }

    heapExhausted("nursery headroom (HEAP_017)", n);
}

void* ThreadLocalHeap::allocateRegionSlow(size_t total) {
    total = (total + 7) & ~static_cast<size_t>(7);

    // `placeLarge` limits the size of a single object. A group may take the whole nursery.
    const bool large = total >= config_->large_object_threshold;
    if (large) {
        noteLargeAlloc(LargePlacement::Region, total, Tag_Closure);
    }

    minorGC();

    void* obj = nursery_.allocate(total);
    if (obj) return obj;

    nursery_.failSoftUnclamp();
    obj = nursery_.allocate(total);
    if (obj) return obj;

    if (large) regionTooLarge(total);
    heapExhausted("a closure group region in the nursery", total);
}

[[noreturn]] void ThreadLocalHeap::regionTooLarge(size_t total) {
    std::fprintf(stderr,
                 "eco: closure group region of %zu bytes exceeds the nursery cap "
                 "(%zu-byte nursery); split the group\n",
                 total, nursery_.capacityBytes());
    std::abort();
}

size_t ThreadLocalHeap::directAllocBudget() const {
    const double f = config_->direct_alloc_minor_budget;
    if (!(f > 0.0)) return 0;
    size_t b = static_cast<size_t>(f * static_cast<double>(nursery_.minorThresholdBytes()));
    // The cap keeps debt collections frequent when the nursery is large. Each step of a running mark cycle waits for
    // a minor collection, so the old generation could otherwise fill before the cycle ends.
    const size_t cap = parent_->getOldGenMaxBytes();
    if (cap != 0) b = std::min(b, cap / 32);
    return std::max<size_t>(b, 1);
}

uint64_t ThreadLocalHeap::deferredFinishFloor() const {
    size_t unit = directAllocBudget();
    if (unit == 0) unit = nursery_.minorThresholdBytes();
    return static_cast<uint64_t>(config_->incremental_mark_deferred_floor * static_cast<double>(unit));
}

void ThreadLocalHeap::noteDirectAlloc(size_t bytes) {
    const uint64_t seq = nursery_.minorSeq();
    if (seq != direct_debt_seq_) {   // A minor collection has started since the last call.
        direct_debt_seq_ = seq;
        direct_debt_bytes_ = 0;
    }
    direct_debt_bytes_ += bytes;
#if ENABLE_GC_STATS
    stats_.direct_debt_bytes_total += bytes;
#endif
    const size_t budget = directAllocBudget();
    if (budget != 0 && direct_debt_bytes_ >= budget && nursery_.requestMinor()) {
#if ENABLE_GC_STATS
        stats_.minor_gc_debt_requests++;
#endif
    }
}

[[noreturn]] void ThreadLocalHeap::heapExhausted(const char* what, size_t size) {
    std::fprintf(stderr,
                 "eco: out of memory: cannot allocate %zu bytes for %s (old generation %zu of %zu bytes in "
                 "use)\n",
                 size, what, parent_->getOldGenCommittedBytes(), parent_->getOldGenMaxBytes());
    std::abort();
}

[[noreturn]] void ThreadLocalHeap::largeBodyExhausted(const char* kind, size_t body_size) {
    std::fprintf(stderr,
                 "eco: out of memory: cannot allocate a %zu-byte large %s body (old generation "
                 "%zu of %zu bytes in use after a minor and a major GC)\n",
                 body_size, kind, parent_->getOldGenCommittedBytes(),
                 parent_->getOldGenMaxBytes());
    std::abort();
}

void* ThreadLocalHeap::allocateYoungLarge(size_t size, Tag tag) {
    noteLargeAlloc(LargePlacement::Ylos, size, tag);
    void* obj = old_gen_.allocateYoungLarge(size, tag, nursery_.minor_color_);
    if (!obj) {
#if ENABLE_GC_STATS
        stats_.major_gc_alloc_failure_triggers++;
#endif
        majorGC(GCStats::MajorReason::AllocFailure);
        obj = old_gen_.allocateYoungLarge(size, tag, nursery_.minor_color_);
    }
    if (!obj) heapExhausted("a large object (YLOS)", size);
    scopes::noteOutsideObject();
    noteDirectAlloc(size);
    return obj;
}

void* ThreadLocalHeap::allocateLargePinned(size_t size, Tag tag) {
    assert(!tagMayHoldPointers(tag) &&
           "allocateLargePinned: pointer-bearing objects go to the nursery or YLOS");
    noteLargeAlloc(LargePlacement::PointerFree, size, tag);
    void* obj = old_gen_.allocateOldLarge(size, tag);
    if (!obj) {
#if ENABLE_GC_STATS
        stats_.major_gc_alloc_failure_triggers++;
#endif
        majorGC(GCStats::MajorReason::AllocFailure);
        obj = old_gen_.allocateOldLarge(size, tag);
    }
    if (!obj) heapExhausted("a large pointer-free object", size);
    noteDirectAlloc(size);
    return obj;
}

HPointer ThreadLocalHeap::allocLargeString(const u16* chars, size_t length) {
    // The header comes first. A minor collection, which allocating the header can cause, treats a body that nothing
    // refers to yet as dead. Nothing between allocating the body and storing it in the header can collect. If there
    // is no body, the header is garbage, and its null body is safe for a collection to meet.
    const size_t body_size = (length * sizeof(u16) + 7) & ~static_cast<size_t>(7);
    for (int attempt = 0;; ++attempt) {
        const size_t header_size = sizeof(LargeStringHeader);
        void* header_obj = allocate(header_size, Tag_LargeStringHeader);
        assert(header_obj && "Failed to allocate large string header in nursery");
        LargeStringHeader* h = static_cast<LargeStringHeader*>(header_obj);
        h->header.size = static_cast<u32>(length);
        h->body = hpFromBits(0);  // The null heap word.
        h->hashSlot = 0;
        h->_padding = 0;
        HPointer header_hp = parent_->wrap(header_obj);

        // This cannot collect, so `header_obj` stays good.
        void* body =
            old_gen_.allocateLargeBody(body_size, length, Tag_String,
                                       nursery_.minor_color_);
        if (!body) {
            if (attempt == 0) {
#if ENABLE_GC_STATS
                stats_.large_body_recover_minors++;
#endif
                minorGC();
                continue;
            }
            if (attempt == 1) {
#if ENABLE_GC_STATS
                stats_.large_body_recover_majors++;
                stats_.major_gc_alloc_failure_triggers++;
#endif
                majorGC(GCStats::MajorReason::AllocFailure);
                continue;
            }
            largeBodyExhausted("string", body_size);
        }

        if (chars && length > 0) {
            std::memcpy(body, chars, length * sizeof(u16));
        }

        h->body = parent_->wrap(body);
        noteDirectAlloc(body_size);
        return header_hp;
    }
}

HPointer ThreadLocalHeap::allocLargeByteBuffer(const u8* data, size_t length, bool blank) {
    // The header comes first, for the reason given in `allocLargeString`.
    const size_t body_size = (length + 7) & ~static_cast<size_t>(7);
    for (int attempt = 0;; ++attempt) {
        const size_t header_size = sizeof(LargeByteHeader);
        void* header_obj = allocate(header_size, Tag_LargeByteHeader);
        assert(header_obj && "Failed to allocate large byte buffer header in nursery");
        LargeByteHeader* h = static_cast<LargeByteHeader*>(header_obj);
        h->header.size = static_cast<u32>(length);
        h->body = hpFromBits(0);  // The null heap word.
        HPointer header_hp = parent_->wrap(header_obj);

        void* body =
            old_gen_.allocateLargeBody(body_size, length, Tag_ByteBuffer,
                                       nursery_.minor_color_);
        if (!body) {
            if (attempt == 0) {
#if ENABLE_GC_STATS
                stats_.large_body_recover_minors++;
#endif
                minorGC();
                continue;
            }
            if (attempt == 1) {
#if ENABLE_GC_STATS
                stats_.large_body_recover_majors++;
                stats_.major_gc_alloc_failure_triggers++;
#endif
                majorGC(GCStats::MajorReason::AllocFailure);
                continue;
            }
            largeBodyExhausted("byte buffer", body_size);
        }

        if (data && length > 0) {
            std::memcpy(body, data, length);
        } else if (length > 0 && !blank) {
            std::memset(body, 0, length);
        }
#if ECO_HEAP_VALIDATE
        else if (length > 0) {
            // The byte 0xD8 is not ASCII, so `finishAsciiOut` finds one that the caller left in what should be ASCII
            // text.
            std::memset(body, 0xD8, length);
        }
#endif

        h->body = parent_->wrap(body);
        noteDirectAlloc(body_size);
        return header_hp;
    }
}

HPointer ThreadLocalHeap::allocExternalLarge(bool isString, ext::Buffer* buf, const void* data, size_t length) {
    // The header comes first, and nothing between allocating the entry and storing it in the header can collect, for
    // the reason given in `allocLargeString`.
    const Tag tag = isString ? Tag_LargeStringHeader : Tag_LargeByteHeader;
    const size_t header_size = isString ? sizeof(LargeStringHeader) : sizeof(LargeByteHeader);
    const size_t payload = isString ? length * sizeof(u16) : length;
    for (int attempt = 0;; ++attempt) {
        void* header_obj = allocate(header_size, tag);
        assert(header_obj && "Failed to allocate an external large header in the nursery");
        Header* hdr = getHeader(header_obj);
        hdr->size = static_cast<u32>(length);
        HPointer* body_word;
        if (isString) {
            auto* h = static_cast<LargeStringHeader*>(header_obj);
            h->hashSlot = 0;
            h->_padding = 0;
            body_word = &h->body;
        } else {
            body_word = &static_cast<LargeByteHeader*>(header_obj)->body;
        }
        *body_word = hpFromBits(0);
        HPointer header_hp = parent_->wrap(header_obj);

        // This cannot collect, so `header_obj` stays good.
        void* entry = old_gen_.allocateExternalEntry(const_cast<void*>(data), buf, payload, nursery_.minor_color_);
        if (!entry) {
            if (attempt == 0) {
                minorGC();
                continue;
            }
            if (attempt == 1) {
                majorGC(GCStats::MajorReason::AllocFailure);
                continue;
            }
            largeBodyExhausted(isString ? "external string" : "external byte buffer", sizeof(ExternalBodyEntry));
        }
        hdr->refcount |= kLargeExternalFlag;
        *body_word = parent_->wrap(entry);
        noteDirectAlloc(sizeof(ExternalBodyEntry) + payload);
        return header_hp;
    }
}

NoCollectBytes ThreadLocalHeap::tryAllocByteBufferNoCollect(size_t length) {
    assert(length > 0 && length <= UINT32_MAX);
    const size_t total = (sizeof(ByteBuffer) + length + 7) & ~static_cast<size_t>(7);
    if (total < config_->large_object_threshold) {
        void* obj = allocateFast(total);
        if (!obj) return NoCollectBytes{hpFromBits(0), nullptr};
        initHeaderForTag(getHeader(obj), Tag_ByteBuffer, total);
        ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
        buf->header.size = static_cast<u32>(length);
        return NoCollectBytes{parent_->wrap(buf), buf->bytes};
    }

    // One attempt in the order of `allocLargeByteBuffer`. If there is no body, the header is garbage.
    void* header_obj = allocateFast(sizeof(LargeByteHeader));
    if (!header_obj) return NoCollectBytes{hpFromBits(0), nullptr};
    initHeaderForTag(getHeader(header_obj), Tag_LargeByteHeader, sizeof(LargeByteHeader));
    LargeByteHeader* h = static_cast<LargeByteHeader*>(header_obj);
    h->header.size = static_cast<u32>(length);
    h->body = hpFromBits(0);
    const size_t body_size = (length + 7) & ~static_cast<size_t>(7);
    void* body = old_gen_.allocateLargeBody(body_size, length, Tag_ByteBuffer, nursery_.minor_color_);
    if (!body) return NoCollectBytes{hpFromBits(0), nullptr};
    h->body = parent_->wrap(body);
    noteDirectAlloc(body_size);
    return NoCollectBytes{parent_->wrap(header_obj), largeBytesData(h)};
}

void* ThreadLocalHeap::allocatePermanent(size_t size, Tag tag) {
    size = (size + 7) & ~static_cast<size_t>(7);
    if (size >= config_->large_object_threshold) {
        void* big = old_gen_.allocateOldLarge(size, tag);
        if (!big) heapExhausted("a large permanent object", size);
        return big;
    }
    void* obj = old_gen_.allocate(size);
    if (obj) {
        GC_STATS_OLDGEN_DIRECT_RECORD_ALLOC(stats_, size);
        Header* hdr = getHeader(obj);
        u32 saved_color = hdr->color;
        initHeaderForTag(hdr, tag, size);
        // `OldGenSpace::allocate` gave the cell its mark colour, which `initHeaderForTag` has just cleared.
        Header h = loadHeaderRelaxed(hdr);
        h.color = saved_color;
        storeHeaderRelaxed(hdr, h);
        return obj;
    }

    heapExhausted("a permanent object", size);
}

// ============================================================================
// Collection.
// ============================================================================

bool ThreadLocalHeap::shouldCollectAtSafepoint() const {
    if (force_gc_)
        return true;
    if (isNurseryNearFull(config_->nursery_gc_threshold))
        return true;
    return old_gen_.shouldTriggerMajorGC();
}

void ThreadLocalHeap::collectAtSafepoint() {
    force_gc_ = false;
    // A minor collection looks at the major triggers itself when it ends.
    if (isNurseryNearFull(config_->nursery_gc_threshold)) {
        minorGC();
    } else {
        const auto reason = old_gen_.evaluateMajorGCTrigger();
        if (reason != OldGenSpace::MajorGCTriggerReason::None) {
#if ENABLE_GC_STATS
            recordMajorTriggerReason(stats_, reason);
#endif
            majorGC(majorReasonTag(reason));
        }
    }
}

#if ENABLE_GC_PHASE_TIMERS
/// A scope that times one collection call and, when the outermost of nested ones ends, records the whole as one
/// pause. A minor collection that runs a major is thus one pause.
///
/// It refers to its heap, which must outlive it. It must not be copied, because each destruction ends one call.
struct GCPauseScope {
    ThreadLocalHeap& h;   ///< Not owned.
    /// Begins a call on `heap`, which is a major if `is_major` and otherwise a minor. Starts the clock if it is the
    /// outermost.
    GCPauseScope(ThreadLocalHeap& heap, bool is_major) : h(heap) {
        if (h.gc_depth_++ == 0) {
            h.pause_start_ns_ = GCStats::nowSinceProcessStartNs();
            h.pause_saw_minor_ = false;
            h.pause_saw_major_ = false;
            h.pause_saw_t0_ = h.pause_saw_slice_ = h.pause_saw_handoff_ = false;
            h.pause_cpu_start_ns_ = gc::GCHelperPool::threadCpuNs();
        }
        (is_major ? h.pause_saw_major_ : h.pause_saw_minor_) = true;
    }
    ~GCPauseScope() {
        if (--h.gc_depth_ == 0) {
            const uint64_t now = GCStats::nowSinceProcessStartNs();
            uint8_t kind = h.pause_saw_minor_ ? (h.pause_saw_major_ ? 1 : 0) : 2;
            // A minor pause with cycle work is named after the last part of the cycle in it.
            if (kind == 0) {
                if (h.pause_saw_handoff_) kind = 5;
                else if (h.pause_saw_t0_) kind = 3;
                else if (h.pause_saw_slice_) kind = 4;
            }
            h.recordPause(h.pause_start_ns_, now - h.pause_start_ns_, kind);
            // The heap keeps the mutator's CPU time in pauses, and its total up to the end of the last pause.
            const uint64_t cpu = gc::GCHelperPool::threadCpuNs();
            ConcMarkStats& c = h.old_gen_.getStats().cm;
            c.mutator_pause_cpu_ns += cpu - h.pause_cpu_start_ns_;
            c.mutator_cpu_ns = cpu;
        }
    }
};

void ThreadLocalHeap::recordPause(uint64_t start_ns, uint64_t dur_ns, uint8_t kind) {
    stats_.tg.addPause(start_ns, dur_ns, kind);
    if (gcEventLogEnabled()) {
        gcEventLogPause(stats_.tg.pause_count, start_ns, dur_ns, kind);
    }
}

void ThreadLocalHeap::recordMinorPhases(MinorGCRecord& rec) {
    rec.pause_ns = GCStats::nowSinceProcessStartNs() - rec.start_ns;
    const auto& names = nursery_.getRootSet().getExternalRootScannerNames();
    stats_.tg.addMinor(rec, names.data(), names.size());
    if (gcEventLogEnabled()) {
        gcEventLogMinor(rec, nursery_.getStats().minor_gc_count, names.data(), names.size());
    }
}
#endif

/// A scope for one collection call that ends the pause when the outermost of nested ones ends, by reporting the sync
/// point to `Allocator::onGCPauseEnd`.
///
/// Each collection function declares it after its `GCPauseScope`, so that it is destroyed first and the time of the
/// sync point's work counts as part of the pause. It refers to the heap and its allocator, which must outlive it. It
/// must not be copied, because each destruction ends one call.
struct PauseEndHook {
    ThreadLocalHeap& h;   ///< Not owned.
    Allocator* parent;    ///< Not owned. Never null.
    /// Begins a collection call on `heap`, whose allocator is `p`. Aborts if a no-collection region is open.
    PauseEndHook(ThreadLocalHeap& heap, Allocator* p) : h(heap), parent(p) {
        // A stack walk may stop at the first host frame without a sign, and so miss the roots in every frame beyond
        // it.
        if (__builtin_expect(h.no_collect_depth_ != 0, 0)) {
            std::fprintf(stderr, "[gc] FATAL: a collection started inside a host callback (HEAP_083)\n");
            std::fflush(stderr);
            std::abort();
        }
        ++h.pause_depth_;
        ++h.gc_epoch_;
    }
    ~PauseEndHook() {
        if (--h.pause_depth_ == 0) {
            const bool had_major = h.pause_had_major_;
            h.pause_had_major_ = false;
            parent->onGCPauseEnd(h, had_major);
        }
    }
};

// TLA-REGION(TLH.majorGCAndShrink) begin
// The `PauseEndHook` here is the outermost one, and that of the nested `majorGC` an inner one. So there is one sync
// point, and it comes after the sweep and the shrink.
ThreadLocalHeap::ReleaseTimings ThreadLocalHeap::majorGCAndShrink() {
#if ECO_HEAP_VALIDATE
    assertOwner("majorGCAndShrink");
#endif
    if (pause_depth_ != 0) {
        std::fprintf(stderr, "[gc] FATAL: explicit release inside a GC pause (HEAP_076)\n");
        std::fflush(stderr);
        std::abort();
    }
#if ENABLE_GC_PHASE_TIMERS
    GCPauseScope pause_scope(*this, /*is_major=*/true);
#endif
    PauseEndHook pause_end(*this, parent_);
    auto now = []() -> uint64_t {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    ReleaseTimings t{};
    uint64_t s = now();
    majorGC(GCStats::MajorReason::Explicit);
    t.gc_ns = now() - s;
    s = now();
    old_gen_.finishSweepForRelease();
    t.sweep_ns = now() - s;
    s = now();
    const size_t u0 = parent_->getOldGenCommittedBytes();
    old_gen_.shrinkToFloorForRelease();
    const size_t u1 = parent_->getOldGenCommittedBytes();
    t.shrink_released = u0 > u1 ? u0 - u1 : 0;
    t.shrink_ns = now() - s;
    return t;
}
// TLA-REGION(TLH.majorGCAndShrink) end

#if ECO_HEAP_VALIDATE
void ThreadLocalHeap::assertOwner(const char* where) const {
    if (owner_ != std::thread::id() && owner_ != std::this_thread::get_id()) {
        std::fprintf(stderr, "[heap-validate] HEAP_007: heap used by a non-owner (%s; CR-031)\n", where);
        std::fflush(stderr);
        std::abort();
    }
}
#endif

// TLA-REGION(TLH.minorGC) begin
void ThreadLocalHeap::minorGC() {
#if ECO_HEAP_VALIDATE
    assertOwner("minorGC");
#endif
#if ENABLE_GC_PHASE_TIMERS
    GCPauseScope pause_scope(*this, /*is_major=*/false);
    MinorGCRecord rec;
    rec.start_ns = GCStats::nowSinceProcessStartNs();
#endif
    PauseEndHook pause_end(*this, parent_);
    ECO_TLA_TRACE("minor", "cyc", old_gen_.cycleActive());   // the pause begins
    if (Allocator::heapTraceEnabled()) {
        parent_->dumpHeapState("minorGC begin");
    }
    StackWalkCounts sw = collectStackRootsFromStackMap();
#if ENABLE_GC_PHASE_TIMERS
    rec.stack_walk_ns = GCStats::nowSinceProcessStartNs() - rec.start_ns;
    rec.frames_walked = sw.frames_walked;
    rec.frames_matched = sw.frames_matched;
    rec.stack_slots = sw.slots;
    // The earlier job's results must be in the heap before the nursery is collected.
    if (nursery_.regionMode()) {
        rec.rg_region = 1;
        nursery_.tenureJoin(old_gen_, 0, &rec);
    }
    nursery_.minorGC(old_gen_, stack_map_roots_, &rec);
    recordMinorPhases(rec);
#else
    (void)sw;
    if (nursery_.regionMode()) nursery_.tenureJoin(old_gen_, 0, nullptr);
    nursery_.minorGC(old_gen_, stack_map_roots_, nullptr);
#endif
    // Launches this minor's tenure job on every way out below. It must come after any work on the old generation,
    // because from then on the job may be writing there.
    struct TenureLaunchScope {
        ThreadLocalHeap& h;
        ~TenureLaunchScope() {
            if (h.nursery_.regionMode()) h.nursery_.tenureLaunch(h.old_gen_);
        }
    } tenure_launch{*this};
    if (Allocator::heapTraceEnabled()) {
        parent_->dumpHeapState("minorGC end");
    }
    // This updates the promotion estimate, which the triggers below read.
    old_gen_.notePacingMinorEnd();

    // Work on the old generation is decided here, at the end of every minor. If a cycle is running, its step is that
    // work, and no trigger is looked at, even if the step ends the cycle.
    if (old_gen_.cycleActive()) {
        stepMarkCycle();
        return;
    }
    if (__builtin_expect(test_force_major_trigger_, 0)) {
        test_force_major_trigger_ = false;
        if (useMarkCycle()) startMarkCycle(GCStats::MajorReason::Forced);
        else majorGC(GCStats::MajorReason::Forced);
        return;
    }
    const auto reason = old_gen_.evaluateMajorGCTrigger();
    if (reason != OldGenSpace::MajorGCTriggerReason::None) {
#if ENABLE_GC_STATS
        recordMajorTriggerReason(stats_, reason);
#endif
        if (useMarkCycle()) {
            startMarkCycle(majorReasonTag(reason));
        } else {
            majorGC(majorReasonTag(reason));
        }
    }
}
// TLA-REGION(TLH.minorGC) end

// TLA-REGION(TLH.majorGC) begin
void ThreadLocalHeap::majorGC(GCStats::MajorReason reason) {
#if ECO_HEAP_VALIDATE
    assertOwner("majorGC");
#endif
#if ENABLE_GC_PHASE_TIMERS
    GCPauseScope pause_scope(*this, /*is_major=*/true);
#endif
    PauseEndHook pause_end(*this, parent_);
    ECO_TLA_TRACE("major", "cyc", old_gen_.cycleActive());   // before a running cycle is joined
    pause_had_major_ = true;
    // The mark must see the copies that the tenure job made.
    if (nursery_.regionMode()) nursery_.tenureJoin(old_gen_, 1, nullptr);
    // A cycle keeps whatever died after its t0. This major was asked for to free what is dead now, so the running
    // cycle is finished and the major is still done.
    if (old_gen_.cycleActive()) {
        finishMarkCycleNow(OldGenSpace::CycleFinish::Join);
    }
    const bool profile_phases = gcPhaseProfileEnabled();

    if (Allocator::heapTraceEnabled())
        parent_->dumpHeapState("majorGC begin");

#if ENABLE_GC_STATS
    auto gc_start = GC_STATS_TIMER_START();
    // Recorded before the mark changes them.
    stats_.beginMajorGCEvent(reason,
                             old_gen_.getAllocatedBytes(),
                             old_gen_.getCommittedBytes());
#endif

    // The clock is always read. The system is asked for the counts below only when profiling is on.
    auto t_enter = std::chrono::high_resolution_clock::now();
    long pf_enter_minor = 0, pf_enter_major = 0;
    long ctx_enter_vol = 0, ctx_enter_invol = 0;
#if defined(RUSAGE_THREAD)
    // Where `RUSAGE_THREAD` does not exist, the page-fault and context-switch counts are printed as 0.
    struct rusage ru_enter;
    if (profile_phases && getrusage(RUSAGE_THREAD, &ru_enter) == 0) {
        pf_enter_minor = ru_enter.ru_minflt;
        pf_enter_major = ru_enter.ru_majflt;
        ctx_enter_vol  = ru_enter.ru_nvcsw;
        ctx_enter_invol = ru_enter.ru_nivcsw;
    }
#endif

    collectStackRootsFromStackMap();

    RootSet& root_set = nursery_.getRootSet();

    const std::unordered_set<HPointer*>& roots = collectRoots();
    const std::unordered_set<uint64_t*>& jit_roots = root_set.getJitRoots();

    auto t_after_root_collect = std::chrono::high_resolution_clock::now();

    p1::verifyOldGen(old_gen_, "major-start");

#if ENABLE_GC_STATS
    old_gen_.startMark(roots, jit_roots, *parent_, stats_);
#else
    old_gen_.startMark(roots, jit_roots, *parent_);
#endif

    size_t stackmap_roots_pushed = 0;
    size_t stackrange_roots_pushed = 0;
    size_t external_roots_pushed = 0;

    forEachMajorRoot(root_set, [&](HPointer& hp, int kind) {
        old_gen_.markHPointer(hp);
        if (kind == 0) ++stackmap_roots_pushed;
        else if (kind == 1) ++stackrange_roots_pushed;
        else ++external_roots_pushed;
    });

    auto t_after_root_push = std::chrono::high_resolution_clock::now();

    Elm::MajorGCPhaseProfile phase_profile;
#if ENABLE_GC_STATS
    // Statistics builds always need the phase times, for the record of this major.
    (void)profile_phases;
    old_gen_.finishMarkAndSweep(stats_, phase_profile);
#else
    if (profile_phases) {
        old_gen_.finishMarkAndSweep(phase_profile);
    } else {
        old_gen_.finishMarkAndSweep();
    }
#endif

    // A nursery survivor that this mark did not reach is dead, and old objects that it refers to may have been freed.
    // Those in Young extents, builders apart, become fillers, so that a later walk of those extents does not follow
    // their references.
    if (nursery_.regionMode()) nursery_.zapDeadAfterMajor(old_gen_);

    auto t_done = std::chrono::high_resolution_clock::now();

#if ENABLE_GC_STATS
    uint64_t elapsed_ns = GC_STATS_TIMER_ELAPSED_NS(gc_start);
    GC_STATS_MAJOR_RECORD_GC_END(stats_, elapsed_ns);
    stats_.recordMajorGCEvent(
        nsBetween(t_enter, t_done),
        nsBetween(t_enter, t_after_root_collect),
        nsBetween(t_after_root_collect, t_after_root_push),
        phase_profile.mark_ns,
        phase_profile.sweep_ns,
        phase_profile.capacity_ns,
        old_gen_.getAllocatedBytes(),
        phase_profile.live_bytes_after,
        phase_profile.garbage_bytes,
        phase_profile.alldead_bytes_released,
        phase_profile.shrink_bytes_released,
        phase_profile.mark_units_done,
        phase_profile.mark_stack_peak,
        phase_profile.blocks_scanned,
        nursery_.getStats().minor_gc_count,
        nursery_.getStats().objects_promoted);
#if ENABLE_GC_PHASE_TIMERS
    if (gcEventLogEnabled() && stats_.major_gc_events_used > 0) {
        const GCStats::MajorGCEvent& ev =
            stats_.major_gc_events[stats_.major_gc_events_used - 1];
        gcEventLogMajor(ev.seq, ev.start_ns, ev.total_ns, ev.mark_ns, ev.sweep_ns,
                        ev.root_scan_ns + ev.root_push_ns, gcMajorReasonName(ev.reason));
    }
#endif
#endif

    if (profile_phases) {
        long pf_minor_delta = 0, pf_major_delta = 0;
        long ctx_vol_delta = 0, ctx_invol_delta = 0;
#if defined(RUSAGE_THREAD)
        struct rusage ru_done;
        if (getrusage(RUSAGE_THREAD, &ru_done) == 0) {
            pf_minor_delta = ru_done.ru_minflt - pf_enter_minor;
            pf_major_delta = ru_done.ru_majflt - pf_enter_major;
            ctx_vol_delta  = ru_done.ru_nvcsw - ctx_enter_vol;
            ctx_invol_delta = ru_done.ru_nivcsw - ctx_enter_invol;
        }
#else
        (void)pf_enter_minor; (void)pf_enter_major;
        (void)ctx_enter_vol;  (void)ctx_enter_invol;
#endif

        const uint64_t total_ns      = nsBetween(t_enter, t_done);
        const uint64_t root_scan_ns  = nsBetween(t_enter, t_after_root_collect);
        const uint64_t root_push_ns  = nsBetween(t_after_root_collect, t_after_root_push);
        // Printed beside the mark and sweep times, which are measured inside this span, as a check on them.
        const uint64_t finish_ns     = nsBetween(t_after_root_push, t_done);
        const uint64_t accounted_ns  = root_scan_ns + root_push_ns
                                     + phase_profile.mark_ns
                                     + phase_profile.sweep_ns;
        const int64_t  unaccounted_ns =
            static_cast<int64_t>(total_ns) - static_cast<int64_t>(accounted_ns);

        // Only statistics builds number the majors.
#if ENABLE_GC_STATS
        const unsigned long long major_gc_seq = (unsigned long long)stats_.major_gc_count;
#else
        const unsigned long long major_gc_seq = 0;
#endif

        std::fprintf(stderr,
            "[gc-profile] major #%llu total=%.3fms"
            " root_scan=%.3fms (long=%zu jit=%zu)"
            " root_push=%.3fms (stackmap=%zu range=%zu external=%zu)"
            " mark=%.3fms (iters=%llu peak_stack=%zu)"
            " sweep=%.3fms (blocks=%zu live=%zu garbage=%zu)"
            " alldead=%zu/%zub demoted=%zu/%zub"
            " initial_sweep=%zub sweep_pending=%zub"
            " finish_block=%.3fms"
            " unaccounted=%.3fms"
            " minor_pf=%ld major_pf=%ld vol_csw=%ld invol_csw=%ld\n",
            major_gc_seq,
            total_ns / 1.0e6,
            root_scan_ns / 1.0e6,
            roots.size(),
            jit_roots.size(),
            root_push_ns / 1.0e6,
            stackmap_roots_pushed,
            stackrange_roots_pushed,
            external_roots_pushed,
            phase_profile.mark_ns / 1.0e6,
            (unsigned long long)phase_profile.mark_iterations,
            phase_profile.mark_stack_peak,
            phase_profile.sweep_ns / 1.0e6,
            phase_profile.blocks_scanned,
            phase_profile.live_bytes_after,
            phase_profile.garbage_bytes,
            phase_profile.alldead_blocks_released,
            phase_profile.alldead_bytes_released,
            phase_profile.demoted_blocks,
            phase_profile.demoted_bytes,
            phase_profile.initial_sweep_budget_bytes,
            phase_profile.sweep_pending_blocks,
            finish_ns / 1.0e6,
            unaccounted_ns / 1.0e6,
            pf_minor_delta,
            pf_major_delta,
            ctx_vol_delta,
            ctx_invol_delta);
        std::fflush(stderr);
    }

    if (Allocator::heapTraceEnabled())
        parent_->dumpHeapState("majorGC end");
}
// TLA-REGION(TLH.majorGC) end

bool ThreadLocalHeap::isNurseryNearFull(float threshold) const {
    // The present capacity, since the nursery grows.
    size_t total_capacity = nursery_.from_capacity_bytes_;
    size_t usage = nursery_.objectBytesAllocated();
    return usage >= static_cast<size_t>(total_capacity * threshold);
}


template <typename F>
void ThreadLocalHeap::forEachMajorRoot(RootSet& root_set, F&& f) {
    for (HPointer* slot : stack_map_roots_.get()) f(*slot, 0);
    for (const auto& range : root_set.getStackRootRanges()) {
        HPointer* base = range.base;
        uint64_t mask = range.hpointer_mask;
        for (size_t i = 0; i < range.count; ++i) {
            if (stackRangeSlotIsRoot(mask, i)) f(base[i], 1);
        }
    }
    for (HPointer* slot : root_set.getSingleRoots()) f(*slot, 1);
    // A scanner reports 64-bit words of storage outside the heap. The object stack's must leave none out here.
    const ObjectStack::ScanAll scan_all;
    for (auto& scanner : root_set.getExternalRootScanners()) {
        scanner([&f](uint64_t& ref) {
            HPointer hp;
            std::memcpy(&hp, &ref, sizeof(hp));
            f(hp, 2);
        });
    }
}

// ============================================================================
// The incremental mark cycle.
// ============================================================================

/// Returns the steady clock's time in nanoseconds. Only the difference of two such times means anything.
static inline uint64_t cycleNowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void ThreadLocalHeap::notePauseCycleWork(int what) {
#if ENABLE_GC_PHASE_TIMERS
    if (what == 0) pause_saw_t0_ = true;
    else if (what == 1) pause_saw_slice_ = true;
    else pause_saw_handoff_ = true;
#else
    (void)what;
#endif
}

// TLA-REGION(TLH.startMarkCycle) begin
void ThreadLocalHeap::startMarkCycle(GCStats::MajorReason reason) {
    const uint64_t t_start = cycleNowNs();
#if ENABLE_GC_STATS
    stats_.beginMajorGCEvent(reason, old_gen_.getAllocatedBytes(),
                             old_gen_.getCommittedBytes());
#else
    (void)reason;
#endif
    // Finds the same slots as the walk that began this pause. The minor collection has updated what they hold.
    collectStackRootsFromStackMap();
    RootSet& root_set = nursery_.getRootSet();
    p1::verifyOldGen(old_gen_, "cycle-start");

    // With incremental marking off, a cycle is used only to mark on several threads, and it has no steps.
    const uint32_t slices = config_->incremental_mark ? config_->incremental_mark_slices : 0;
    old_gen_.beginMarkCycle(*parent_, slices);
    ECO_TLA_TRACE("t0", "T", slices);   // the greys of the snapshot follow
    cycle_t0_wall_ns_ = t_start;
    cycle_mark_ns_ = 0;
    cycle_inpause_ns_ = 0;

    // The snapshot greys the old objects that the roots refer to. In snapshot mode a reference to a young object is
    // dropped, because every young object is visited below and the old objects it refers to are greyed then.
    old_gen_.setSnapshotMode(true);
    for (HPointer* root : root_set.getRoots()) old_gen_.markHPointer(*root);
    for (uint64_t* root : root_set.getJitRoots()) old_gen_.markJitRootRaw(*root, *parent_);
    forEachMajorRoot(root_set, [&](HPointer& hp, int kind) {
        if (kind == 2 && test_snapshot_skip_external_) return;
        old_gen_.markHPointer(hp);
    });
    old_gen_.snapshotYoungLarge();
    size_t surv_bytes = 0;
    size_t survivors = 0;
    if (!test_snapshot_skip_young_walk_) {
        // In region mode this includes the survivors that this pause's tenure job is about to promote. They are still
        // young.
        survivors = nursery_.forEachYoung(
            [&](void* obj) { old_gen_.markChildren(obj); }, &surv_bytes);
    }
    old_gen_.setSnapshotMode(false);
#if ENABLE_GC_STATS
    old_gen_.getStats().im.t0_survivors += survivors;
    old_gen_.getStats().im.t0_survivor_bytes += surv_bytes;
#else
    (void)survivors;
#endif
#if ECO_HEAP_VALIDATE
    // At the handoff, every old object that can be reached now must be marked. The list is dropped if it was cut
    // short.
    {
        bool complete = false;
        old_gen_.cycle_t0_reach_ = traceOldReachableForValidation(&complete);
        if (!complete) old_gen_.cycle_t0_reach_.clear();
    }
#endif
    // This must be the last of the t0 work. It may start markers in the background, and nothing else that this pause
    // does to the mark may run beside them.
    ECO_TLA_TRACE("t0end", "greys", old_gen_.markStackSize());   // no marker is running yet
    old_gen_.afterSnapshot();
    notePauseCycleWork(0);
    const uint64_t dur = cycleNowNs() - t_start;
    cycle_mark_ns_ += dur;
    cycle_inpause_ns_ += dur;
#if ENABLE_GC_STATS
    {
        IncrMarkStats& im = old_gen_.getStats().im;
        im.t0_ns_total += dur;
        if (dur > im.t0_ns_max) im.t0_ns_max = dur;
    }
#endif
    // With no steps, no later pause would finish the cycle.
    if (slices == 0) {
        finishMarkCycleNow(OldGenSpace::CycleFinish::Schedule);
    }
}
// TLA-REGION(TLH.startMarkCycle) end

// TLA-REGION(TLH.stepMarkCycle) begin
void ThreadLocalHeap::stepMarkCycle() {
    old_gen_.noteCycleMinorEnd();
    if (old_gen_.cycleState() == OldGenSpace::CycleState::HandoffDue) {
        completeMarkCycle(OldGenSpace::CycleFinish::Schedule);
        return;
    }
    if (old_gen_.cyclePressureFinishDue()) {
        finishMarkCycleNow(OldGenSpace::CycleFinish::Pressure);
        return;
    }
    // The cycle has put off freeing too many dead bodies and YLOS objects. It is finished as it is for lack of
    // memory, and recorded with the same reason. The test comes before the step because the step may join the
    // background markers.
    if (old_gen_.cycleDeferredFinishDue(deferredFinishFloor())) {
#if ENABLE_GC_STATS
        old_gen_.getStats().im.finish_deferred++;
#endif
        finishMarkCycleNow(OldGenSpace::CycleFinish::Pressure);
        return;
    }
    const uint64_t t_start = cycleNowNs();
    const bool conc = old_gen_.concurrentCycle();
    (void)old_gen_.cycleStep();
#if ECO_HEAP_VALIDATE
    // The check reads the counts of every marker, so it cannot run beside background markers.
    if (old_gen_.bgEpisode() != OldGenSpace::BgEpisode::Running) {
        old_gen_.validateCycleUniformLive("mark slice", /*exact=*/false);
    }
#endif
    // A pause in which a concurrent step did no marking is logged as a plain minor one, and its time is not charged
    // to the cycle.
    if (conc && !old_gen_.lastStepHadPauseWork()) return;
    notePauseCycleWork(1);
    const uint64_t dur = cycleNowNs() - t_start;
    cycle_mark_ns_ += dur;
    cycle_inpause_ns_ += dur;
#if ENABLE_GC_STATS
    {
        IncrMarkStats& im = old_gen_.getStats().im;
        im.slice_ns_total += dur;
        if (dur > im.slice_ns_max) im.slice_ns_max = dur;
    }
#endif
}
// TLA-REGION(TLH.stepMarkCycle) end

// TLA-REGION(TLH.finishMarkCycleNow) begin
void ThreadLocalHeap::finishMarkCycleNow(OldGenSpace::CycleFinish why) {
    assert(old_gen_.cycleActive());
    assert(!old_gen_.in_slice_ && "IM9: a join inside a mark slice");
    ECO_TLA_TRACE(why == OldGenSpace::CycleFinish::Pressure ? "pressure"
                  : why == OldGenSpace::CycleFinish::Join ? "join" : "finish",
                  "marking", old_gen_.cycleState() == OldGenSpace::CycleState::Marking);
    if (old_gen_.cycleState() == OldGenSpace::CycleState::Marking) {
        const uint64_t t_start = cycleNowNs();
        old_gen_.drainCycleMark();
        const uint64_t dur = cycleNowNs() - t_start;
        cycle_mark_ns_ += dur;
        cycle_inpause_ns_ += dur;
    }
    completeMarkCycle(why);
}
// TLA-REGION(TLH.finishMarkCycleNow) end

// TLA-REGION(TLH.completeMarkCycle) begin
void ThreadLocalHeap::completeMarkCycle(OldGenSpace::CycleFinish why) {
#if ECO_HEAP_VALIDATE
    // Nothing has been freed yet, so both what could be reached at t0 and what can be reached now must be marked.
    old_gen_.assertAllMarked(old_gen_.cycle_t0_reach_, "IM1 reachable at t0");
    old_gen_.cycle_t0_reach_.clear();
    {
        bool complete = false;
        std::vector<void*> now = traceOldReachableForValidation(&complete);
        if (complete) old_gen_.assertAllMarked(now, "IM2 reachable at handoff");
    }
#endif
#if ENABLE_GC_STATS
    {
        IncrMarkStats& im = old_gen_.getStats().im;
        if (why == OldGenSpace::CycleFinish::Schedule) im.finish_schedule++;
        else if (why == OldGenSpace::CycleFinish::Pressure) im.finish_pressure++;
        else im.finish_join++;
    }
#else
    (void)why;
#endif
    const uint64_t units = old_gen_.cycleUnitsDone();
    const uint32_t span_minors = old_gen_.cycleMinorsSinceT0();
    const uint64_t deferred = old_gen_.cycleDeferredBytes();   // read before the handoff frees them
#if ENABLE_GC_STATS
    {
        IncrMarkStats& im = old_gen_.getStats().im;
        if (deferred > im.deferred_bytes_at_finish_max) im.deferred_bytes_at_finish_max = deferred;
    }
#endif
    const uint64_t t_start = cycleNowNs();
    MajorGCPhaseProfile prof;
#if ENABLE_GC_STATS
    old_gen_.handoffMarkCycle(&stats_, &prof);
#else
    old_gen_.handoffMarkCycle(nullptr, &prof);
#endif
    // Logged after the handoff, during which a trace build records the marks that it frees by.
    ECO_TLA_TRACE("handoff", "k", span_minors,
                  "why", why == OldGenSpace::CycleFinish::Pressure ? "pressure"
                         : why == OldGenSpace::CycleFinish::Join ? "join" : "schedule");
    pause_had_major_ = true;   // for the sync point, a cycle is one major, counted at its handoff
    notePauseCycleWork(2);
    const uint64_t dur = cycleNowNs() - t_start;
    if (gcPhaseProfileEnabled()) {
        std::fprintf(stderr,
            "[gc-profile] cycle handoff units=%llu span_minors=%u handoff=%.3fms"
            " tail_sweep=%.3fms live=%zu garbage=%zu alldead=%zu/%zub demoted=%zu/%zub"
            " sweep_pending=%zu deferred=%llu\n",
            (unsigned long long)units, span_minors, dur / 1e6, prof.sweep_ns / 1e6,
            prof.live_bytes_after, prof.garbage_bytes, prof.alldead_blocks_released,
            prof.alldead_bytes_released, prof.demoted_blocks, prof.demoted_bytes,
            prof.sweep_pending_blocks, (unsigned long long)deferred);
        std::fflush(stderr);
    }
    cycle_inpause_ns_ += dur;
#if ENABLE_GC_STATS
    {
        IncrMarkStats& im = old_gen_.getStats().im;
        im.handoff_ns_total += dur;
        if (dur > im.handoff_ns_max) im.handoff_ns_max = dur;
    }
    GC_STATS_MAJOR_RECORD_GC_END(stats_, cycle_inpause_ns_);
    stats_.recordMajorGCEvent(
        cycle_inpause_ns_,
        /*root_scan_ns=*/0,
        /*root_push_ns=*/0,
        cycle_mark_ns_,
        prof.sweep_ns,
        prof.capacity_ns,
        old_gen_.getAllocatedBytes(),
        prof.live_bytes_after,
        prof.garbage_bytes,
        prof.alldead_bytes_released,
        prof.shrink_bytes_released,
        units,
        /*mark_stack_peak=*/0,
        prof.blocks_scanned,
        nursery_.getStats().minor_gc_count,
        nursery_.getStats().objects_promoted);
#if ENABLE_GC_PHASE_TIMERS
    if (gcEventLogEnabled() && stats_.major_gc_events_used > 0) {
        const GCStats::MajorGCEvent& ev =
            stats_.major_gc_events[stats_.major_gc_events_used - 1];
        gcEventLogMajor(ev.seq, ev.start_ns, ev.total_ns, ev.mark_ns, ev.sweep_ns,
                        ev.root_scan_ns + ev.root_push_ns, gcMajorReasonName(ev.reason));
        // The columns of the event log are fixed, so the cycle's progress and pacing go into its reason column, as
        // `key=value` pairs.
        const OldGenSpace::CycleProgress cp = old_gen_.cycleProgress();
        char reason[256];
        std::snprintf(reason, sizeof reason,
            "%s;done_k=%u;bg_units=%llu;assists=%llu;assist_units=%llu;closing_units=%llu;%s",
            why == OldGenSpace::CycleFinish::Schedule ? "schedule"
            : why == OldGenSpace::CycleFinish::Pressure ? "pressure" : "join",
            cp.done_k, (unsigned long long)cp.bg_units, (unsigned long long)cp.assists,
            (unsigned long long)cp.assist_units, (unsigned long long)cp.closing_units,
            old_gen_.pacingSnapshot().c_str());
        gcEventLogCycle(ev.seq, ev.start_ns, cycleNowNs() - cycle_t0_wall_ns_,
                        span_minors, units, reason);
    }
#endif
#endif
    (void)span_minors;
    (void)units;
    (void)deferred;
}
// TLA-REGION(TLH.completeMarkCycle) end

#if ECO_HEAP_VALIDATE
// Kept independent of the mark that it checks: it has its own visited set, and it finds children with
// `visitHeapChildren` and not `markChildren`.
std::vector<void*> ThreadLocalHeap::traceOldReachableForValidation(bool* complete) {
    // The number of objects visited after which the search is given up.
    constexpr size_t kCap = 5'000'000;
    std::unordered_set<void*> seen;
    std::vector<void*> stack;
    std::vector<void*> old_out;
    auto push = [&](HPointer& hp) {
        if (hp.ptr_ind != 0) return;
        void* o = Allocator::fromPointerRaw(hp);
        if (!o || !parent_->isInHeap(o)) return;
        if (seen.insert(o).second) stack.push_back(o);
    };
    RootSet& root_set = nursery_.getRootSet();
    for (HPointer* root : root_set.getRoots()) push(*root);
    for (uint64_t* root : root_set.getJitRoots()) {
        const uint64_t val = *root;
        if (isConstantBits(val)) continue;
        void* o = hpToAddr(hpFromBits(val));   // the word may carry a constructor tag above the address
        if (o && parent_->isInHeap(o) && seen.insert(o).second) stack.push_back(o);
    }
    forEachMajorRoot(root_set, [&](HPointer& hp, int) { push(hp); });
    *complete = true;
    while (!stack.empty()) {
        if (seen.size() > kCap) { *complete = false; break; }
        void* o = stack.back();
        stack.pop_back();
        if (old_gen_.contains(o)) old_out.push_back(o);
        if (old_gen_.isRawBody(o)) continue;   // a body has no header and no children
        visitHeapChildren(o, [&](HPointer& c) { push(c); });
    }
    return old_out;
}
#endif

// ============================================================================
// Roots.
// ============================================================================

const std::unordered_set<HPointer*>& ThreadLocalHeap::collectRoots() {
    return nursery_.getRootSet().getRoots();
}

namespace {

/// Prints why the end of a stack walk is not acceptable, and aborts.
///
/// `verdict` is the judgement on it. `c` is the walk's cursor, where it stopped, and `o` the walk's options. `kind`
/// names the sort of walk, "frame-record" or "unwinder". `where` names the place that asked for a check walk, and is
/// null for the walk of a collection.
[[noreturn]] void failWalkEnd(StackWalkCheck::EndVerdict verdict, const StackUnwind::Cursor& c,
                              const StackUnwind::WalkOptions& o, const char* kind, const char* where) {
    const char* site = where != nullptr ? where : "a collection";
    switch (verdict) {
    case StackWalkCheck::EndVerdict::FatalCorrupt:
        std::fprintf(stderr,
                     "[gc] FATAL: stack walk: corrupt frame at fp=%p (sp=%p, ip=%p, stack [%p,%p)): an implausible "
                     "frame record, or a step that did not raise sp within the stack, in %s (HEAP_101)\n",
                     reinterpret_cast<void*>(c.fp()), reinterpret_cast<void*>(c.sp()),
                     reinterpret_cast<void*>(c.ip()), reinterpret_cast<void*>(o.bounds.lo),
                     reinterpret_cast<void*>(o.bounds.hi), site);
        break;
    case StackWalkCheck::EndVerdict::FatalEarly:
        std::fprintf(stderr,
                     "[gc] FATAL: stack walk ended early at ip=%p sp=%p, below the walk floor %p (%s walk) in %s "
                     "(HEAP_101)\n",
                     reinterpret_cast<void*>(c.ip()), reinterpret_cast<void*>(c.sp()),
                     reinterpret_cast<void*>(o.floor), kind, site);
        break;
    case StackWalkCheck::EndVerdict::FatalForbidden: {
        const bool stub = StackUnwind::JitCode::kindAt(c.ip() - 1) == StackUnwind::JitCode::Kind::Stubs;
        std::fprintf(stderr,
                     "[gc] FATAL: stack walk met a return address in %s code at ip=%p (%s walk) in %s "
                     "(HEAP_101, HEAP_102)\n",
                     stub ? "stub" : "resolver", reinterpret_cast<void*>(c.ip()), kind, site);
        break;
    }
    case StackWalkCheck::EndVerdict::Accept:
        std::fprintf(stderr, "[gc] FATAL: stack walk: an accepted end was reported as fatal (HEAP_101)\n");
        break;
    }
    std::fflush(stderr);
    std::abort();
}

/// Prints `diff`, the first difference between the two walks of check mode, with a summary of both, and aborts.
/// `where` is as for `failWalkEnd`.
[[noreturn]] void failWalkDifference(const std::string& diff, const StackWalkCheck::Trace& fast,
                                     const StackWalkCheck::Trace& unwinder, const char* where) {
    if (where != nullptr)
        std::fprintf(stderr, "[gc] FATAL: stack walk check at %s (HEAP_101): %s; fast: %s; unwinder: %s\n", where,
                     diff.c_str(), StackWalkCheck::describeTrace(fast).c_str(),
                     StackWalkCheck::describeTrace(unwinder).c_str());
    else
        std::fprintf(stderr, "[gc] FATAL: stack walk check (HEAP_101): %s; fast: %s; unwinder: %s\n", diff.c_str(),
                     StackWalkCheck::describeTrace(fast).c_str(), StackWalkCheck::describeTrace(unwinder).c_str());
    std::fflush(stderr);
    std::abort();
}

/// Aborts, through `failWalkEnd`, unless a walk may end as `end`, which `StackWalkCheck::classifyWalkEnd` decides.
/// `c` and `o` are the walk's cursor and options, `checking` is whether it was made in check mode, and `where` is as
/// for `failWalkEnd`.
void checkWalkEnd(StackUnwind::WalkEnd end, const StackUnwind::Cursor& c, const StackUnwind::WalkOptions& o,
                  bool checking, const char* where) {
    const StackWalkCheck::EndVerdict v = StackWalkCheck::classifyWalkEnd(end, o.floor != 0, c.fastMode(), checking);
    if (v != StackWalkCheck::EndVerdict::Accept)
        failWalkEnd(v, c, o, c.fastMode() ? "frame-record" : "unwinder", where);
}

}  // namespace

const StackUnwind::StackBounds& ThreadLocalHeap::stackBoundsForWalk() {
    if (!stack_bounds_known_) {
        if (!StackUnwind::currentThreadStackBounds(stack_bounds_)) {
            std::fprintf(stderr, "[gc] FATAL: cannot read this thread's stack bounds (HEAP_101)\n");
            std::fflush(stderr);
            std::abort();
        }
        stack_bounds_known_ = true;
    }
    return stack_bounds_;
}

// The walk that finds the roots is a Fast one when the process has JIT code and the platform allows it. That is meant
// to keep its cost from growing with the amount of JIT code whose unwind data is registered. Otherwise it is an
// unwinder walk. `StackUnwind.hpp` explains the two. In check mode a walk of the other kind follows from the same
// start, and the two are compared.
ThreadLocalHeap::StackWalkCounts ThreadLocalHeap::collectStackRootsFromStackMap() {
    StackWalkCounts counts;
    // Taken once for the whole walk, so that every frame is looked up in the same set of sections and the lookups
    // need no further check.
    const StackMapLookup sm = globalStackMap().lookup();
    if (sm.empty()) {
#if ECO_GC_DEBUG
        static bool warned = false;
        if (!warned) {
            fprintf(stderr, "[gc-stackmap] WARNING: no stack map records found! Stack roots will NOT be tracked.\n");
            warned = true;
        }
#endif
        return counts;
    }

    StackMapRoots& sm_roots = stack_map_roots_;
    sm_roots.clear();

    // What to add to a frame's instruction pointer to get the address that the stack map records it under. For a
    // caller's frame that pointer is the return address, which is the address recorded.
    static constexpr int kIpToReturnAddressBias = 0;

    // The walk starts from this frame, which stays live throughout. Inside a host callback it starts from the frame
    // that called the host, because the host's frames may have no unwind information. The frames skipped may hold
    // heap pointers only if those are also rooted in another way, as the runtime functions that a host can call do.
    using namespace StackUnwind;
    Context local{NoCapture{}};
    captureHere(local);
    Context& start = host_boundary_ != nullptr && !test_walk_ignores_boundary_ ? *host_boundary_ : local;

    // Without JIT code nothing would be gained by a Fast walk. Check mode makes both kinds.
    const bool jit = ECO_FP_WALK && JitCode::any();
    const bool checking = walkCheckEnabled();
    WalkOptions opts;
    if (jit || checking) {
        opts.floor = stack_walk_floor_;
        if (ECO_FP_WALK) opts.bounds = stackBoundsForWalk();
    }

    Allocator& alloc = Allocator::instance();
    StackWalkCheck::Trace keptTrace;

    // Handles the frame at `c` and returns whether it has a stack-map record. In a frame with one, a slot holding the
    // address of a heap object is a root. `keep` is true for the walk that finds the roots, which counts and stores
    // them. `trace`, if not null, receives the frame and its slots for the comparison.
    auto readFrame = [&](Cursor& c, StackWalkCheck::Trace* trace, bool keep) -> bool {
        if (keep) ++counts.frames_walked;
        const uintptr_t ip = c.ip();
        const StackMapRecordRef rec = sm.find(ip + kIpToReturnAddressBias);
        if (!rec) {
            return false;
        }
        if (keep) ++counts.frames_matched;
        if (trace != nullptr) trace->recordFrames.push_back(StackWalkCheck::Frame{ip, c.sp(), c.fp()});

        // An `Indirect` location is a stack slot, given as an offset from a register. No other kind names a slot to
        // update.
        for (const StackMapLocation loc : rec.locations()) {
            if (loc.kind != StackMapLocation::Indirect) {
                continue;
            }
            uintptr_t base = 0;
            if (!c.getRegister(loc.dwarfRegNum, base)) {
                // A Fast cursor knows only the stack and frame pointers, and compiled code's records should use no
                // others. To go on would be to miss a root.
                if (c.fastMode()) {
                    std::fprintf(stderr,
                                 "[gc] FATAL: stack-map location base register %u at ip %p is neither sp nor fp "
                                 "(HEAP_101)\n",
                                 static_cast<unsigned>(loc.dwarfRegNum), reinterpret_cast<void*>(ip));
                    std::fflush(stderr);
                    std::abort();
                }
                continue;
            }
            uintptr_t addr = base + static_cast<int32_t>(loc.offset);
            auto* slot = reinterpret_cast<HPointer*>(addr);

            HPointer potential = *slot;
            // An embedded constant refers to no object, and `resolve` must not be given one.
            if (potential.ptr_ind != 0) {
                continue;
            }
            // Nor must it be given null, which a listed slot may hold.
            if (potential.ptr == 0) {
                continue;
            }
            void* phys = alloc.resolve(potential);
            if (alloc.isInHeap(phys)) {
                if (keep) sm_roots.push(slot);
                if (trace != nullptr) trace->slots.push_back(slot);
            }
        }
        return true;
    };

    Cursor cur(start, jit ? Cursor::Walk::Fast : Cursor::Walk::Unwinder);
#if ENABLE_GC_STATS
    const auto walk_t0 = std::chrono::steady_clock::now();
#endif
    const WalkEnd end = walkFrames(cur, opts, [&](Cursor& c) {
        return readFrame(c, checking ? &keptTrace : nullptr, true);
    });
#if ENABLE_GC_STATS
    const uint64_t walk_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - walk_t0).count());
#endif
    checkWalkEnd(end, cur, opts, checking, nullptr);
    counts.slots = sm_roots.get().size();

#if ENABLE_GC_STATS
    StackWalkStats& ws = stats_.stack_walk;
    ++ws.walks;
    ws.ns += walk_ns;
    if (walk_ns > ws.ns_max) ws.ns_max = walk_ns;
    ws.frames += counts.frames_walked;
    ws.record_frames += counts.frames_matched;
    auto addCounters = [&ws](const Cursor& c) {
        ws.fp_steps += c.counters().fpSteps;
        ws.reseeds += c.counters().reseeds;
        ws.public_lookups += c.counters().publicLookups;
        ws.public_failures += c.counters().publicFailures;
    };
    if (cur.fastMode()) {
        ++ws.fast_walks;
        addCounters(cur);
    }
#endif

    if (checking) {
        // The other walk writes only to its own trace. Without JIT code the Fast walk is told to leave every frame
        // that has a record by its frame record, so that programs compiled ahead of time test that way of stepping
        // too.
        StackWalkCheck::Trace otherTrace;
        WalkOptions otherOpts = opts;
        otherOpts.fpStepAllRecords = !jit;
        Cursor other(start, jit ? Cursor::Walk::Unwinder : Cursor::Walk::Fast);
        const WalkEnd otherEnd = walkFrames(other, otherOpts, [&](Cursor& c) {
            return readFrame(c, &otherTrace, false);
        });
        checkWalkEnd(otherEnd, other, otherOpts, true, nullptr);
        keptTrace.end = end;
        keptTrace.endIp = cur.ip();
        otherTrace.end = otherEnd;
        otherTrace.endIp = other.ip();
        const StackWalkCheck::Trace& fastTrace = jit ? keptTrace : otherTrace;
        const StackWalkCheck::Trace& unwinderTrace = jit ? otherTrace : keptTrace;
        if (auto diff = StackWalkCheck::firstDifference(fastTrace, unwinderTrace))
            failWalkDifference(*diff, fastTrace, unwinderTrace, nullptr);
#if ENABLE_GC_STATS
        ++ws.checked_walks;
        if (other.fastMode()) addCounters(other);
#endif
    }

#if ECO_GC_DEBUG
    fprintf(stderr, "[gc-stackmap-summary] stack roots pushed: %zu\n",
            sm_roots.get().size());
    for (size_t ri = 0; ri < sm_roots.get().size(); ++ri) {
        HPointer* slot = sm_roots.get()[ri];
        HPointer val = *slot;
        uint64_t raw;
        memcpy(&raw, &val, sizeof(raw));
        fprintf(stderr, "[gc-stackmap-root] root[%zu] slot=%p val=0x%016lx (ptr=0x%lx const=%u)\n",
                ri, (void*)slot, raw, (unsigned long)val.ptr, (unsigned)val.constant);
    }
    RootSet& roots = nursery_.getRootSet();
    for (size_t ri = 0; ri < roots.getStackRootRanges().size(); ++ri) {
        auto& range = roots.getStackRootRanges()[ri];
        fprintf(stderr, "[gc-stackrange] range[%zu] base=%p count=%zu mask=0x%lx\n",
                ri, (void*)range.base, range.count, (unsigned long)range.hpointer_mask);
        for (size_t j = 0; j < range.count; ++j) {
            uint64_t raw;
            memcpy(&raw, &range.base[j], sizeof(raw));
            fprintf(stderr, "[gc-stackrange]   [%zu] val=0x%016lx %s\n",
                    j, raw, (range.hpointer_mask & (1ULL << j)) ? "(HPTR)" : "(skip)");
        }
    }
#endif
    return counts;
}

void ThreadLocalHeap::checkStackWalkHere(const char* where) {
    if (!walkCheckEnabled()) return;
    // The walks start where a collection's would and use the same stack map, but they read no slot.
    const StackMapLookup sm = globalStackMap().lookup();
    using namespace StackUnwind;
    Context local{NoCapture{}};
    captureHere(local);
    Context& start = host_boundary_ != nullptr && !test_walk_ignores_boundary_ ? *host_boundary_ : local;

    WalkOptions opts;
    opts.gcWalk = false;
    opts.floor = stack_walk_floor_;
    if (ECO_FP_WALK) opts.bounds = stackBoundsForWalk();

    auto recordOnly = [&sm](Cursor& c, StackWalkCheck::Trace& t) -> bool {
        if (sm.empty()) return false;
        const uintptr_t ip = c.ip();
        if (!sm.find(ip)) return false;
        t.recordFrames.push_back(StackWalkCheck::Frame{ip, c.sp(), c.fp()});
        return true;
    };
    StackWalkCheck::Trace fastTrace, unwinderTrace;
    Cursor fast(start, Cursor::Walk::Fast);
    fastTrace.end = walkFrames(fast, opts, [&](Cursor& c) { return recordOnly(c, fastTrace); });
    fastTrace.endIp = fast.ip();
    checkWalkEnd(fastTrace.end, fast, opts, true, where);
    Cursor unwinder(start, Cursor::Walk::Unwinder);
    unwinderTrace.end = walkFrames(unwinder, opts, [&](Cursor& c) { return recordOnly(c, unwinderTrace); });
    unwinderTrace.endIp = unwinder.ip();
    checkWalkEnd(unwinderTrace.end, unwinder, opts, true, where);
    if (auto diff = StackWalkCheck::firstDifference(fastTrace, unwinderTrace))
        failWalkDifference(*diff, fastTrace, unwinderTrace, where);
#if ENABLE_GC_STATS
    ++stats_.stack_walk.resolver_checks;
#endif
}

void checkStackWalkHereIfMutator(const char* where) {
    if (!walkCheckEnabled())
        return;
    if (ThreadLocalHeap* h = Allocator::instance().getCurrentThreadHeap())
        h->checkStackWalkHere(where);
}

} // namespace Elm
