// The minor collection of region mode, with region mode's setup, growth, and the two functions a stop-the-world major
// collection uses (`majorRedirect`, `zapDeadAfterMajor`). NurseryRegions.hpp defines the extents, their states and
// the roles an address can have.
//
// A minor collection gives survivor extents roles from their states, and moves the extents named below on at the end.
// With k the tenure age and m the number of this minor:
//
//   during minor m:  the first Free extent      -> Fill    (eden's survivors, prior fill's builders: generation m)
//                    Young of age k             -> Hand    (the hand-over: generation m-k)
//                    any other Young            -> Age
//                    Tenuring                   -> Retire  (generation m-k-1, already tenured)
//   at its end:      Fill -> Young of age 1, Age -> age + 1, Hand -> Tenuring, Retire -> Free
//
// What the minor does with a reference depends on the role of its target (`evacuateR`). An object in eden, or in the
// builder area of the previous fill, is copied into the fill: a survivor upwards from the fill's base, a builder
// downwards from its end into the fill's builder area. Objects in the Hand and Age extents stay where they are. What
// the tenure job needs to know of the references to them is recorded. A reference into the Retire extent is replaced
// by the old-generation copy its tenure job made. The minor itself never promotes.
//
// A young large object is not copied either. It joins the extent being filled at the first minor that reaches it when
// it is not a builder, and ages with that extent (`reachYoungLargeR`).
//
// The copying runs on `markwork::runMarkerLoop` through `RegionEnv`, on one thread or on the process's mark gang. The
// calling thread evacuates every root before the drain, and merges the results after it. During the drain the extents
// and their roles do not change. Apart from the control of the run, what the threads of the run write in common is:
//
//   - the header word of an object to be copied, through the claim and publish protocol of MinorWork.hpp, which
//     decides which thread copies it;
//   - the fill: survivor space is taken from `tospace_` and builder space from `RegionState::bld_bottom`, both with
//     atomic operations. A copy belongs to the thread that made it until its grey entry is shared;
//   - the grey entries that a thread has moved to its deque, where others can steal them;
//   - what is recorded about young large objects, under `ylos_mu_`.
//
// The lists and counts that a thread builds up are in its own `MinorWorker` and `region::RegionWorker`, which the
// calling thread merges after the drain. The field of a grey entry says what kind of object it names: one of the `kCol`
// values, preceded by the chunk number in the entry of a chunk.
//
// The codes in the failure messages, such as `TV1` and `PM2`, name the consistency check that failed.

#include "NurserySpace.hpp"
#include "ValueHash.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Allocator.hpp"
#include "GCHelperPool.hpp"
#include "HeapChildWalk.hpp"
#include "ListKindCheck.hpp"
#include "NurseryChildWalk.hpp"
#include "OldGenSpace.hpp"
#include "PermanentSpace.hpp"
#include "StackMapRoots.hpp"

bool nursery_poison_enabled();   // Defined in NurserySpace.cpp, with its contract.

namespace Elm {

namespace mw = minorwork;
namespace mk = markwork;
namespace tw = tenurework;
using region::Role;

namespace {

/// Returns the header whose bits are the word `w`.
inline Header headerOfWord(uint64_t w) {
    Header h;
    std::memcpy(&h, &w, sizeof(h));
    return h;
}
/// Returns the bits of `h` as one word.
inline uint64_t wordOfHeader(const Header& h) {
    uint64_t w;
    std::memcpy(&w, &h, sizeof(w));
    return w;
}

/// Prints `what` to stderr, with two addresses and two numbers that identify the failure, and aborts. `what` must not
/// be null. The addresses may be, and are only printed.
[[noreturn]] void regionFatal(const char* what, const void* a = nullptr, const void* b = nullptr,
                              uint64_t x = 0, uint64_t y = 0) {
    std::fprintf(stderr, "[gc] FATAL: region nursery: %s (%p %p %llu %llu)\n", what, a, b,
                 (unsigned long long)x, (unsigned long long)y);
    std::fflush(stderr);
    std::abort();
}

#if ECO_HEAP_VALIDATE
/// Aborts if `obj`, an address in a Hand or Age extent that `slot` refers to, is found to be a filler: a collection
/// took the object there for dead, yet something still refers to it. Validate builds only.
///
/// A filler that starts at `obj` is known by its tag. A place inside a longer one is known if it holds the 0xD8
/// poison that `zapDeadAfterMajor` puts after a filler's header. The merge of a tenure job adds no poison, so a place
/// inside one of its fillers may go unnoticed. The address of `slot` is only printed.
inline void regionZappedTripwire(void* obj, HPointer& slot) {
    uint64_t hw;
    std::memcpy(&hw, obj, sizeof(hw));
    if (getHeader(obj)->tag == Tag_Free || hw == 0xD8D8D8D8D8D8D8D8ull)
        regionFatal("HEAP_074: a reference to a survivor a STW major found dead (resurrected?)", obj, &slot);
}
#endif

/// Returns the cell size in bytes of the largest old-generation size class under config `c`, and stores the number of
/// classes in `*n_classes` if that is not null.
///
/// The medium classes, which follow the small ones, double from `MEDIUM_CLASS_BASE`. Those above
/// `c.large_object_threshold` are not in use, and there are at most `NUM_MEDIUM_CLASSES_MAX`. This is the size limit
/// of a survivor in region mode: `copyClaimedR` aborts at a larger one, which would have no size class to be promoted
/// into.
size_t largestClassBytes(const HeapConfig& c, size_t* n_classes) {
    size_t n = NUM_SMALL_CLASSES;
    size_t cap = MAX_SMALL_SIZE;
    size_t cell = MEDIUM_CLASS_BASE;
    for (size_t i = 0; i < NUM_MEDIUM_CLASSES_MAX; ++i) {
        if (cell > c.large_object_threshold) break;
        cap = cell;
        ++n;
        cell <<= 1;
    }
    if (n_classes) *n_classes = n;
    return cap;
}

}  // namespace

// ---------------------------------------------------------------------------
// Extent roles
// ---------------------------------------------------------------------------

void RegionState::rebuildRoles(bool in_minor_roles) {
    for (auto& r : role_of_k) r = static_cast<uint8_t>(Role::Stale);
    role_of_k[eden_k[eden_cur]] = static_cast<uint8_t>(Role::Eden);
    for (unsigned u = 0; u < n_surv; ++u) {
        const int i = static_cast<int>(u);
        const region::Extent& X = x[u];
        Role r = Role::Stale;
        if (in_minor_roles) {
            if (i == fill) r = Role::Fill;
            else if (i == hand) r = Role::Hand;
            else if (i == retire) r = Role::Retire;
            else if (X.state == region::XState::Young) r = Role::Age;
        } else {
            if (X.state == region::XState::Young) r = X.age == 1 ? Role::Fresh : Role::Aged;
            else if (X.state == region::XState::Tenuring) r = Role::Tenuring;
        }
        role_of_k[X.k] = static_cast<uint8_t>(r);
    }
    // `roleOf` tests for the previous fill's builder area by offset, because the rest of that extent has another role.
    prev_k = ~0u;
    prev_bld_off = SIZE_MAX;
    if (in_minor_roles && prev >= 0) {
        prev_k = x[prev].k;
        prev_bld_off = static_cast<size_t>(x[prev].bld_lo - x[prev].base);
    }
}

void NurserySpace::initRegions() {
    rg_ = std::make_unique<RegionState>();
    RegionState& R = *rg_;
    size_t initial = config_->nurseryInitialPerSideBytes();
    if (initial > growth_ceiling_bytes_) initial = growth_ceiling_bytes_;
    R.set = allocator_->acquireNurserySliceSet(initial);
    if (R.set.capacity == 0) regionFatal("failed to commit the region slice set", nullptr, nullptr, initial);
    R.n_ext = R.set.n;
    R.tenure_age = config_->regionTenureAge();
    R.n_surv = config_->regionSurvivorExtents();
    if (R.n_surv > static_cast<unsigned>(region::kMaxSurv) || R.n_ext < R.n_surv + 1)
        regionFatal("bad region geometry", nullptr, nullptr, R.n_ext, R.n_surv);
    R.flip = R.n_ext == R.n_surv + 2;
    R.eden_k[0] = 0;
    R.eden_k[1] = R.flip ? 1 : 0;
    R.eden_cur = 0;
    R.stride_log2 = R.set.stride_log2;
    R.stride_mask = (size_t{1} << R.stride_log2) - 1;
    R.shadow_shift = config_->shadow_granule_log2;
    for (unsigned i = 0; i < R.n_surv; ++i) {
        region::Extent& X = R.x[i];
        X.k = R.n_ext - R.n_surv + i;
        X.base = R.set.extent(X.k);
        X.state = region::XState::Free;
        X.gen = 0;
        X.clearContents();
        const size_t entries = (size_t{1} << R.stride_log2) >> R.shadow_shift;
        if (!R.shadow[i].reserve(entries)) regionFatal("shadow reservation failed", nullptr, nullptr, entries);
        R.shadow[i].ensureCommitted(R.set.capacity >> R.shadow_shift);
    }
    R.eden_base = R.set.extent(R.eden_k[0]);
    R.eden_dirty[0] = R.set.extent(R.eden_k[0]);
    R.eden_dirty[1] = R.set.extent(R.eden_k[1]);
    R.rw.resize(OldGenSpace::kMaxMinorWorkers);
    R.rebuildRoles(false);

    // `contains` then covers the whole slot, gaps between extents included, as `RegionState::contains` does. The high
    // range is empty.
    low_base_ = R.set.slot_base;
    low_end_ = R.set.slot_base + (static_cast<size_t>(R.n_ext) << R.stride_log2);
    high_base_ = high_end_ = nullptr;
    from_is_low_ = true;
    refreshCapacityCaches();
    size_t n_classes = 0;
    region_large_cap_ = largestClassBytes(*config_, &n_classes);
    bump_.ptr = R.eden_base;
    survivor_end_ = R.eden_base;
    filler_bytes_ = filler_bytes_to_ = 0;
    R.S_m = 0;
    bump_.end = computeAllocEnd();
#if ENABLE_GC_STATS
    stats.nursery_size_bytes = 2 * R.set.capacity;
    // In statistics builds a test can set `test_tenure_force_stop_after_` from the environment.
    {
        static const uint64_t stop_after = [] {
            const char* e = std::getenv("ECO_TEST_TENURE_STOP_AFTER");
            return e ? std::strtoull(e, nullptr, 10) : 0ull;
        }();
        test_tenure_force_stop_after_ = stop_after;
    }
#endif
}

void NurserySpace::releaseRegions() {
    if (!rg_) return;
    if (allocator_ && rg_->set.capacity != 0) allocator_->releaseNurserySliceSet(rg_->set);
    rg_.reset();
}

void NurserySpace::regionCheckAndGrow() {
    RegionState& R = *rg_;
    const size_t cap = R.set.capacity;
    if (cap == 0) return;
    // `S_m` counts object bytes and no fillers, so growth does not depend on how many threads copied. The comparison
    // is in `float`, as in the semi-space form of `checkAndGrow`.
    const float occupancy = static_cast<float>(R.S_m) / static_cast<float>(cap);
    if (occupancy <= growth_threshold_) return;
    if (cap >= growth_ceiling_bytes_) return;
    const size_t quantum = config_->alloc_buffer_size;
    size_t delta = cap / 2;
    delta -= delta % quantum;
    if (delta < quantum) delta = quantum;
    const size_t room = growth_ceiling_bytes_ - cap;
    if (delta > room) delta = room;
    if (delta == 0) return;
    if (!allocator_->growNurserySliceSet(R.set, delta)) {
        if (Allocator::heapTraceEnabled()) {
            std::fprintf(stderr, "[heap-trace] region nursery grow declined: +%zu KB refused "
                         "(capacity %zu KB/extent)\n", delta / 1024, cap / 1024);
        }
        return;
    }
    for (unsigned i = 0; i < R.n_surv; ++i) R.shadow[i].ensureCommitted(R.set.capacity >> R.shadow_shift);
    refreshCapacityCaches();
#if ENABLE_GC_STATS
    stats.nursery_grow_events++;
    stats.nursery_size_bytes = 2 * R.set.capacity;
#endif
}

// TLA-REGION(NR.majorRedirect) begin
void* NurserySpace::majorRedirect(void* obj) const {
    RegionState& R = *rg_;
    const region::TenureJob& J = R.job;
    if (J.state != region::TenureJob::State::Merged || J.x < 0) return obj;
    const region::Extent& X = R.x[J.x];
    if (X.state != region::XState::Tenuring) return obj;
    char* p = static_cast<char*>(obj);
    if (p < X.base || p >= X.surv_top) return obj;
    char* d = tw::lookup(R.shadowWord(J.x, obj), X.gen);
    if (d == nullptr) regionFatal("TV1: a STW major reached an untenured object of the tenured extent", obj);
    return d;
}
// TLA-REGION(NR.majorRedirect) end

// TLA-REGION(NR.zapDeadAfterMajor) begin
void NurserySpace::zapDeadAfterMajor(OldGenSpace& og) {
    RegionState& R = *rg_;
    if (R.in_minor || (R.job.state != region::TenureJob::State::None &&
                       R.job.state != region::TenureJob::State::Merged))
        regionFatal("HEAP_074: zap with the tenure job unmerged or inside a minor", nullptr, nullptr,
                    static_cast<uint64_t>(R.job.state), R.in_minor);
    const uint64_t t0 = gc::GCHelperPool::nowNs();
    uint64_t n = 0, bytes = 0;
    auto flush = [&](char* lo, char* hi) {
        // One filler covers a whole run of dead objects, unless the run is over 2 GiB: a filler's size must fit in
        // the 32 bits of `Header::size`.
        while (lo < hi) {
            const size_t len = std::min<size_t>(static_cast<size_t>(hi - lo), size_t{1} << 31);
            writeFiller(lo, len);
#if ECO_HEAP_VALIDATE
            // The next minor then aborts if it meets a reference to an object in the run (`regionZappedTripwire`).
            if (len > sizeof(Header)) std::memset(lo + sizeof(Header), 0xD8, len - sizeof(Header));
#endif
            lo += len;
        }
    };
    for (unsigned u = 0; u < R.n_surv; ++u) {
        region::Extent& X = R.x[u];
        // The Tenuring extent is skipped too. The mark was redirected from its objects to their copies
        // (`majorRedirect`), so that it did not reach them does not mean that they are dead. The extent retires at the
        // next minor.
        if (X.state != region::XState::Young) continue;
        char* gap = nullptr;
        for (char* p = X.base; p < X.surv_top;) {
            const size_t sz = getObjectSize(p);
            if (sz == 0 || p + sz > X.surv_top)
                regionFatal("HEAP_074: a bad object in a Young extent's survivor part", p, X.surv_top, sz);
            const bool is_free = getHeader(p)->tag == Tag_Free;
            if (is_free || !og.majorReachedNursery(p)) {
                if (!is_free) { ++n; bytes += sz; }
                if (gap == nullptr) gap = p;
            } else if (gap != nullptr) {
                flush(gap, p);
                gap = nullptr;
            }
            p += sz;
        }
        if (gap != nullptr) flush(gap, X.surv_top);
    }
#if P1_CENSUS_COMPILED
    // The recorded hashes no longer match the memory that is now fillers.
    R.census.clear();
#endif
    const uint64_t dt = gc::GCHelperPool::nowNs() - t0;
    R.rs.major_zaps++;
    R.rs.major_zapped += n;
    R.rs.major_zapped_bytes += bytes;
    R.rs.major_zap_ns += dt;
    if (dt > R.rs.major_zap_ns_max) R.rs.major_zap_ns_max = dt;
    syncRegionStats();
    ECO_TLA_TRACE("mzap", "zapped", n);   // trace event: the number of objects that became fillers
}
// TLA-REGION(NR.zapDeadAfterMajor) end

// ---------------------------------------------------------------------------
// The stale-pointer check
// ---------------------------------------------------------------------------
#if ECO_HEAP_VALIDATE
void NurserySpace::regionAssertValidPointer(void* ptr) const {
    const RegionState& R = *rg_;
    const char* p = static_cast<const char*>(ptr);
    const Role r = R.roleOf(p);
    bool ok = false;
    auto inSurv = [&](int i) { return i >= 0 && p >= R.x[i].base && p < R.x[i].surv_top; };
    auto inBld = [&](int i) { return i >= 0 && p >= R.x[i].bld_lo && p < R.x[i].bld_hi; };
    switch (r) {
        case Role::Eden: ok = p >= R.eden_base && p < bump_.ptr; break;
        case Role::Fresh:
        case Role::Aged:
        case Role::Tenuring: {
            const int i = R.extentOf(p);
            ok = inSurv(i) || (r == Role::Fresh && inBld(i));
            break;
        }
        case Role::Hand: ok = R.in_minor && inSurv(R.hand); break;
        case Role::PrevBuilders: ok = R.in_minor && inBld(R.prev); break;
        case Role::Age: ok = R.in_minor && inSurv(R.extentOf(p)); break;
        case Role::Retire: ok = R.in_minor && inSurv(R.retire); break;
        case Role::Fill:
            ok = R.in_minor && ((p >= R.fill_base && p < tospace_.top.load(std::memory_order_relaxed)) ||
                                (p >= R.bld_bottom.load(std::memory_order_relaxed) && p < R.fill_end));
            break;
        case Role::NotMine: ok = true; break;
        case Role::Stale: ok = false; break;
    }
    if (!ok) {
        std::fprintf(stderr, "[heap-validate] TV7: stale nursery pointer %p (role %s, in_minor %d, "
                     "eden [%p, %p))\n", ptr, region::roleName(r), (int)R.in_minor,
                     (void*)R.eden_base, (void*)bump_.ptr);
        for (unsigned i = 0; i < R.n_surv; ++i) {
            std::fprintf(stderr, "  extent %u k=%u state=%d age=%u [%p, %p) bld [%p, %p) gen %u\n", i,
                         R.x[i].k, (int)R.x[i].state, R.x[i].age, (void*)R.x[i].base, (void*)R.x[i].surv_top,
                         (void*)R.x[i].bld_lo, (void*)R.x[i].bld_hi, R.x[i].gen);
        }
        std::fflush(stderr);
        std::abort();
    }
}
#endif

// ---------------------------------------------------------------------------
// The region drain
// ---------------------------------------------------------------------------

// TLA-REGION(NR.RegionEnv) begin
/// The environment through which `markwork::runMarkerLoop` drains the grey entries of a region minor. Member `i` of
/// the run works from the slot `minor_workers_[i]`.
///
/// It refers to the nursery `ns`, which must outlive it.
struct NurserySpace::RegionEnv {
    /// Selects the parallel form of the loop, with stealing and the termination protocol. A run with one member uses
    /// it too, and then has no one to steal from.
    static constexpr bool kParallel = true;
    NurserySpace& ns;
    /// Returns the counters of member `i`, which last as long as the nursery.
    mk::MarkerCounters& counters(unsigned i) { return ns.minor_workers_[i]->ctr; }
    /// Returns the newest entry of member `i`'s private stack, or an entry from its deque if the stack is empty, or
    /// `kEmpty` if both are. Every 64th entry taken from the stack is followed by `publishHalfP`. Member `i`'s thread
    /// only.
    uint64_t takeOwn(unsigned i) {
        MinorWorker& w = *ns.minor_workers_[i];
        if (w.stack.size() != w.head) {
            const uint64_t e = w.stack.back();
            w.stack.pop_back();
            w.priv.store(w.stack.size() - w.head, std::memory_order_relaxed);
            if ((++w.pops & 63) == 0) ns.publishHalfP(w);
            return e;
        }
        return w.deque.take();
    }
    /// Returns an entry stolen from member `v`'s deque, `kEmpty` if that looked empty, or `kAbort` if another thread
    /// won the race for the entry.
    uint64_t stealFrom(unsigned v) { return ns.minor_workers_[v]->deque.steal(); }
    /// Returns whether any member's deque looks non-empty.
    ///
    /// Private entries are not counted, since an idle member woken for them could not take them. The run cannot end
    /// while there are any, because a member moves its own to its deque before it goes idle.
    bool anyWork() {
        for (unsigned i = 0; i < ns.par_n_; ++i)
            if (!ns.minor_workers_[i]->deque.emptyApprox()) return true;
        return false;
    }
    /// Prefetches those objects that the object of entry `e` refers to which this minor copies, that is, those in eden
    /// or in the builder area of the previous fill.
    ///
    /// It does so only if `prefetch_children_` is set and the object is a list cell, a pair or a custom value. Of a
    /// custom value only the first four fields are considered. Does nothing for a chunk entry.
    void prefetch(uint64_t e) {
        if (!ns.prefetch_children_ || mk::isChunk(e)) return;
        void* obj = mk::entryAddr(e);
        const Header* h = getHeader(obj);
        const RegionState& R = *ns.rg_;
        auto pf = [&](const HPointer& hp) {
            if (hp.ptr_ind != 0 || hp.ptr == 0) return;
            void* c = Allocator::fromPointerRaw(hp);
            const Role r = R.roleOf(c);
            if (r == Role::Eden || r == Role::PrevBuilders) __builtin_prefetch(c, 1, 3);
        };
        switch (h->tag) {
            case Tag_Cons: {
                const Cons* c = static_cast<const Cons*>(obj);
                if (Elm::tupleFieldKind(h->unboxed, 0) == 0) pf(c->head.p);
                pf(c->tail);
                break;
            }
            case Tag_Tuple2: {
                const Tuple2* t = static_cast<const Tuple2*>(obj);
                if (Elm::tupleFieldKind(h->unboxed, 0) == 0) pf(t->a.p);
                if (Elm::tupleFieldKind(h->unboxed, 1) == 0) pf(t->b.p);
                break;
            }
            case Tag_Custom: {
                const Custom* c = static_cast<const Custom*>(obj);
                for (u32 i = 0; i < h->size && i < 4; ++i)
                    if (Elm::fieldKind(c->unboxed, i) == 0) pf(c->values[i].p);
                break;
            }
            default:
                break;
        }
    }
    /// Scans `e` for member `self`.
    void scan(unsigned self, uint64_t e) { ns.scanEntryR(*ns.minor_workers_[self], e); }
    /// Moves member `self`'s private entries to its deque.
    void publishAll(unsigned self) { ns.publishAllP(*ns.minor_workers_[self]); }
};
// TLA-REGION(NR.RegionEnv) end

namespace {
/// The arguments of a region minor's gang run, shared by all its members. Neither pointer may be null. The nursery, the
/// control and this object must outlive the run.
struct RegionRunArgs {
    NurserySpace* ns;
    mk::SliceControl* ctl;
};
}  // namespace

void NurserySpace::regionWorkerEntry(void* ctx, unsigned member) {
    RegionRunArgs* a = static_cast<RegionRunArgs*>(ctx);
    RegionEnv env{*a->ns};
    mk::runMarkerLoop(env, member, *a->ctl);
}

// TLA-REGION(NR.resolveRetire) begin
void* NurserySpace::resolveRetire(void* t, region::RegionWorker* rw) {
    RegionState& R = *rg_;
    const int xi = R.retire;
    const region::Extent& X = R.x[xi];
    const char* p = static_cast<const char*>(t);
    if (p < X.base || p >= X.surv_top) {
        regionFatal("a reference into the retiring extent outside its survivor part "
                    "(a stale builder-area pointer)", t, X.surv_top);
    }
    char* d = tw::lookup(R.shadowWord(xi, t), X.gen);
    if (d == nullptr) {
        // Checked in every build: the extent is about to be reused, and the reference would be left dangling.
        regionFatal("TV1: resolve found no forwarding for a tenured-extent object "
                    "(its tenure job missed it)", t, nullptr, X.gen);
    }
    if (rw) ++rw->resolved;
    return d;
}
// TLA-REGION(NR.resolveRetire) end

// TLA-REGION(NR.copyClaimedR) begin
void* NurserySpace::copyClaimedR(MinorWorker& w, region::RegionWorker& rw, void* obj, uint64_t hw) {
    RegionState& R = *rg_;
    Header hd = headerOfWord(hw);
#if ECO_HEAP_VALIDATE
    if (hd.tag > Tag_Forward) regionFatal("invalid tag in a claimed object", obj, nullptr, hd.tag);
#endif
    const size_t size = getObjectSizeFromHeader(&hd);
    // Checked in every build. An object is born with age 0, and the copy of a builder keeps it. An object that is not a
    // builder gets age 1 here and is not copied by a minor again.
    if (__builtin_expect(hd.age != 0, 0)) regionFatal("TV9: an eden / builder-area object with age != 0", obj, nullptr, hd.age, hd.tag);
    char* dst;
    uint32_t col;
    if (hd.builder) {
        char* b = R.bld_bottom.fetch_sub(size, std::memory_order_relaxed) - size;
        if (b < R.fill_base) regionFatal("the fill's builder area overflowed", b, R.fill_base, size);
        dst = b;
        ++rw.n_bld;
        rw.b_bld += size;
        // The age stays 0: the next minor copies this object again if it reaches it, and the check above requires
        // age 0.
        col = kColBuilder;
    } else {
        const size_t cls = OldGenSpace::sizeClass(size);
        if (__builtin_expect(size > region_large_cap_ || cls >= NUM_SIZE_CLASSES, 0)) {
            // Checked in every build. Callers of `allocate` must keep each object within `regionLargeCap`.
            regionFatal("TV9: a nursery object without an old-gen size class", obj, nullptr, size, hd.tag);
        }
        dst = mw::labAllocate(tospace_, w.lab, w.lc, size, &NurserySpace::writeFiller);
        hd.age = 1;
        if (size < 16) {
            ++rw.under16;
            // No live object should be smaller than 16 bytes. With shadow granules of 16 bytes or more, a smaller
            // survivor could share its shadow entry with the object next to it, so every build aborts. Validate builds
            // abort at any granule, so that they catch a new object layout that can be a bare header.
            if (ECO_HEAP_VALIDATE || R.shadow_shift > 3) regionFatal("a survivor under 16 B with a 16-byte shadow granule", obj, nullptr, size, hd.tag);
        }
        ++rw.class_count[cls];
        ++rw.n_fill;
        rw.b_fill += size;
        col = kColSurv;
    }
    hd.color = static_cast<u32>(Color::White);
    ++w.n_surv;
    w.b_surv += size;
#if ENABLE_GC_STATS
    w.copies.survival(static_cast<Tag>(hd.tag), size, hd.size);
#endif
    if (hd.tag == Tag_LargeStringHeader || hd.tag == Tag_LargeByteHeader) {
        const HPointer body = static_cast<LargeStringHeader*>(obj)->body;
        w.lb_seen.push_back(body);
        if (!hd.builder) rw.lb_bodies.push_back(body);
    }
    // The header in place now reads BUSY, so the copy's header is built from `hw`, and only the rest is copied. Both
    // must be written before `publish`, whose release store makes them visible to the threads that wait for the copy.
    std::memcpy(static_cast<char*>(dst) + sizeof(Header), static_cast<char*>(obj) + sizeof(Header),
                size - sizeof(Header));
    const uint64_t nw = wordOfHeader(hd);
    std::memcpy(dst, &nw, sizeof(nw));
    mw::publish(obj, dst, mw::colorOf(hw));
    (void)col;
    return dst;
}
// TLA-REGION(NR.copyClaimedR) end

// TLA-REGION(NR.evacuateR) begin
void NurserySpace::evacuateR(MinorWorker& w, region::RegionWorker& rw, HPointer& slot, uint32_t col) {
#if ECO_HEAP_VALIDATE
    {
        uint64_t raw;
        std::memcpy(&raw, &slot, sizeof(raw));
        if (raw == 0xD8D8D8D8D8D8D8D8ull) regionFatal("POISON READ AS A BOXED SLOT (region minor)", &slot);
    }
#endif
    if (slot.ptr_ind != 0 || slot.ptr == 0) return;
    void* obj = Allocator::fromPointerRaw(slot);
    if (obj == nullptr) return;
    RegionState& R = *rg_;
    switch (R.roleOf(obj)) {
        case Role::NotMine: {
            char* p = static_cast<char*>(obj);
            if (p < heap_base_ || p >= heap_base_ + heap_reserved_) return;   // Not in the heap, e.g. permanent space.
            // Tested without `ylos_mu_`: nothing changes the bounding box during the drain.
            if (__builtin_expect(par_oldgen_->mayBeYoungLarge(obj), 0)) reachYoungLargeR(w, rw, obj);
            return;
        }
        case Role::Eden:
        case Role::PrevBuilders: {
            uint64_t hw = mw::loadHeader(obj);
            for (;;) {
                if (mw::isForwardWord(hw)) {
                    if (hw == mw::kBusy) { hw = waitPublishedP(w, obj); continue; }
                    slot = retarget(slot, mw::fwdAddr(hw));
                    return;
                }
                if (mw::claim(obj, hw)) break;
                ++w.claim_races;
            }
            void* dst = copyClaimedR(w, rw, obj, hw);
            slot = retarget(slot, dst);
            const Header* dh = getHeader(dst);
            if (nurseryTagHasChildren(dh->tag))
                pushGreyP(w, mk::objEntry(dst, dh->builder ? kColBuilder : kColSurv));
            return;
        }
        case Role::Hand:
#if ECO_HEAP_VALIDATE
            regionZappedTripwire(obj, slot);
#endif
            // `slot` still holds the old address after the tenure job has copied the object. If the holder is a
            // survivor's copy or a young large object that stays young, the slot goes to `H`, and the merge updates
            // it. Neither holder moves before then, so the slot's address stays good. For any other holder only the
            // target goes to `S`. The next minor visits the roots, and the builders that are still live, again and
            // updates them, and the merge updates the slots of a hand-over young large object as it promotes it. A
            // root's slot must not be kept: it can be a local variable (see the JIT roots in `minorGCRegion`).
            if (col == kColSurv || col == kColYoungYlos) rw.H.push_back(reinterpret_cast<uint64_t*>(&slot));
            else rw.S.push_back(obj);
            return;
        case Role::Age:
#if ECO_HEAP_VALIDATE
            regionZappedTripwire(obj, slot);
#endif
            // If this minor hands an extent over, its tenure job starts its mark of the ageing extents from this
            // object. The slot need not be recorded. If its holder is not a root or a builder and is still live when
            // the object's extent is handed over, the holder is then in an ageing extent, or is a young large object
            // of one, and the mark of that job finds the slot.
            rw.SA.push_back(obj);
            return;
        case Role::Retire:
            slot = retarget(slot, resolveRetire(obj, &rw));
            return;
        case Role::Fill:
            // The slot has been updated already. One root slot can be listed twice, in two root sets or by two
            // stack-map records, and its second visit ends here.
            return;
        default:
            regionFatal("TV7: a stale nursery pointer met by the region minor", obj, &slot,
                        static_cast<uint64_t>(R.roleOf(obj)), col);
    }
}
// TLA-REGION(NR.evacuateR) end

// TLA-REGION(NR.reachYoungLargeR) begin
void NurserySpace::reachYoungLargeR(MinorWorker& w, region::RegionWorker& rw, void* obj) {
    RegionState& R = *rg_;
    uint64_t e = 0;
    {
        std::lock_guard<std::mutex> g(ylos_mu_);
        OldGenSpace::LargeBodyMeta* m = par_oldgen_->youngLargeMeta(obj);
        if (m == nullptr) return;   // An old object inside the bounding box.
        ++w.ylos_reach_calls;
        // The start of the minor gave the members of the hand-over and ageing extents this minor's colour, so that they
        // are not swept. The two membership tests must therefore come before the colour test, which would take them
        // for objects already reached.
        //
        // A member of the hand-over extent is scanned so that its references into that extent go to `S`. The scan is
        // expected only to read it. Having been reached, it is recorded as one for the merge of this minor's tenure
        // job to promote.
        const long k = tw::ylosFind(R.hand_ylos, obj);
        if (k >= 0) {
            if (R.hand_ylos_reached[static_cast<size_t>(k)]) return;
            R.hand_ylos_reached[static_cast<size_t>(k)] = 1;
            ++rw.ylos_handover_reached;
            e = mk::objEntry(obj, kColHandYlos);
        } else if (!R.age_ylos.empty() && tw::ylosFind(R.age_ylos, obj) >= 0) {
            // A member of an ageing extent is only recorded here. If this minor's tenure job marks the ageing
            // extents, that mark scans it.
            rw.SA.push_back(obj);
            return;
        } else {
            if (m->color == minor_color_) return;   // Already reached in this minor.
            m->color = minor_color_;
            // The header is read and written as one relaxed atomic word (`loadHeaderRelaxed`), as in the parallel
            // semi-space minor, where a sweep may read it at the same time without `ylos_mu_`. No sweep runs during
            // this drain.
            Header hv = loadHeaderRelaxed(obj);
            if (hv.builder) {
                e = mk::objEntry(obj, kColBuilder);   // Scanned in place, once per minor. It joins no extent.
            } else {
#if ECO_HEAP_VALIDATE
                if (hv.age != 0) regionFatal("a young large object reached first with age != 0", obj, nullptr, hv.age);
#endif
                hv.age = 1;
                storeHeaderRelaxed(obj, hv);
                // `ylos_gen` lists members by address, and a major can free one and its cell be used again. The minor's
                // number tells the member from a newer object at the same address (`youngLargeMember`).
                m->join_minor = R.minor_seq;
                rw.ylos_gen.push_back(obj);
                w.ylos_young.push_back(obj);
                e = mk::objEntry(obj, kColYoungYlos);
            }
        }
    }
    pushGreyP(w, e);
}
// TLA-REGION(NR.reachYoungLargeR) end

// TLA-REGION(NR.spineRunR) begin
void NurserySpace::spineRunR(MinorWorker& w, region::RegionWorker& rw, Cons* prev, uint32_t col) {
    RegionState& R = *rg_;
    Cons* first = nullptr;
    size_t k = 0;
    bool truncated = false, needs_heads = false;
    uint32_t pcol = col;
    for (;;) {
        const HPointer t = prev->tail;
        if (t.ptr_ind != 0 || t.ptr == 0) break;
        void* obj = Allocator::fromPointerRaw(t);
        if (obj == nullptr) break;
        const Role r = R.roleOf(obj);
        if (r != Role::Eden && r != Role::PrevBuilders) { evacuateR(w, rw, prev->tail, pcol); break; }
        uint64_t hw = mw::loadHeader(obj);
        if (mw::isForwardWord(hw)) {
            if (hw == mw::kBusy) hw = waitPublishedP(w, obj);
            prev->tail = retarget(t, mw::fwdAddr(hw));
            break;
        }
        const Header hd = headerOfWord(hw);
        // A builder's copy must be scanned as a builder's (`kColBuilder`), and the run scans its copies as survivors'.
        if (hd.tag != Tag_Cons || hd.builder) { evacuateR(w, rw, prev->tail, pcol); break; }
        if (k == MINOR_SPINE_RUN) {
            // The scan of the last copy continues the spine. Another thread may steal the entry as soon as it is
            // shared, so this thread must not touch that copy again.
            pushGreyP(w, mk::objEntry(prev, pcol));
            ++w.spine_splits;
            truncated = true;
            break;
        }
        if (!mw::claim(obj, hw)) { ++w.claim_races; continue; }
        Cons* cc = static_cast<Cons*>(copyClaimedR(w, rw, obj, hw));
        if (Elm::tupleFieldKind(cc->header.unboxed, 0) == 0 && cc->head.p.ptr_ind == 0) needs_heads = true;
        prev->tail = retarget(t, cc);
        if (k == 0) first = cc;
        prev = cc;
        pcol = kColSurv;
        ++k;
    }
    if (needs_heads && k > 0) {
        // After a truncated run the last copy's head is left to the scan of its entry.
        const size_t m = truncated ? k - 1 : k;
        Cons* c = first;
        for (size_t i = 0; i < m; ++i) {
            if (Elm::tupleFieldKind(c->header.unboxed, 0) == 0) evacuateR(w, rw, c->head.p, kColSurv);
            if (i + 1 < m) c = static_cast<Cons*>(Allocator::fromPointerRaw(c->tail));
        }
    }
}
// TLA-REGION(NR.spineRunR) end

// TLA-REGION(NR.scanEntryR) begin
void NurserySpace::scanEntryR(MinorWorker& w, uint64_t e) {
    region::RegionWorker& rw = rg_->rw[w.index];
    void* obj = mk::entryAddr(e);
    Header* hdr = getHeader(obj);
    if (mk::isChunk(e)) {
        // The field of a chunk entry is the chunk's number times 8, plus the kind of the object.
        const uint32_t f = mk::entryField(e);
        const uint64_t k = f >> 3;
        const uint32_t col = f & 7;
        if (hdr->tag == Tag_Array) {
            ElmArray* arr = static_cast<ElmArray*>(obj);
            const uint64_t lo = k * MINOR_CHUNK_ELEMS;
            const uint64_t hi = std::min<uint64_t>(arr->length, lo + MINOR_CHUNK_ELEMS);
            for (uint64_t i = lo; i < hi; ++i) evacuateR(w, rw, arr->elements[i].p, col);
        } else {
            ListBacking* lb = static_cast<ListBacking*>(obj);
            const uint64_t lo = lb->hd + k * MINOR_CHUNK_ELEMS;
            const uint64_t hi = std::min<uint64_t>(hdr->size, lo + MINOR_CHUNK_ELEMS);
            for (uint64_t i = lo; i < hi; ++i) evacuateR(w, rw, lb->elems[i].p, col);
        }
        return;
    }
    const uint32_t col = mk::entryField(e);
    if (col == kColYoungYlos || col == kColHandYlos) ++w.ylos_scans;
    auto ev = [&](HPointer& hp) { evacuateR(w, rw, hp, col); };
    switch (hdr->tag) {
        case Tag_Cons: {
            Cons* c = static_cast<Cons*>(obj);
            if (Elm::tupleFieldKind(hdr->unboxed, 0) == 0) ev(c->head.p);
            if (use_hybrid_dfs_) spineRunR(w, rw, c, col);
            else ev(c->tail);
            break;
        }
        case Tag_ListBacking: {
            if ((hdr->unboxed & 0x3) != 0) break;
            ListBacking* lb = static_cast<ListBacking*>(obj);
            u32 hi = hdr->size;
            // Every chunk but the first becomes a grey entry of its own, so that other threads can scan it.
            if (hdr->size - lb->hd > MINOR_CHUNK_ELEMS) {
                for (uint64_t k = 1; lb->hd + k * MINOR_CHUNK_ELEMS < hdr->size; ++k) {
                    pushGreyP(w, mk::chunkEntry(obj, static_cast<uint32_t>((k << 3) | col)));
                    ++w.chunks;
                }
                hi = lb->hd + MINOR_CHUNK_ELEMS;
            }
            for (u32 i = lb->hd; i < hi; i++) ev(lb->elems[i].p);
            break;
        }
        case Tag_Array: {
            ElmArray* arr = static_cast<ElmArray*>(obj);
            if ((arr->header.unboxed & 0x3) != 0) break;
            u32 hi = arr->length;
            // As for a list backing.
            if (arr->length > MINOR_CHUNK_ELEMS) {
                for (uint64_t k = 1; k * MINOR_CHUNK_ELEMS < arr->length; ++k) {
                    pushGreyP(w, mk::chunkEntry(obj, static_cast<uint32_t>((k << 3) | col)));
                    ++w.chunks;
                }
                hi = MINOR_CHUNK_ELEMS;
            }
            for (u32 i = 0; i < hi; i++) ev(arr->elements[i].p);
            break;
        }
        default:
            forEachChildSlot(obj, ev);
            break;
    }
}
// TLA-REGION(NR.scanEntryR) end

// ---------------------------------------------------------------------------
// The region minor
// ---------------------------------------------------------------------------

// TLA-REGION(NR.minorGCRegion) begin
void NurserySpace::minorGCRegion(OldGenSpace& oldgen, const StackMapRoots& stackmap_roots,
                                 MinorGCRecord* rec) {
#if !ENABLE_GC_PHASE_TIMERS
    (void)rec;
#endif
    RegionState& R = *rg_;
    minor_gc_running_ = true;
    oldgen.setInMinorGC(true);
    minor_color_ = !minor_color_;
    young_large_scan_.clear();
    R.in_minor = true;
#if ECO_HEAP_VALIDATE
    in_minor_gc_ = true;
    // Eden is checked before anything is copied, so that a corrupt object is reported where the mutator left it.
    for (char* p = R.eden_base; p < bump_.ptr;) {
        const Header* h = getHeader(p);
        const size_t sz = getObjectSize(p);
        if (h->tag > Tag_Forward || sz == 0 || p + sz > bump_.ptr) {
            std::fprintf(stderr, "[heap-validate] eden pre-walk: bad object at %p (tag %u size %zu)\n",
                         (void*)p, (unsigned)h->tag, sz);
            std::fflush(stderr);
            std::abort();
        }
        if (const char* bad = checkStringHashSlot(p)) {
            std::fprintf(stderr, "[heap-validate] eden pre-walk: obj=%p tag=%u: %s (HEAP_088)\n",
                         (void*)p, (unsigned)h->tag, bad);
            std::fflush(stderr);
            std::abort();
        }
        p += sz;
    }
#endif
#if P1_CENSUS_COMPILED
    p1::onMinorStart(oldgen, ++census_minor_seq_);
#endif
#if ENABLE_GC_STATS
    const size_t from_space_used = objectBytesAllocated();
    auto gc_start = GC_STATS_TIMER_START();
#endif
#if ENABLE_GC_PHASE_TIMERS
    const bool T = rec != nullptr;
    uint64_t tp = T ? GCStats::nowSinceProcessStartNs() : 0;
    auto lap = [&]() -> uint64_t {
        const uint64_t now = GCStats::nowSinceProcessStartNs();
        const uint64_t d = now - tp;
        tp = now;
        return d;
    };
    const uint64_t surv0 = stats.objects_survived;
    uint64_t survb0 = 0;
    if (T) for (int i = 0; i < GCStats::NUM_ALLOC_TAGS; ++i) survb0 += stats.survived_bytes_by_tag[i];
#endif
    ++R.minor_seq;
    ++R.rs.minors;

    // ---- Roles, as the file comment gives them ----
    R.fill = R.hand = R.retire = R.prev = -1;
    unsigned nonfree = 0;
    for (unsigned u = 0; u < R.n_surv; ++u) {
        const int i = static_cast<int>(u);
        switch (R.x[u].state) {
            case region::XState::Young:
                if (R.x[u].age == R.tenure_age) R.hand = i;
                if (R.x[u].age == 1) R.prev = i;              // Its builders are copied like eden.
                ++nonfree;
                break;
            case region::XState::Tenuring: R.retire = i; ++nonfree; break;
            case region::XState::Free: if (R.fill < 0) R.fill = i; break;
        }
    }
    if (R.fill < 0 || nonfree > R.tenure_age + 1)
        regionFatal("TV10: no Free survivor extent at minor start", nullptr, nullptr, nonfree);
    if (R.retire >= 0 && R.job.state != region::TenureJob::State::Merged)
        regionFatal("TV1: the retiring extent's tenure job was not merged", nullptr, nullptr,
                    static_cast<uint64_t>(R.job.state));
    region::Extent& F = R.x[R.fill];
    F.clearContents();
    R.fill_base = F.base;
    R.fill_end = F.base + R.set.capacity;
    R.bld_bottom.store(R.fill_end, std::memory_order_relaxed);
    R.rebuildRoles(true);

    // ---- Large bodies and young large objects of the extents that stay in place ----
    // This minor does not visit most of the objects in the Hand and Age extents, so it would not find what they keep
    // alive outside the nursery. The large bodies and young large objects that the extents list are therefore given
    // this minor's colour here, so that `sweepNurseryLargeBodies` leaves them alone at the end of this minor.
    R.hand_ylos.clear();
    R.hand_ylos_reached.clear();
    if (R.hand >= 0) {
        region::Extent& Hx = R.x[R.hand];
        // `lb_bodies` lists bodies by address. A major may have freed one, and a young large object may now be in its
        // cell. `markLargeBodySeen` leaves such an object alone. With this minor's colour it would be taken for one
        // already reached, and its references would not be scanned.
        if (!test_no_body_remark_) {
            for (const HPointer& b : Hx.lb_bodies) oldgen.markLargeBodySeen(b, minor_color_);
        }
        for (void* y : Hx.ylos_gen) {
            // Null if a major has freed the member. A newer young large object may then have the same address. It does
            // not belong to this extent, and must be reached and scanned as any other.
            OldGenSpace::LargeBodyMeta* m = oldgen.youngLargeMember(y, Hx.gen_minor);
            if (m == nullptr) continue;
            m->color = minor_color_;
            R.hand_ylos.push_back(tw::YlosEntry{static_cast<const char*>(y),
                                                static_cast<const char*>(y) + getObjectSize(y)});
        }
        std::sort(R.hand_ylos.begin(), R.hand_ylos.end(),
                  [](const tw::YlosEntry& a, const tw::YlosEntry& b) { return a.obj < b.obj; });
        R.hand_ylos_reached.assign(R.hand_ylos.size(), 0);
    }
    // The same for the Age extents. This is repeated at every minor until they are handed over.
    R.age_ylos.clear();
    for (unsigned u = 0; u < R.n_surv; ++u) {
        const int i = static_cast<int>(u);
        region::Extent& Ax = R.x[u];
        if (Ax.state != region::XState::Young || i == R.hand) continue;
        if (!test_no_body_remark_) {
            for (const HPointer& b : Ax.lb_bodies) oldgen.markLargeBodySeen(b, minor_color_);
        }
        for (void* y : Ax.ylos_gen) {
            OldGenSpace::LargeBodyMeta* m = oldgen.youngLargeMember(y, Ax.gen_minor);
            if (m == nullptr) continue;
            m->color = minor_color_;
            R.age_ylos.push_back(tw::YlosEntry{static_cast<const char*>(y),
                                               static_cast<const char*>(y) + getObjectSize(y)});
        }
    }
    std::sort(R.age_ylos.begin(), R.age_ylos.end(),
              [](const tw::YlosEntry& a, const tw::YlosEntry& b) { return a.obj < b.obj; });

    // ---- The number of workers ---- `minorThreads()`, but one if the space to be collected holds less than
    // `minor_parallel_min_bytes`, dead objects included, or if the fill might not have room for all of them together
    // with the most that the LABs can waste. `chooseMinorWorkers` explains the bound. Builders do not go through a
    // LAB, but they take room in the same extent, so they are counted.
    const size_t eden_bytes = static_cast<size_t>(bump_.ptr - R.eden_base);
    const size_t hb_bytes = R.prev >= 0 ? R.x[R.prev].bld_bytes : 0;
    const size_t s_in = eden_bytes + hb_bytes;
    unsigned n = oldgen.minorThreads();
    if (n < 1) n = 1;
    if (n > 1 && s_in < config_->minor_parallel_min_bytes) n = 1;
    const size_t lab = config_->minor_lab_bytes;
    if (n > 1) {
        const size_t rmax = lab / 64;
        const size_t waste = (s_in / (lab - rmax) + n) * rmax + static_cast<size_t>(n) * lab;
        if (s_in + waste > R.set.capacity) n = 1;
    }
#if ENABLE_GC_STATS
    if (n == 1 && oldgen.minorThreads() > 1) stats.pmin.serial_small++;
#endif

    par_oldgen_ = &oldgen;
    par_n_ = n;
    prefetch_children_ = config_->minor_prefetch_children;
    for (unsigned i = 0; i < n; ++i) {
        if (!minor_workers_[i]) minor_workers_[i] = std::make_unique<MinorWorker>();
        minor_workers_[i]->resetRun();
        minor_workers_[i]->index = i;
        R.rw[i].reset();
    }

    // If the old generation is being swept, one slice of the sweep is done here, before the copying starts. The
    // serial semi-space minor sweeps as it promotes. This minor promotes nothing, so its slice is sized by the number
    // of objects that the last merged tenure job promoted.
    if (oldgen.gc_phase_ == GCPhase::Sweeping) {
        const size_t d = oldgen.config_->minor_sweep_divisor;
        const size_t per = (d == 0) ? 0 : oldgen.config_->sweep_work_budget / d;
        const size_t budget = per * last_minor_promoted_;
        if (budget > 0) oldgen.lazySweep(NUM_SIZE_CLASSES, budget);
    }

    // Survivors are taken from the whole extent, although builders are taken from its other end. That the two have not
    // met is checked once the LABs are closed. A lone worker's LAB is the whole extent, and no object bypasses it for
    // its size, so no LAB is ever retired and no filler is left among the copies.
    if (n == 1) {
        tospace_.reset(R.fill_base, R.fill_end, R.set.capacity);
        tospace_.direct_min = SIZE_MAX;
        tospace_.retire_max = 0;
    } else {
        tospace_.reset(R.fill_base, R.fill_end, lab);
    }
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->par_sweep_ns = lap();
#endif

    // ---- The roots, on this thread alone as worker 0, in the order of the semi-space minor ----
    MinorWorker& w0 = *minor_workers_[0];
    region::RegionWorker& rw0 = R.rw[0];
    for (HPointer* root : root_set.getRoots()) evacuateR(w0, rw0, *root, kColRoot);
    for (HPointer* root : stackmap_roots.get()) evacuateR(w0, rw0, *root, kColRoot);
    for (uint64_t* root : root_set.getJitRoots()) {
        const uint64_t raw = *root;
        if (isConstantBits(raw) || raw == 0) continue;
        // The word may carry a constructor index above its address. The range test needs the address alone, and
        // `evacuateR` keeps the index.
        char* p = static_cast<char*>(hpToAddr(hpFromBits(raw)));
        if (p < heap_base_ || p >= heap_base_ + heap_reserved_) continue;
        HPointer hp = hpFromBits(raw);
        // `hp` is a local copy. That is safe because `evacuateR` keeps no slot of a root (`kColRoot`).
        evacuateR(w0, rw0, hp, kColRoot);
        *root = hpBits(hp);
    }
    for (const auto& range : root_set.getStackRootRanges()) {
        for (size_t i = 0; i < range.count; ++i)
            if (stackRangeSlotIsRoot(range.hpointer_mask, i)) evacuateR(w0, rw0, range.base[i], kColRoot);
    }
    for (HPointer* slot : root_set.getSingleRoots()) evacuateR(w0, rw0, *slot, kColRoot);
    {
        const auto& scanners = root_set.getExternalRootScanners();
        for (size_t i = 0; i < scanners.size(); ++i) {
            scanners[i]([&](uint64_t& ref) {
                HPointer& hp = reinterpret_cast<HPointer&>(ref);
                if (hp.ptr_ind != 0) return;
                evacuateR(w0, rw0, hp, kColRoot);
            });
        }
    }
#if ENABLE_GC_PHASE_TIMERS
    if (T) {
        rec->par_roots_ns = lap();
        rec->roots_longlived_jit_ns = rec->par_roots_ns;
    }
#endif

    // ---- The drain ----
    // Worker 0's private entries are dealt round-robin. Any it has already shared stay in its deque. This thread may
    // push to the other workers' deques because no other thread uses them until the run below starts. With more than
    // one worker, `GCMarkGang::run` posts the run under the gang's lock, and that makes the pushes visible to the
    // members. This thread takes part as member 0, and `run` returns when every member has.
    {
        std::vector<uint64_t> greys;
        greys.swap(w0.stack);
        const size_t h0 = w0.head;
        w0.head = 0;
        w0.priv.store(0, std::memory_order_relaxed);
        for (size_t i = h0; i < greys.size(); ++i) minor_workers_[(i - h0) % n]->deque.push(greys[i]);
    }
    gc::GCMarkGang* gang = n > 1 ? &oldgen.ensureGang() : nullptr;
    const unsigned jitter = gang ? gang->jitterUs() : 0;
    mk::SliceControl ctl(mk::kDrainBudget, n, jitter, n);
    for (unsigned i = 0; i < n; ++i) minor_workers_[i]->ctr.resetRun(i);
#if ENABLE_GC_STATS
    const uint64_t cpu0 = gang ? gang->stats().member_cpu_ns.load(std::memory_order_relaxed) : 0;
#endif
    if (n == 1) {
        RegionEnv env{*this};
        mk::runMarkerLoop(env, 0, ctl);
    } else {
        RegionRunArgs args{this, &ctl};
        gang->run(&NurserySpace::regionWorkerEntry, &args, n);
    }
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->par_drain_ns = lap();
#endif
    for (unsigned i = 0; i < n; ++i) {
        MinorWorker& w = *minor_workers_[i];
        if (w.stack.size() != w.head || !w.deque.emptyApprox())
            regionFatal("work left in a region minor worker after termination", nullptr, nullptr, i);
        w.deque.reset();
    }

    // ---- Closing the LABs ----
    uint64_t filler = 0;
    {
        minorwork::Lab labs[OldGenSpace::kMaxMinorWorkers];
        for (unsigned i = 0; i < n; ++i) labs[i] = minor_workers_[i]->lab;
        filler = mw::closeLabs(tospace_, labs, n, [&](char* p, size_t bytes) { writeFiller(p, bytes); });
        for (unsigned i = 0; i < n; ++i) filler += minor_workers_[i]->lc.filler_bytes;
    }
    char* const top = tospace_.top.load(std::memory_order_relaxed);
    char* const bld_lo = R.bld_bottom.load(std::memory_order_relaxed);
    if (top > bld_lo) regionFatal("the fill overflowed: survivors collided with the builder area", top, bld_lo);
    copy_ptr_ = top;

    // ---- Merging what the workers recorded, in worker order ----
    std::vector<void*> S_all;
    std::vector<uint64_t*> H_all;
    std::vector<void*> SA_all;
    uint64_t n_surv = 0, b_fill = 0, b_bld = 0, resolved = 0;
    for (unsigned i = 0; i < n; ++i) {
        MinorWorker& w = *minor_workers_[i];
        region::RegionWorker& rw = R.rw[i];
        S_all.insert(S_all.end(), rw.S.begin(), rw.S.end());
        H_all.insert(H_all.end(), rw.H.begin(), rw.H.end());
        SA_all.insert(SA_all.end(), rw.SA.begin(), rw.SA.end());
        for (size_t c = 0; c < NUM_SIZE_CLASSES; ++c) F.class_count[c] += rw.class_count[c];
        F.lb_bodies.insert(F.lb_bodies.end(), rw.lb_bodies.begin(), rw.lb_bodies.end());
        F.ylos_gen.insert(F.ylos_gen.end(), rw.ylos_gen.begin(), rw.ylos_gen.end());
        n_surv += w.n_surv;
        b_fill += rw.b_fill;
        b_bld += rw.b_bld;
        resolved += rw.resolved;
        R.rs.copies_under16 += rw.under16;
        young_large_scan_.insert(young_large_scan_.end(), w.ylos_young.begin(), w.ylos_young.end());
#if ENABLE_GC_STATS
        stats.mergeCopyCounts(w.copies);
        stats.lp.ylos_reach_calls += w.ylos_reach_calls;
        stats.lp.ylos_scans += w.ylos_scans;
        ParMinorStats& p = stats.pmin;
        p.lab_claims += w.lc.lab_claims;
        p.direct_claims += w.lc.direct_claims;
        p.claim_races += w.claim_races;
        p.busy_waits += w.busy_waits;
        p.spine_splits += w.spine_splits;
        p.chunks += w.chunks;
        p.steals += w.ctr.steals;
        p.steal_aborts += w.ctr.steal_aborts;
        p.idle_spins += w.ctr.idle_spins;
        p.idle_yields += w.ctr.idle_yields;
        p.idle_sleeps += w.ctr.idle_sleeps;
#endif
    }
    // Not done by the workers themselves, because `markLargeBodySeen` takes no lock.
    for (unsigned i = 0; i < n; ++i)
        for (const HPointer& b : minor_workers_[i]->lb_seen) oldgen.markLargeBodySeen(b, minor_color_);
    F.surv_top = top;
    F.bld_lo = bld_lo;
    F.bld_hi = R.fill_end;
    F.obj_bytes = b_fill;
    F.bld_bytes = b_bld;
    F.gen_minor = R.minor_seq;
    if (static_cast<size_t>(top - F.base) > F.hw) F.hw = static_cast<size_t>(top - F.base);
    R.S_m = b_fill + b_bld;
    R.rs.starts += S_all.size();
    R.rs.heal_slots += H_all.size();
    R.rs.resolved += resolved;
    R.rs.age_starts += SA_all.size();
    R.pend_S.swap(S_all);
    R.pend_H.swap(H_all);
    R.pend_SA.swap(SA_all);
#if ENABLE_GC_STATS
    {
        ParMinorStats& p = stats.pmin;
        if (n > 1) {
            p.minors_parallel++;
            p.workers_sum += n;
        }
        p.filler_bytes_total += filler;
        if (filler > p.filler_bytes_max) p.filler_bytes_max = filler;
        if (gang) p.member_cpu_ns += gang->stats().member_cpu_ns.load(std::memory_order_relaxed) - cpu0;
    }
#endif
#if ECO_HEAP_VALIDATE
    // Walks the fill. The messages name three checks. PM1: there are as many objects as the workers counted. PM2: no
    // copy refers to eden, the previous fill's builder area, the retiring extent or an unused part of the nursery.
    // PM3: the survivor part parses from object to object, and its filler bytes are those counted. The others check
    // that the survivor part holds no builder and only objects of age 1, and the builder area only builders of age 0.
    {
        uint64_t objs = 0, fill_seen = 0;
        auto checkChildren = [&](char* p) {
            forEachChildSlot(p, [&](HPointer& hp) {
                if (hp.ptr_ind != 0 || hp.ptr == 0) return;
                void* c = Allocator::fromPointerRaw(hp);
                const Role r = R.roleOf(c);
                if (r == Role::Eden || r == Role::PrevBuilders || r == Role::Retire || r == Role::Stale) {
                    std::fprintf(stderr, "[heap-validate] region PM2: fill copy %p (tag %u) points into "
                                 "%s (%p)\n", (void*)p, (unsigned)getHeader(p)->tag, region::roleName(r), c);
                    std::fflush(stderr);
                    std::abort();
                }
            });
        };
        for (char* p = F.base; p < top;) {
            const Header* h = getHeader(p);
            const size_t sz = getObjectSize(p);
            if (h->tag > Tag_Forward || sz == 0 || p + sz > top) regionFatal("PM3: the fill does not parse", p, top, h->tag, sz);
            if (h->tag == Tag_Free) { fill_seen += sz; p += sz; continue; }
            if (h->builder) regionFatal("a builder in the fill's survivor part (trap 13)", p);
            if (h->age != 1) regionFatal("a fill survivor with age != 1", p, nullptr, h->age);
            ++objs;
            checkChildren(p);
            p += sz;
        }
        for (char* p = bld_lo; p < R.fill_end;) {
            const size_t sz = getObjectSize(p);
            const Header* h = getHeader(p);
            if (!h->builder || h->age != 0) regionFatal("a non-builder in the builder area", p, nullptr, h->builder, h->age);
            ++objs;
            checkChildren(p);
            p += sz;
        }
        if (fill_seen != filler) regionFatal("PM3: filler bytes found != closed", F.base, top, fill_seen, filler);
        if (objs != n_surv) regionFatal("PM1: fill objects != copies counted", F.base, top, objs, n_surv);
    }
#endif
#if ENABLE_GC_PHASE_TIMERS
    auto t_loop_exit = GC_STATS_TIMER_START();
    if (T) {
        rec->workers = n;
        rec->filler_bytes = filler;
        rec->par_close_ns = lap();
        rec->rg_starts = R.pend_S.size();
        rec->rg_heal_recorded = R.pend_H.size();
        rec->rg_resolved = resolved;
        rec->rg_fill_obj_bytes = b_fill;
        rec->rg_bld_bytes = b_bld;
    }
#endif

    // ---- The end of the minor ----
    checkAndGrow();   // Compares `S_m`, set above, with the capacity.

    // The retiring extent becomes Free. The roots and the drain have redirected every reference into it that they met,
    // and nothing reads its shadow for this use of the extent again.
    if (R.retire >= 0) {
        region::Extent& Xr = R.x[R.retire];
#if ECO_HEAP_VALIDATE
        if (Xr.surv_top > Xr.base) std::memset(Xr.base, 0xDD, static_cast<size_t>(Xr.surv_top - Xr.base));
        if (Xr.bld_hi > Xr.bld_lo) std::memset(Xr.bld_lo, 0xDD, static_cast<size_t>(Xr.bld_hi - Xr.bld_lo));
#endif
        Xr.clearContents();
        Xr.state = region::XState::Free;
    }

    // With eden flip the other eden takes over, and this one stays unused until the end of the next minor, so that a
    // stale reference into it can be caught. Without it the same eden is used again. New objects are placed over
    // whatever was left there, unless the environment asks for zeroes (`ECO_NURSERY_BULK_CLEAR`), which are written
    // as far as that eden has been used, or in validate builds for poison (`ECO_NURSERY_POISON`), which takes
    // precedence.
    {
#if ENABLE_GC_STATS
        const uint64_t tz = GCStats::nowSinceProcessStartNs();
#endif
        static const bool bulk_clear = [] {
            const char* e = std::getenv("ECO_NURSERY_BULK_CLEAR");
            return e != nullptr && e[0] == '1';
        }();
#if ECO_HEAP_VALIDATE
        const bool poison = nursery_poison_enabled();
#else
        const bool poison = false;
#endif
        char* old_eden = R.eden_base;
        char* old_top = bump_.ptr;
        if (old_top > R.eden_dirty[R.eden_cur]) R.eden_dirty[R.eden_cur] = old_top;
        if (R.flip) {
#if ECO_HEAP_VALIDATE
            if (old_top > old_eden) std::memset(old_eden, 0xDD, static_cast<size_t>(old_top - old_eden));
#endif
            R.eden_cur ^= 1u;
            R.eden_base = R.set.extent(R.eden_k[R.eden_cur]);
        }
        char* ne = R.eden_base;
        if (poison) {
            std::memset(ne, 0xD8, R.set.capacity);
            R.eden_dirty[R.eden_cur] = ne;
        } else if (bulk_clear) {
            char* hw = R.eden_dirty[R.eden_cur];
            if (hw > ne) std::memset(ne, 0, static_cast<size_t>(hw - ne));
            R.eden_dirty[R.eden_cur] = ne;
        }
        (void)old_eden;
#if ENABLE_GC_STATS
        R.rs.eden_clear_ns += GCStats::nowSinceProcessStartNs() - tz;
#endif
    }

    // The Hand and Age extents move on, as the file comment gives it. The fill's state is still Free here.
    for (unsigned u = 0; u < R.n_surv; ++u) {
        const int i = static_cast<int>(u);
        region::Extent& X = R.x[u];
        if (i == R.fill || X.state != region::XState::Young) continue;
        if (i == R.hand) {
            X.state = region::XState::Tenuring;
            X.age = 0;
        } else {
            ++X.age;
        }
    }
    F.state = region::XState::Young;
    F.age = 1;
    R.fill = R.hand = R.retire = R.prev = -1;
    R.rebuildRoles(false);
    R.in_minor = false;
    {
        unsigned nf = 0;
        for (unsigned i = 0; i < R.n_surv; ++i) if (R.x[i].state != region::XState::Free) ++nf;
        if (nf > R.rs.max_nonfree) R.rs.max_nonfree = nf;
        if (nf > R.tenure_age + 1)
            regionFatal("TV10: more than k + 1 survivor extents in use between minors", nullptr, nullptr, nf);
    }
    refreshCapacityCaches();
    filler_bytes_ = filler_bytes_to_ = 0;
    bump_.ptr = R.eden_base;
    survivor_end_ = R.eden_base;
    bump_.end = computeAllocEnd();
#if ECO_HEAP_VALIDATE
    in_minor_gc_ = false;
    regionEndMinorValidate(oldgen);
#endif
#if P1_CENSUS_COMPILED
    if (censusEnabled()) censusRecordRegion(oldgen);
#endif
#if ENABLE_GC_STATS
    {
        const size_t to_space_used = objectBytesAllocated();
        const size_t bytes_freed = from_space_used > to_space_used ? from_space_used - to_space_used : 0;
        const uint64_t elapsed_ns = GC_STATS_TIMER_ELAPSED_NS(gc_start);
#if ENABLE_GC_PHASE_TIMERS
        if (T) {
            rec->tail_ns = static_cast<uint64_t>(GC_STATS_TIMER_ELAPSED_NS(t_loop_exit));
            rec->nursery_pause_ns = elapsed_ns;
            rec->survived = stats.objects_survived - surv0;
            uint64_t survb1 = 0;
            for (int i = 0; i < GCStats::NUM_ALLOC_TAGS; ++i) survb1 += stats.survived_bytes_by_tag[i];
            rec->survived_bytes = survb1 - survb0;
        }
#endif
        GC_STATS_MINOR_RECORD_GC_END(stats, elapsed_ns, bytes_freed);
    }
#endif
#if ENABLE_GC_PHASE_TIMERS
    const uint64_t t_lb = T ? GCStats::nowSinceProcessStartNs() : 0;
#endif
    // This must come after every stamp of this minor's colour, the last of which are made in the merge of `lb_seen`.
    oldgen.sweepNurseryLargeBodies(minor_color_);
#if ECO_HEAP_VALIDATE
    validateYoungLarge(oldgen);
#endif
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->large_body_sweep_ns = GCStats::nowSinceProcessStartNs() - t_lb;
#endif
    par_oldgen_ = nullptr;
    minor_gc_running_ = false;
    oldgen.setInMinorGC(false);
#if ECO_HEAP_VALIDATE
    oldgen.validateEveryNthMinor();
#endif
    R.last_minor_end_ns = GCStats::nowSinceProcessStartNs();
    syncRegionStats();
}
// TLA-REGION(NR.minorGCRegion) end

#if ECO_HEAP_VALIDATE
// The messages name three checks, made in this order. TV2Y covers the Young extents, TV2 the Tenuring extent, and
// HEAP_005 the old generation. The objects of each that are walked must also pass `validateCanonicalKinds`.
void NurserySpace::regionEndMinorValidate(OldGenSpace& oldgen) {
    RegionState& R = *rg_;
    // TV2Y: within the nursery, an object of a Young extent refers only to the survivor part of a Young or Tenuring
    // extent, or to the builder area of the Young extent of age 1. That holds for dead objects too. One that the ageing
    // mark of a tenure job found dead is made a filler when the job is merged, which is before the extent that the job
    // tenured is freed.
    auto youngOk = [&](const char* c) {
        const int j = R.extentOf(c);
        if (j < 0) return false;
        const region::Extent& Y = R.x[j];
        if (Y.state == region::XState::Free) return false;
        if (c >= Y.base && c < Y.surv_top) return true;
        return Y.state == region::XState::Young && Y.age == 1 && c >= Y.bld_lo && c < Y.bld_hi;
    };
    for (unsigned i = 0; i < R.n_surv; ++i) {
        region::Extent& X = R.x[i];
        if (X.state != region::XState::Young) continue;
        auto check = [&](char* lo, char* hi) {
            for (char* p = lo; p < hi;) {
                const size_t sz = getObjectSize(p);
                if (getHeader(p)->tag != Tag_Free) {
                    validateCanonicalKinds(p, "region minor (young survivor)");
                    forEachChildSlot(p, [&](HPointer& hp) {
                        if (hp.ptr_ind != 0 || hp.ptr == 0) return;
                        char* c = static_cast<char*>(Allocator::fromPointerRaw(hp));
                        if (!R.contains(c) || youngOk(c)) return;
                        std::fprintf(stderr, "[heap-validate] TV2Y: young object %p (tag %u, extent age %u) "
                                     "has a child %p in %s\n", (void*)p, (unsigned)getHeader(p)->tag, X.age,
                                     (void*)c, region::roleName(R.roleOf(c)));
                        std::fflush(stderr);
                        std::abort();
                    });
                }
                p += sz;
            }
        };
        check(X.base, X.surv_top);
        if (X.age == 1) check(X.bld_lo, X.bld_hi);
    }
    // TV2: within the nursery, a survivor in the Tenuring extent refers only to survivors in the same extent.
    for (unsigned i = 0; i < R.n_surv; ++i) {
        region::Extent& X = R.x[i];
        if (X.state != region::XState::Tenuring) continue;
        for (char* p = X.base; p < X.surv_top;) {
            const size_t sz = getObjectSize(p);
            if (getHeader(p)->tag != Tag_Free) {
                validateCanonicalKinds(p, "region minor (tenuring survivor)");
                forEachChildSlot(p, [&](HPointer& hp) {
                    if (hp.ptr_ind != 0 || hp.ptr == 0) return;
                    char* c = static_cast<char*>(Allocator::fromPointerRaw(hp));
                    if (!R.contains(c)) return;
                    if (c >= X.base && c < X.surv_top) return;
                    std::fprintf(stderr, "[heap-validate] TV2: tenuring object %p (tag %u) has a "
                                 "child %p in %s\n", (void*)p, (unsigned)getHeader(p)->tag, (void*)c,
                                 region::roleName(R.roleOf(c)));
                    std::fflush(stderr);
                    std::abort();
                });
            }
            p += sz;
        }
    }
    // Apart from what is skipped below, no marked object in a uniform old-generation block refers to the nursery's
    // memory. The walk covers the old generation, so it is made only on every 64th call, counted over the whole
    // process.
    static uint64_t tick = 0;
    if ((++tick & 63) != 0) return;
    oldgen.syncCursorLiveBytes();
    for (size_t pos = 0; pos < oldgen.blocks_.size(); ++pos) {
        const BlockId id = oldgen.blocks_.idAt(pos);
        const BlockInfo& blk = oldgen.blocks_.info(id);
        if (blk.alloc_state == OldGenSpace::kAllocTenure) continue;   // Granted to a tenure job.
        const bool uniform = !blk.is_large && blk.size_class < oldgen.num_size_classes_;
        if (!uniform) continue;   // Parsing a mixed block header by header is not safe during a sweep.
        const size_t cell = OldGenSpace::classToSize(blk.size_class);
        for (char* p = blk.start; p + cell <= blk.end_of_objects; p += cell) {
            if (!oldgen.isMarkedInBlockRelaxed(id, p)) continue;
            uint64_t raw;
            std::memcpy(&raw, p, sizeof(raw));
            if (raw == 0 || getHeader(p)->tag >= Tag_Forward) continue;
            if (oldgen.youngLargeMeta(p) != nullptr) continue;   // A young large object may refer to the nursery.
            // Children in the nursery are not read by this check. The walk below aborts at them.
            validateCanonicalKinds(p, "region minor (old gen, every 64th)",
                                   [&](const void* c) { return !R.contains(static_cast<const char*>(c)); });
            forEachChildSlot(p, [&](HPointer& hp) {
                if (hp.ptr_ind != 0 || hp.ptr == 0) return;
                char* c = static_cast<char*>(Allocator::fromPointerRaw(hp));
                if (!R.contains(c)) return;
                std::fprintf(stderr, "[heap-validate] HEAP_005 (region): old object %p (tag %u) "
                             "points into the nursery %p (%s)\n", (void*)p, (unsigned)getHeader(p)->tag,
                             (void*)c, region::roleName(R.roleOf(c)));
                std::fflush(stderr);
                std::abort();
            });
        }
    }
}
#endif

}  // namespace Elm
