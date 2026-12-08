// The direct builder's store and its scanned stacks; see DirectStore.hpp.

#include "DirectStore.hpp"

#include "Allocator.hpp"
#include "RootedSlots.hpp"
#include "SnapshotSpace.hpp"

namespace Elm::dyn {

namespace {
// The calling thread's scanned stacks, newest first.
thread_local ScannedStack* t_scannedHead = nullptr;

// Copies `n` elements of `s` from `base` into `out`, a rooted sequence, so the heap store can allocate from them.
void copySlice(const ScannedStack& s, size_t base, size_t n, alloc::RootedElems& out) {
    for (size_t i = 0; i < n; ++i) out.push(s.get(base + i), s.kind(base + i));
}
}  // namespace

namespace {
// Plain: set and read on the eco thread only (direct builders run nowhere else).
int g_collectEvery = 0;
}  // namespace

void DirectStore::setCollectForTest(int every) { g_collectEvery = every; }

void DirectStore::collectForTest() {
    const int every = g_collectEvery;
    if (every <= 0) return;
    thread_local int calls = 0;
    Allocator::instance().minorGC();
    if (++calls % every == 0) Allocator::instance().majorGC();
}

ScannedStack::ScannedStack(size_t reserve) {
    vals_.reserve(reserve);
    kinds_.reserve(reserve);
    next_ = t_scannedHead;
    if (next_) next_->prev_ = this;
    t_scannedHead = this;
}

ScannedStack::~ScannedStack() {
    if (prev_) {
        prev_->next_ = next_;
    } else {
        t_scannedHead = next_;
    }
    if (next_) next_->prev_ = prev_;
}

void ScannedStack::forEachWord(const std::function<void(uint64_t&)>& f) {
    for (ScannedStack* s = t_scannedHead; s; s = s->next_) {
        for (size_t i = 0; i < s->vals_.size(); ++i) {
            if (s->kinds_[i] != 0) continue;
            // An embedded constant is no heap object.
            if (hpFromBits(s->vals_[i]).ptr_ind != 0) continue;
            f(s->vals_[i]);
        }
    }
}

HPointer DirectStore::list(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.list(r, 0, n);
}

HPointer DirectStore::array(const Stack& s, size_t base, size_t n, u8 kind) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.array(r, 0, n, kind);
}

HPointer DirectStore::tuple(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.tuple(r, 0, n);
}

HPointer DirectStore::record(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.record(r, 0, n);
}

HPointer DirectStore::custom(u16 ctor, const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.custom(ctor, r, 0, n);
}

HPointer DirectStore::dict(const Stack& kv, size_t n) {
    alloc::RootedElems r(kv.size());
    copySlice(kv, 0, kv.size(), r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.dict(r, n);
}

HPointer DirectStore::jsArray(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();   // with the slice rooted, as a collection inside the allocation would see it
    return HeapStore{}.jsArray(r, 0, n);
}

bool DirectStore::copyValue(tg::Slot s, uint64_t* out, std::string* error) {
    if (s.kind != 0 || hpFromBits(s.bits).ptr_ind != 0 ||
        !SnapshotSpace::instance().contains(hpToAddr(hpFromBits(s.bits)))) {
        *out = s.bits;
        return true;
    }
    // A part of an owned value: kept as a snapshot of its own, then copied into the heap.
    snapshot::Snapshot* part = snapshot::retain(s, error);
    if (part == nullptr) return false;
    const tg::Slot m = snapshot::materialize(*part);
    snapshot::unref(part);
    *out = m.bits;
    return true;
}

}  // namespace Elm::dyn
