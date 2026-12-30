#include "DirectStore.hpp"

#include "Allocator.hpp"
#include "RootedSlots.hpp"
#include "SnapshotSpace.hpp"

namespace Elm::dyn {

namespace {
/// The first of the calling thread's scanned stacks, the newest, or null if it has none. Not owned.
thread_local ScannedStack* t_scannedHead = nullptr;

/// Appends the `n` elements of `s` from `base` to `out`.
///
/// Its callers call `collectForTest` after this and not before, so that a forced collection finds the elements in
/// `out`, as one that starts inside the allocation does.
void copySlice(const ScannedStack& s, size_t base, size_t n, alloc::RootedElems& out) {
    for (size_t i = 0; i < n; ++i) out.push(s.get(base + i), s.kind(base + i));
}
}  // namespace

namespace {
/// The number that `setCollectForTest` was given last: how many calls of `collectForTest` make one major collection, or
/// 0 or less for no forced collections. It is not atomic, so it must not be set while another thread may read it.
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
    collectForTest();
    return HeapStore{}.list(r, 0, n);
}

HPointer DirectStore::array(const Stack& s, size_t base, size_t n, u8 kind) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();
    return HeapStore{}.array(r, 0, n, kind);
}

HPointer DirectStore::tuple(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();
    return HeapStore{}.tuple(r, 0, n);
}

HPointer DirectStore::record(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();
    return HeapStore{}.record(r, 0, n);
}

HPointer DirectStore::custom(u16 ctor, const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();
    return HeapStore{}.custom(ctor, r, 0, n);
}

HPointer DirectStore::dict(const Stack& kv, size_t n) {
    alloc::RootedElems r(kv.size());
    copySlice(kv, 0, kv.size(), r);
    collectForTest();
    return HeapStore{}.dict(r, n);
}

HPointer DirectStore::jsArray(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems r(n);
    copySlice(s, base, n, r);
    collectForTest();
    return HeapStore{}.jsArray(r, 0, n);
}

bool DirectStore::copyValue(tg::Slot s, uint64_t* out, std::string* error) {
    if (s.kind != 0 || hpFromBits(s.bits).ptr_ind != 0 ||
        !SnapshotSpace::instance().contains(hpToAddr(hpFromBits(s.bits)))) {
        *out = s.bits;
        return true;
    }
    // `materialize` copies a whole snapshot, and `s` may be only a part of one, so the part is first made into a
    // snapshot of its own.
    snapshot::Snapshot* part = snapshot::retain(s, error);
    if (part == nullptr) return false;
    const tg::Slot m = snapshot::materialize(*part);
    snapshot::unref(part);
    *out = m.bits;
    return true;
}

}  // namespace Elm::dyn
