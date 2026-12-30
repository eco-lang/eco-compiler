// The parallel copier of the semi-space minor collection. `NurserySpace::minorGC` calls `minorGCParallel` in place of
// the serial copier when `chooseMinorWorkers` returns a nonzero thread count, and keeps its own work before and after.
//
// A run has fixed phases. Worker 0, which is the calling thread, evacuates every root alone. The grey entries on its
// private stack are dealt round-robin into the workers' deques. The workers then drain the grey work together under
// `markwork::runMarkerLoop`, which owns stealing and termination. Once they have stopped, worker 0 closes the LABs,
// adds up the workers' counts, and applies the large-body operations that they deferred. Two workers that reach the
// same from-space object agree on which copies it through the claim protocol of `MinorWork.hpp`. A young large object
// is not copied, and `ylos_mu_` decides which worker reaches it first.
//
// A grey entry names an object still to be scanned (`markwork::objEntry`), or a later chunk of a large array or list
// backing (`markwork::chunkEntry`). The field of an object entry is 1 for a young large object that stays young, and
// otherwise 0. That is how a scan tells such a parent, which lies outside the nursery, from a promoted one.
//
// Each worker keeps new entries on a private stack. It considers sharing them after a push that leaves a multiple of
// 32 there, and after every 64th entry it takes from there: if at least 64 are left and its deque looks empty, half of
// them move to the deque, where others can steal them. It moves all of them there before it goes idle.

#include "NurserySpace.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Allocator.hpp"
#include "GCHelperPool.hpp"
#include "HeapChildWalk.hpp"
#include "ListKindCheck.hpp"
#include "OldGenSpace.hpp"
#include "StackMapRoots.hpp"

#if ECO_HEAP_VALIDATE
// The object that `scanEntryP` or `scanObject` last began to scan on this thread, with its tag and size.
// NurserySpace.cpp defines them and prints them in its reports.
extern thread_local void* g_scan_parent;
extern thread_local int g_scan_tag;
extern thread_local Elm::u32 g_scan_size;
#endif

namespace Elm {

namespace mw = minorwork;
namespace mk = markwork;

static_assert(mw::kTagForward == static_cast<uint64_t>(Tag_Forward),
              "MinorWork.hpp's Tag_Forward must match Heap.hpp");

namespace {

/// Returns whether an object with tag `tag` can hold references that `scanEntryP` must follow, so that its copy needs
/// a grey entry. False for the header of a large String or Bytes: its one reference is to its body, which does not
/// move, and `copyClaimed` records that body for `minorGCParallel` to report.
inline bool tagHasChildren(uint32_t tag) {
    switch (tag) {
        case Tag_Tuple2: case Tag_Tuple3: case Tag_Custom: case Tag_Record:
        case Tag_DynRecord: case Tag_Closure: case Tag_Cons: case Tag_ConsChunk:
        case Tag_ListBacking: case Tag_Task: case Tag_Process: case Tag_Array:
        case Tag_StringSlice: case Tag_StringUtf8View: case Tag_ByteBufferSlice:
        case Tag_StringRope: case Tag_Hashed:
            return true;
        default:
            return false;
    }
}

/// Returns the header whose bits are the word `w`.
inline Header headerOf(uint64_t w) {
    Header h;
    std::memcpy(&h, &w, sizeof(h));
    return h;
}
/// Returns the word whose bits are the header `h`.
inline uint64_t wordOf(const Header& h) {
    uint64_t w;
    std::memcpy(&w, &h, sizeof(w));
    return w;
}

#if ECO_HEAP_VALIDATE
/// Prints the failed check `what` on standard error, with two addresses and two numbers for context, and aborts. The
/// addresses are only printed, and may be null.
[[noreturn]] void pmFail(const char* what, const void* a, const void* b = nullptr,
                         uint64_t x = 0, uint64_t y = 0) {
    std::fprintf(stderr, "[heap-validate] %s: %p %p (%llu, %llu)\n", what, a, b,
                 (unsigned long long)x, (unsigned long long)y);
    std::fflush(stderr);
    std::abort();
}
#endif

}  // namespace

void NurserySpace::MinorWorker::resetRun() {
    stack.clear();
    head = 0;
    priv.store(0, std::memory_order_relaxed);
    pops = 0;
    lab = minorwork::Lab{};
    lc = minorwork::LabCounters{};
    copies.reset();
    n_surv = b_surv = n_prom = n_ylos_prom = 0;
    claim_races = busy_waits = spine_splits = chunks = 0;
    ylos_reach_calls = ylos_scans = 0;
    busy_ns = 0;
    claims_won = 0;
    lb_seen.clear();
    lb_promoted.clear();
    ylos_young.clear();
#if ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED
    promoted_log.clear();
#endif
}

void NurserySpace::writeFiller(char* p, size_t bytes) {
    Header* h = reinterpret_cast<Header*>(p);
    std::memset(h, 0, sizeof(Header));
    h->tag = Tag_Free;
    h->size = static_cast<u32>(bytes);
}

// ---------------------------------------------------------------------------
// Grey entries
// ---------------------------------------------------------------------------

void NurserySpace::pushGreyP(MinorWorker& w, uint64_t e) {
    w.stack.push_back(e);
    const size_t n = w.stack.size() - w.head;
    w.priv.store(n, std::memory_order_relaxed);
    if ((n & 31) == 0) publishHalfP(w);
}

// The owner takes from `head` in FIFO order and from the back otherwise, so the half to give away is at the other end.
void NurserySpace::publishHalfP(MinorWorker& w) {
    const size_t n = w.stack.size() - w.head;
    if (n < 64 || !w.deque.emptyApprox()) return;
    const size_t half = n / 2;
    if (fifo_order_) {
        const size_t from = w.stack.size() - half;
        for (size_t i = from; i < w.stack.size(); ++i) w.deque.push(w.stack[i]);
        w.stack.resize(from);
    } else {
        for (size_t i = 0; i < half; ++i) w.deque.push(w.stack[w.head + i]);
        w.stack.erase(w.stack.begin() + static_cast<std::ptrdiff_t>(w.head),
                      w.stack.begin() + static_cast<std::ptrdiff_t>(w.head + half));
    }
    w.priv.store(w.stack.size() - w.head, std::memory_order_relaxed);
}

void NurserySpace::publishAllP(MinorWorker& w) {
    if (w.stack.size() == w.head) return;
    for (size_t i = w.head; i < w.stack.size(); ++i) w.deque.push(w.stack[i]);
    w.stack.clear();
    w.head = 0;
    w.priv.store(0, std::memory_order_relaxed);
}

// TLA-REGION(NP.MinorEnv) begin
/// The environment that `markwork::runMarkerLoop` drives in a parallel minor. Participant `i` is `minor_workers_[i]`.
///
/// It refers to the nursery, which must outlive it, and holds no state of its own, so each thread makes one for itself.
struct NurserySpace::MinorEnv {
    /// Selects the parallel form of the loop, with stealing and the termination protocol. A run with one worker uses
    /// it too, and then has no one to steal from.
    static constexpr bool kParallel = true;
    NurserySpace& ns;
    /// Returns the counters of worker `i`, which last as long as the nursery.
    mk::MarkerCounters& counters(unsigned i) { return ns.minor_workers_[i]->ctr; }
    /// Returns an entry from worker `i`'s private stack, or from its deque if the stack is empty, or `kEmpty` if both
    /// are. Worker `i`'s thread only. `fifo_order_` sets the order of the stack but not of the deque.
    ///
    /// Every 64th entry taken from the stack is followed by `publishHalfP`. In FIFO order the consumed front of the
    /// stack is erased only once nothing follows it, or it is at least 4096 entries and half the stack, so that few
    /// takes move entries.
    uint64_t takeOwn(unsigned i) {
        MinorWorker& w = *ns.minor_workers_[i];
        if (w.stack.size() != w.head) {
            uint64_t e;
            if (ns.fifo_order_) {
                e = w.stack[w.head++];
                if (w.head == w.stack.size()) {
                    w.stack.clear();
                    w.head = 0;
                } else if (w.head >= 4096 && w.head * 2 >= w.stack.size()) {
                    w.stack.erase(w.stack.begin(), w.stack.begin() + static_cast<std::ptrdiff_t>(w.head));
                    w.head = 0;
                }
            } else {
                e = w.stack.back();
                w.stack.pop_back();
            }
            w.priv.store(w.stack.size() - w.head, std::memory_order_relaxed);
            if ((++w.pops & 63) == 0) ns.publishHalfP(w);
            return e;
        }
        return w.deque.take();
    }
    /// Returns an entry stolen from worker `v`'s deque, `kEmpty` if that looked empty, or `kAbort` if another thread
    /// won the race for the entry.
    uint64_t stealFrom(unsigned v) { return ns.minor_workers_[v]->deque.steal(); }
    /// Returns whether any worker's deque looks non-empty.
    ///
    /// Private entries are not counted. No other worker can take them, so waking for them would only lead to failed
    /// steals, for as long as one worker follows a long chain. The run cannot end while there are any, because a worker
    /// moves all of its own to its deque before it goes idle.
    bool anyWork() {
        for (unsigned i = 0; i < ns.par_n_; ++i) {
            if (!ns.minor_workers_[i]->deque.emptyApprox()) return true;
        }
        return false;
    }
    /// Prefetches the from-space objects that the object of entry `e` refers to, if `prefetch_children_` is set and
    /// the object is a list cell, a pair or a custom value, of which only the first four fields are considered. Does
    /// nothing for a chunk entry.
    ///
    /// The object itself was copied or reached earlier in this minor, so the objects it refers to are the likelier
    /// cache misses of its scan.
    void prefetch(uint64_t e) {
        if (!ns.prefetch_children_ || mk::isChunk(e)) return;
        void* obj = mk::entryAddr(e);
        const Header* h = getHeader(obj);
        auto pf = [&](const HPointer& hp) {
            if (hp.ptr_ind != 0 || hp.ptr == 0) return;
            void* c = Allocator::fromPointerRaw(hp);
            if (ns.isInFromSpace(c)) __builtin_prefetch(c, 1, 3);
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
    /// Scans `e` for worker `self`.
    void scan(unsigned self, uint64_t e) { ns.scanEntryP(*ns.minor_workers_[self], e); }
    /// Moves worker `self`'s private entries to its deque.
    void publishAll(unsigned self) { ns.publishAllP(*ns.minor_workers_[self]); }
};
// TLA-REGION(NP.MinorEnv) end

namespace {
/// What `minorWorkerEntry` receives through the gang: the nursery and the run's slice control. Neither is owned or
/// may be null, and both must outlive the gang's run.
struct MinorRunArgs {
    NurserySpace* ns;
    mk::SliceControl* ctl;
};
}  // namespace

void NurserySpace::minorWorkerEntry(void* ctx, unsigned member) {
    MinorRunArgs* a = static_cast<MinorRunArgs*>(ctx);
    MinorEnv env{*a->ns};
    mk::runMarkerLoop(env, member, *a->ctl);
}

// ---------------------------------------------------------------------------
// Claim, copy, publish
// ---------------------------------------------------------------------------

uint64_t NurserySpace::waitPublishedP(MinorWorker& w, void* obj) {
    ++w.busy_waits;
    return mw::waitPublished(obj, [&](unsigned round) { mk::backoff(round, w.ctr); });
}

// TLA-REGION(NP.copyClaimed) begin
void* NurserySpace::copyClaimed(MinorWorker& w, void* obj, uint64_t hw, bool parent_old) {
    Header hd = headerOf(hw);
#if ECO_HEAP_VALIDATE
    if (hd.tag > Tag_Forward) pmFail("parallel minor: invalid tag in a claimed object", obj, nullptr, hd.tag);
#endif
    const size_t size = getObjectSizeFromHeader(&hd);   // not getObjectSize(obj): its header now reads BUSY
    void* dst;
    const bool promote = shouldPromote(&hd);
    if (promote) {
        dst = par_oldgen_->allocatePromotion(par_ctx_->w[w.index], size, /*per_alloc_sweep=*/false);
        if (dst == nullptr) {
            std::fprintf(stderr, "[gc] FATAL: old-gen allocation failed during a parallel "
                         "promotion (%zu bytes)\n", size);
            std::fflush(stderr);
            std::abort();
        }
        hd.age = 0;
        hd.color = static_cast<u32>(Color::White);
        ++w.n_prom;
#if ENABLE_GC_STATS
        w.copies.promotion(static_cast<Tag>(hd.tag), size, hd.size);
        ctorCensusPromoted(hd);
#endif
#if ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED
        w.promoted_log.push_back(dst);
#endif
    } else {
#if ECO_HEAP_VALIDATE
        // A promoted parent would now hold a reference to a young object, and no later minor would find that
        // reference to update it.
        if (parent_old) {
            pmFail(hd.builder ? "PM5: builder reached as child of a promoted parent (HEAP_BUILDER_003)"
                              : "PM5: child of a promoted object has age < promotion_age",
                   obj, nullptr, hd.tag, hd.age);
        }
#else
        (void)parent_old;
#endif
        dst = mw::labAllocate(tospace_, w.lab, w.lc, size, &NurserySpace::writeFiller);
        if (!hd.builder) hd.age++;
        hd.color = static_cast<u32>(Color::White);
        ++w.n_surv;
        w.b_surv += size;
#if ENABLE_GC_STATS
        w.copies.survival(static_cast<Tag>(hd.tag), size, hd.size);
#endif
    }
    if (hd.tag == Tag_LargeStringHeader || hd.tag == Tag_LargeByteHeader) {
        // `minorGCParallel` reports the body to the old generation once the workers have stopped, because
        // `promoteLargeHeader` and `markLargeBodySeen` take no lock. Both kinds of header have `body` at the same
        // offset.
        const HPointer body = static_cast<LargeStringHeader*>(obj)->body;
        (promote ? w.lb_promoted : w.lb_seen).push_back(body);
    }
    // The header is written from `hd`, because the one in `obj` reads BUSY.
    std::memcpy(static_cast<char*>(dst) + sizeof(Header), static_cast<char*>(obj) + sizeof(Header),
                size - sizeof(Header));
    const uint64_t nw = wordOf(hd);
    std::memcpy(dst, &nw, sizeof(nw));
    if (__builtin_expect(test_minor_double_copy_every_ != 0, 0) && !promote &&
        (++w.claims_won % test_minor_double_copy_every_) == 0) {
        // A deliberate fault for tests: a second copy, not counted, which the check at the end of the minor must find
        // in a validate build.
        void* d2 = mw::labAllocate(tospace_, w.lab, w.lc, size, &NurserySpace::writeFiller);
        std::memcpy(d2, dst, size);
    }
    mw::publish(obj, dst, mw::colorOf(hw));
    return dst;
}
// TLA-REGION(NP.copyClaimed) end

// TLA-REGION(NP.evacuateP) begin
void NurserySpace::evacuateP(MinorWorker& w, HPointer& slot, bool parent_old) {
#if ECO_HEAP_VALIDATE
    {
        uint64_t raw;
        std::memcpy(&raw, &slot, sizeof(raw));
        if (raw == 0xD8D8D8D8D8D8D8D8ull) pmFail("POISON READ AS A BOXED SLOT (parallel minor)", &slot);
    }
#endif
    if (slot.ptr_ind != 0 || slot.ptr == 0) return;
    void* obj = Allocator::fromPointerRaw(slot);
    if (obj == nullptr) return;
    char* p = static_cast<char*>(obj);
    if (p < heap_base_ || p >= heap_base_ + heap_reserved_) return;   // not in the heap, such as permanent space
    if (__builtin_expect(!isInFromSpace(obj), 1)) {
        if (__builtin_expect(par_oldgen_->mayBeYoungLarge(obj), 0)) reachYoungLargeP(w, obj, parent_old);
        return;
    }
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
    void* dst = copyClaimed(w, obj, hw, parent_old);
    slot = retarget(slot, dst);
    if (tagHasChildren(headerOf(hw).tag)) pushGreyP(w, mk::objEntry(dst, 0));
}
// TLA-REGION(NP.evacuateP) end

void NurserySpace::evacuateRawP(MinorWorker& w, uint64_t& raw) {
    if (isConstantBits(raw)) return;
    // The word may carry a constructor index above its address. The range test needs the address alone, and `evacuateP`
    // keeps the index.
    void* obj = hpToAddr(hpFromBits(raw));
    if (obj == nullptr) return;
    char* p = static_cast<char*>(obj);
    if (p < heap_base_ || p >= heap_base_ + heap_reserved_) return;
    HPointer hp = hpFromBits(raw);
    evacuateP(w, hp, /*parent_old=*/false);
    raw = hpBits(hp);
}

// TLA-REGION(NP.reachYoungLargeP) begin
void NurserySpace::reachYoungLargeP(MinorWorker& w, void* obj, bool parent_old) {
    bool promoted = false;
    {
        std::lock_guard<std::mutex> g(ylos_mu_);
        OldGenSpace::LargeBodyMeta* m = par_oldgen_->youngLargeMeta(obj);
        if (m == nullptr) return;   // an old object, perhaps one promoted by this minor
        ++w.ylos_reach_calls;
        if (m->color == minor_color_) return;   // already reached this minor
        m->color = minor_color_;
        Header hv = loadHeaderRelaxed(obj);
        if (!hv.builder && hv.age >= promotion_age_) {
            par_oldgen_->promoteYoungLarge(obj);   // `m` is now an old object's entry
            promoted = true;
        } else {
#if ECO_HEAP_VALIDATE
            if (parent_old) pmFail("PM5: young large object reached from a promoted parent", obj);
#else
            (void)parent_old;
#endif
            if (!hv.builder) { ++hv.age; storeHeaderRelaxed(obj, hv); }
            w.ylos_young.push_back(obj);
        }
    }
    if (promoted) {
        ++w.n_ylos_prom;
#if ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED
        w.promoted_log.push_back(obj);
#endif
        pushGreyP(w, mk::objEntry(obj, 0));   // scanned as a promoted parent
    } else {
        pushGreyP(w, mk::objEntry(obj, 1));   // scanned in place as a young parent
    }
}
// TLA-REGION(NP.reachYoungLargeP) end

// ---------------------------------------------------------------------------
// Scanning an entry
// ---------------------------------------------------------------------------

// TLA-REGION(NP.spineRunP) begin
void NurserySpace::spineRunP(MinorWorker& w, Cons* prev) {
    Cons* first = nullptr;
    size_t k = 0;
    bool truncated = false, needs_heads = false;
    for (;;) {
        const HPointer t = prev->tail;
        if (t.ptr_ind != 0 || t.ptr == 0) break;
        void* obj = Allocator::fromPointerRaw(t);
        if (obj == nullptr) break;
        const bool prev_old = !contains(prev);
        if (!isInFromSpace(obj)) { evacuateP(w, prev->tail, prev_old); break; }
        uint64_t hw = mw::loadHeader(obj);
        if (mw::isForwardWord(hw)) {
            if (hw == mw::kBusy) hw = waitPublishedP(w, obj);
            prev->tail = retarget(t, mw::fwdAddr(hw));
            break;
        }
        if (headerOf(hw).tag != Tag_Cons) { evacuateP(w, prev->tail, prev_old); break; }
        if (k == MINOR_SPINE_RUN) {
            // The scan of the last copy continues the spine. Any worker may do it, once the entry is shared.
            pushGreyP(w, mk::objEntry(prev, 0));
            ++w.spine_splits;
            truncated = true;
            break;
        }
        if (!mw::claim(obj, hw)) { ++w.claim_races; continue; }
        Cons* cc = static_cast<Cons*>(copyClaimed(w, obj, hw, prev_old));
        if (Elm::tupleFieldKind(cc->header.unboxed, 0) == 0 && cc->head.p.ptr_ind == 0)
            needs_heads = true;
        prev->tail = retarget(t, cc);
        if (k == 0) first = cc;
        prev = cc;
        ++k;
    }
    if (needs_heads && k > 0) {
        // The cells copied above are found again by counting along their tails, because nothing about a cell shows who
        // copied it, and the one after the last may be another worker's copy. The last cell of a truncated run is left
        // out: the scan of its entry evacuates its head.
        const size_t m = truncated ? k - 1 : k;
        Cons* c = first;
        for (size_t i = 0; i < m; ++i) {
            if (Elm::tupleFieldKind(c->header.unboxed, 0) == 0) evacuateP(w, c->head.p, !contains(c));
            if (i + 1 < m) c = static_cast<Cons*>(Allocator::fromPointerRaw(c->tail));   // the last tail may be Nil
        }
    }
}
// TLA-REGION(NP.spineRunP) end

// TLA-REGION(NP.scanEntryP) begin
void NurserySpace::scanEntryP(MinorWorker& w, uint64_t e) {
    void* obj = mk::entryAddr(e);
    Header* hdr = getHeader(obj);
#if ECO_HEAP_VALIDATE
    g_scan_parent = obj;
    g_scan_tag = hdr->tag;
    g_scan_size = hdr->size;
#endif
    if (mk::isChunk(e)) {
        // Chunk k >= 1 of an array or list backing of boxed elements. The entry holds the chunk number and does not
        // say whether a large object is still young, so one in the young large objects' bounding box is taken to be.
        // A wrong guess matters only in validate builds, where `evacuateP` then does not abort at a child too young
        // for a promoted parent.
        const bool parent_old = !contains(obj) && !par_oldgen_->mayBeYoungLarge(obj);
        const uint64_t k = mk::entryField(e);
        if (hdr->tag == Tag_Array) {
            ElmArray* arr = static_cast<ElmArray*>(obj);
            const uint64_t lo = k * MINOR_CHUNK_ELEMS;
            const uint64_t hi = std::min<uint64_t>(arr->length, lo + MINOR_CHUNK_ELEMS);
            for (uint64_t i = lo; i < hi; ++i) evacuateP(w, arr->elements[i].p, parent_old);
        } else {
            ListBacking* lb = static_cast<ListBacking*>(obj);
            const uint64_t lo = lb->hd + k * MINOR_CHUNK_ELEMS;
            const uint64_t hi = std::min<uint64_t>(hdr->size, lo + MINOR_CHUNK_ELEMS);
            for (uint64_t i = lo; i < hi; ++i) evacuateP(w, lb->elems[i].p, parent_old);
        }
        return;
    }
    const bool parent_old = !contains(obj) && mk::entryField(e) == 0;
    if (mk::entryField(e) == 1) ++w.ylos_scans;
    auto unbox = [&](Unboxable& v, bool boxed) { if (boxed) evacuateP(w, v.p, parent_old); };
    switch (hdr->tag) {
        case Tag_Tuple2: {
            Tuple2* t = static_cast<Tuple2*>(obj);
            unbox(t->a, Elm::tupleFieldKind(hdr->unboxed, 0) == 0);
            unbox(t->b, Elm::tupleFieldKind(hdr->unboxed, 1) == 0);
            break;
        }
        case Tag_Tuple3: {
            Tuple3* t = static_cast<Tuple3*>(obj);
            unbox(t->a, Elm::tupleFieldKind(hdr->unboxed, 0) == 0);
            unbox(t->b, Elm::tupleFieldKind(hdr->unboxed, 1) == 0);
            unbox(t->c, Elm::tupleFieldKind(hdr->unboxed, 2) == 0);
            break;
        }
        case Tag_Custom: {
            Custom* c = static_cast<Custom*>(obj);   // the kinds of the first slots are all in `unboxed`
            const u32 n = hdr->size, h = n < Elm::CUSTOM_HDR_SLOTS ? n : Elm::CUSTOM_HDR_SLOTS;
            for (u32 i = 0; i < h; i++) unbox(c->values[i], Elm::kindInWord(c->unboxed, i) == 0);
            for (u32 i = h; i < n; i++) unbox(c->values[i], Elm::customSlotKind(c, i) == 0);
            break;
        }
        case Tag_Record: {
            Record* r = static_cast<Record*>(obj);
            const u32 n = hdr->size, h = n < Elm::RECORD_HDR_SLOTS ? n : Elm::RECORD_HDR_SLOTS;
            for (u32 i = 0; i < h; i++) unbox(r->values[i], Elm::kindInWord(r->unboxed, i) == 0);
            for (u32 i = h; i < n; i++) unbox(r->values[i], Elm::recordSlotKind(r, i) == 0);
            break;
        }
        case Tag_DynRecord: {
            DynRecord* dr = static_cast<DynRecord*>(obj);
            evacuateP(w, dr->fieldgroup, parent_old);
            for (u32 i = 0; i < hdr->size; i++) evacuateP(w, dr->values[i], parent_old);
            break;
        }
        case Tag_Closure: {
            Closure* cl = static_cast<Closure*>(obj);   // only the first `n_values` slots hold arguments
            for (u32 i = 0; i < cl->n_values; i++) unbox(cl->values[i], Elm::closureSlotKind(cl, i) == 0);
            break;
        }
        case Tag_Cons: {
            Cons* c = static_cast<Cons*>(obj);
            unbox(c->head, Elm::tupleFieldKind(hdr->unboxed, 0) == 0);
            if (use_hybrid_dfs_) spineRunP(w, c);
            else evacuateP(w, c->tail, parent_old);
            break;
        }
        case Tag_ConsChunk: {
            ConsChunk* cv = static_cast<ConsChunk*>(obj);
            evacuateP(w, cv->backing, parent_old);
            evacuateP(w, cv->next, parent_old);
            break;
        }
        case Tag_ListBacking: {
            if ((hdr->unboxed & 0x3) != 0) break;
            ListBacking* lb = static_cast<ListBacking*>(obj);
            u32 hi = hdr->size;
            // The slots before `hd` are not in use. Chunk 0 is scanned here, and any others become entries.
            if (hdr->size - lb->hd > MINOR_CHUNK_ELEMS) {
                for (uint64_t k = 1; lb->hd + k * MINOR_CHUNK_ELEMS < hdr->size; ++k) {
                    pushGreyP(w, mk::chunkEntry(obj, static_cast<uint32_t>(k)));
                    ++w.chunks;
                }
                hi = lb->hd + MINOR_CHUNK_ELEMS;
            }
            for (u32 i = lb->hd; i < hi; i++) evacuateP(w, lb->elems[i].p, parent_old);
            break;
        }
        case Tag_Task: {
            Task* t = static_cast<Task*>(obj);
            if ((t->header.unboxed & 0x3) == 0) evacuateP(w, t->value.p, parent_old);
            evacuateP(w, t->callback, parent_old);
            evacuateP(w, t->kill, parent_old);
            evacuateP(w, t->task, parent_old);
            break;
        }
        case Tag_Process: {
            Process* pr = static_cast<Process*>(obj);
            evacuateP(w, pr->root, parent_old);
            evacuateP(w, pr->stack, parent_old);
            evacuateP(w, pr->mailbox, parent_old);
            break;
        }
        case Tag_Array: {
            ElmArray* arr = static_cast<ElmArray*>(obj);
            if ((arr->header.unboxed & 0x3) != 0) break;   // raw elements
            u32 hi = arr->length;
            if (arr->length > MINOR_CHUNK_ELEMS) {
                for (uint64_t k = 1; k * MINOR_CHUNK_ELEMS < arr->length; ++k) {
                    pushGreyP(w, mk::chunkEntry(obj, static_cast<uint32_t>(k)));
                    ++w.chunks;
                }
                hi = MINOR_CHUNK_ELEMS;
            }
            for (u32 i = 0; i < hi; i++) evacuateP(w, arr->elements[i].p, parent_old);
            break;
        }
        case Tag_StringSlice:
            evacuateP(w, static_cast<ElmStringSlice*>(obj)->base, parent_old);
            break;
        case Tag_StringUtf8View:
            evacuateP(w, static_cast<ElmStringUtf8View*>(obj)->base, parent_old);
            break;
        case Tag_ByteBufferSlice:
            evacuateP(w, static_cast<ElmByteBufferSlice*>(obj)->base, parent_old);
            break;
        case Tag_Hashed: {
            // A value of another kind is a raw Int, Float or Char.
            ElmHashed* hd = static_cast<ElmHashed*>(obj);
            if (hashedValueKind(hd) == 0) evacuateP(w, hd->value.p, parent_old);
            break;
        }
        case Tag_StringRope: {
            ElmStringRope* r = static_cast<ElmStringRope*>(obj);
            evacuateP(w, r->left, parent_old);
            evacuateP(w, r->right, parent_old);
            break;
        }
        case Tag_LargeStringHeader:
        case Tag_LargeByteHeader:
            // Not expected: `evacuateP` makes no entry for the copy of such a header, whose one reference is to its
            // body, and `copyClaimed` has recorded that.
            break;
        default:
            break;
    }
}
// TLA-REGION(NP.scanEntryP) end

// ---------------------------------------------------------------------------
// The per-minor choice and the parallel minor
// ---------------------------------------------------------------------------

unsigned NurserySpace::chooseMinorWorkers(OldGenSpace& oldgen) {
    const bool force = test_force_parallel_engine_ && oldgen.config_->old_gen_bitmap_alloc;
    const unsigned n = oldgen.minorThreads();
    if (n <= 1 && !force) return 0;
    const size_t s = objectBytesAllocated();
    if (!force && s < config_->minor_parallel_min_bytes) {
#if ENABLE_GC_STATS
        stats.pmin.serial_small++;
#endif
        return 0;
    }
    // The most to-space the copies can need. Survivors take at most `s` bytes. A LAB is retired only with at most
    // lab/64 bytes left, so at most s / (lab - lab/64) full-sized LABs are retired, plus one for each worker, which
    // allows for a last LAB cut short by the end of to-space. Each wastes at most lab/64. Each worker also leaves one
    // LAB open at the end. If all that fits, to-space cannot overflow, unless a test has asked for second copies.
    const size_t lab = config_->minor_lab_bytes;
    const size_t rmax = lab / 64;
    const size_t waste = (s / (lab - rmax) + n) * rmax + static_cast<size_t>(n) * lab;
    if (s + waste > slice_.capacity) {
#if ENABLE_GC_STATS
        stats.pmin.serial_space++;
#endif
        return 0;
    }
    return n;
}

// TLA-REGION(NP.minorGCParallel) begin
void NurserySpace::minorGCParallel(OldGenSpace& oldgen, const StackMapRoots& stackmap_roots,
                                   MinorGCRecord* rec, unsigned n) {
#if ENABLE_GC_PHASE_TIMERS
    const bool T = rec != nullptr;
    uint64_t tp = T ? GCStats::nowSinceProcessStartNs() : 0;
    auto lap = [&]() -> uint64_t {
        const uint64_t now = GCStats::nowSinceProcessStartNs();
        const uint64_t d = now - tp;
        tp = now;
        return d;
    };
#else
    (void)rec;
#endif
    par_oldgen_ = &oldgen;
    par_n_ = n;
    prefetch_children_ = config_->minor_prefetch_children;
    for (unsigned i = 0; i < n; ++i) {
        if (!minor_workers_[i]) minor_workers_[i] = std::make_unique<MinorWorker>();
        minor_workers_[i]->resetRun();
        minor_workers_[i]->index = i;
    }

    fifo_order_ = config_->minor_fifo_order;
    // The serial copier sweeps in small slices as it allocates room for promotions. Here a single slice is swept
    // before the copying starts. Its budget is that of one small slice times the number of objects the last minor
    // promoted.
    if (oldgen.gc_phase_ == GCPhase::Sweeping) {
        const size_t d = oldgen.config_->minor_sweep_divisor;
        const size_t per = (d == 0) ? 0 : oldgen.config_->sweep_work_budget / d;
        const size_t budget = per * last_minor_promoted_;
#if ENABLE_GC_STATS
        const uint64_t ts = GCStats::nowSinceProcessStartNs();
#endif
        if (budget > 0) oldgen.lazySweep(NUM_SIZE_CLASSES, budget);
#if ENABLE_GC_STATS
        stats.pmin.sweep_ns_sum += GCStats::nowSinceProcessStartNs() - ts;
#endif
    }
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->par_sweep_ns = lap();
#endif

    tospace_.reset(toBase(), toBase() + slice_.capacity, config_->minor_lab_bytes);
    OldGenSpace::PromoCtx& ctx = oldgen.promoCtx();
    oldgen.beginParallelPromotion(ctx, n);
    par_ctx_ = &ctx;

    // The roots, on this thread alone, in the serial copier's order.
    MinorWorker& w0 = *minor_workers_[0];
    for (HPointer* root : root_set.getRoots()) evacuateP(w0, *root, false);
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->roots_longlived_jit_ns += lap();
#endif
    for (HPointer* root : stackmap_roots.get()) evacuateP(w0, *root, false);
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->roots_stackmap_ns = lap();
#endif
    for (uint64_t* root : root_set.getJitRoots()) evacuateRawP(w0, *root);
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->roots_longlived_jit_ns += lap();
#endif
    for (const auto& range : root_set.getStackRootRanges()) {
        for (size_t i = 0; i < range.count; ++i) {
            if (stackRangeSlotIsRoot(range.hpointer_mask, i)) evacuateP(w0, range.base[i], false);
        }
    }
    for (HPointer* slot : root_set.getSingleRoots()) evacuateP(w0, *slot, false);
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->roots_ranges_ns = lap();
#endif
    {
        const auto& scanners = root_set.getExternalRootScanners();
        for (size_t i = 0; i < scanners.size(); ++i) {
#if ENABLE_GC_PHASE_TIMERS
            uint64_t slots = 0;
            const uint64_t ts = T ? GCStats::nowSinceProcessStartNs() : 0;
#endif
            scanners[i]([&](uint64_t& ref) {
#if ENABLE_GC_PHASE_TIMERS
                ++slots;
#endif
                HPointer& hp = reinterpret_cast<HPointer&>(ref);
                if (hp.ptr_ind != 0) return;
                evacuateP(w0, hp, false);
            });
#if ENABLE_GC_PHASE_TIMERS
            if (T) {
                const size_t k = i < static_cast<size_t>(GC_EXT_SCANNER_CAP)
                                     ? i : static_cast<size_t>(GC_EXT_SCANNER_CAP - 1);
                rec->ext_ns[k] += GCStats::nowSinceProcessStartNs() - ts;
                rec->ext_slots[k] += slots;
            }
#endif
        }
#if ENABLE_GC_PHASE_TIMERS
        if (T) {
            rec->ext_count = static_cast<int>(std::min(scanners.size(),
                                              static_cast<size_t>(GC_EXT_SCANNER_CAP)));
            rec->roots_external_ns = lap();
            rec->par_roots_ns = rec->roots_longlived_jit_ns + rec->roots_stackmap_ns +
                                rec->roots_ranges_ns + rec->roots_external_ns;
        }
#endif
    }

    // Deals worker 0's private entries round-robin; any it has already shared stay in its deque. This thread may push
    // to the other workers' deques because no other thread uses them until the run below starts. With more than one
    // worker, `GCMarkGang::run` posts the run under the gang's lock, and that makes the pushes visible to the gang's
    // threads.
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
    const uint64_t cpu0 = gang ? gang->stats().member_cpu_ns.load(std::memory_order_relaxed) : 0;
    if (n == 1) {
        MinorEnv env{*this};
        mk::runMarkerLoop(env, 0, ctl);
    } else {
        MinorRunArgs args{this, &ctl};
        gang->run(&NurserySpace::minorWorkerEntry, &args, n);
    }
#if ENABLE_GC_PHASE_TIMERS
    if (T) rec->par_drain_ns = lap();
#endif
    for (unsigned i = 0; i < n; ++i) {
        MinorWorker& w = *minor_workers_[i];
        if (w.stack.size() != w.head || !w.deque.emptyApprox()) {
            std::fprintf(stderr, "[gc] FATAL: parallel minor: work left in worker %u after "
                         "termination\n", i);
            std::fflush(stderr);
            std::abort();
        }
        w.deque.reset();   // frees outgrown buffers, as no other thread uses the deque now
    }

    uint64_t filler = 0;
    {
        minorwork::Lab labs[OldGenSpace::kMaxMinorWorkers];
        for (unsigned i = 0; i < n; ++i) labs[i] = minor_workers_[i]->lab;
        bool skip_once = test_minor_skip_filler_;
        filler = mw::closeLabs(tospace_, labs, n, [&](char* p, size_t bytes) {
            if (skip_once) { skip_once = false; return; }   // a deliberate fault for tests
            writeFiller(p, bytes);
        });
        for (unsigned i = 0; i < n; ++i) filler += minor_workers_[i]->lc.filler_bytes;
    }
    copy_ptr_ = tospace_.top.load(std::memory_order_relaxed);
    scan_ptr_ = copy_ptr_;
    filler_bytes_to_ = filler;

    uint64_t n_prom = 0, n_surv = 0, b_surv = 0;
    uint64_t min_units = UINT64_MAX, max_units = 0;
    young_large_scan_.clear();
    promoted_buf_.clear();
    for (unsigned i = 0; i < n; ++i) {
        MinorWorker& w = *minor_workers_[i];
        n_prom += w.n_prom + w.n_ylos_prom;
        n_surv += w.n_surv;
        b_surv += w.b_surv;
        min_units = std::min(min_units, w.ctr.units);
        max_units = std::max(max_units, w.ctr.units);
        young_large_scan_.insert(young_large_scan_.end(), w.ylos_young.begin(), w.ylos_young.end());
#if ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED
        promoted_buf_.insert(promoted_buf_.end(), w.promoted_log.begin(), w.promoted_log.end());
#endif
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
    last_minor_promoted_ = n_prom;
    // The large-body operations that the workers deferred, promotions first. Marking a body as seen does nothing if
    // it has been promoted.
    for (unsigned i = 0; i < n; ++i)
        for (const HPointer& b : minor_workers_[i]->lb_promoted) oldgen.promoteLargeHeader(b);
    for (unsigned i = 0; i < n; ++i)
        for (const HPointer& b : minor_workers_[i]->lb_seen) oldgen.markLargeBodySeen(b, minor_color_);
    uint64_t mutex_wait = 0, mutex_acq = 0;
    for (unsigned i = 0; i < n; ++i) {
        mutex_wait += ctx.w[i].mutex_wait_ns;
        mutex_acq += ctx.w[i].mutex_acquires;
    }
    oldgen.endParallelPromotion(ctx);
    par_ctx_ = nullptr;
#if ENABLE_GC_STATS
    {
        ParMinorStats& p = stats.pmin;
        p.minors_parallel++;
        p.workers_sum += n;
        p.filler_bytes_total += filler;
        if (filler > p.filler_bytes_max) p.filler_bytes_max = filler;
        p.promo_mutex_acquires += mutex_acq;
        p.promo_mutex_wait_ns += mutex_wait;
        p.imbalance_units_sum += (max_units - min_units);
        if (gang) p.member_cpu_ns += gang->stats().member_cpu_ns.load(std::memory_order_relaxed) - cpu0;
    }
#else
    (void)cpu0; (void)mutex_wait; (void)mutex_acq;
#endif

#if ECO_HEAP_VALIDATE
    // Walks the copies in to-space. The messages name three checks. PM1: the objects and bytes found are those the
    // workers counted, and as many promotions were logged as counted. PM2: no object found refers to from-space,
    // except that the references of a Process are not checked, because `visitHeapChildren` declines it. PM3: to-space
    // parses from object to object, and the filler bytes found are those counted.
    {
        uint64_t objs = 0, bytes = 0, fill = 0;
        for (char* p = toBase(); p < copy_ptr_;) {
            const Header* h = getHeader(p);
            if (h->tag > Tag_Forward) pmFail("PM3: to-space does not parse", p, nullptr, h->tag);
            const size_t sz = getObjectSize(p);
            if (sz == 0 || p + sz > copy_ptr_) pmFail("PM3: to-space object overruns the top", p, copy_ptr_, sz);
            if (h->tag == Tag_Free) {
                if (sz < 8 || sz % 8 != 0) pmFail("PM3: bad filler size", p, nullptr, sz);
                fill += sz;
            } else {
                ++objs;
                bytes += sz;
                validateCanonicalKinds(p, "parallel minor (to-space copy)");
                visitHeapChildren(p, [&](HPointer& hp) {
                    if (hp.ptr_ind != 0 || hp.ptr == 0) return;
                    void* c = Allocator::fromPointerRaw(hp);
                    if (c != nullptr && isInFromSpace(c))
                        pmFail("PM2: a to-space copy still points into from-space", p, c);
                });
            }
            p += sz;
        }
        if (fill != filler) pmFail("PM3: filler bytes found != filler_bytes_to_", toBase(), nullptr, fill, filler);
        if (objs != n_surv || bytes != b_surv)
            pmFail("PM1: to-space objects/bytes != copies counted (a lost or double copy)",
                   toBase(), copy_ptr_, objs, n_surv);
        uint64_t logged = promoted_buf_.size();
        if (logged != n_prom) pmFail("PM1: promoted log != promotions counted", nullptr, nullptr, logged, n_prom);
    }
#endif
#if ENABLE_GC_PHASE_TIMERS
    if (T) {
        rec->workers = n;
        rec->filler_bytes = filler;
        rec->mutex_wait_ns = mutex_wait;
        rec->imbalance_units = max_units - min_units;
        rec->par_close_ns = lap();
    }
#endif
#if ENABLE_GC_STATS
    stats.pmin.drain_ns_sum += 0;   // adds nothing: `minorGC` adds the time of this whole call
#endif
    par_oldgen_ = nullptr;
}
// TLA-REGION(NP.minorGCParallel) end

}  // namespace Elm
