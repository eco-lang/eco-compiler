// Snapshot space and the two copies between it and the heap (SnapshotSpace.hpp, HEAP_095).
//
// `retain` walks the value's graph once, children before parents, deciding everything before it allocates, then
// copies each object into snapshot memory in that order and points the copies at each other. `materialize` copies a
// snapshot into the heap in the same order: every child exists before its parent is made, so each new object points
// only at older ones and no write barrier is needed, and the copies made so far are held in one root record, so a
// collection between two allocations moves them safely.

#include "SnapshotSpace.hpp"

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "ExternalBody.hpp"
#include "HeapChildWalk.hpp"
#include "PlatformVirtualMemory.hpp"
#include "RootedSlots.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace Elm {

// ===================================================================================================
// The space
// ===================================================================================================

SnapshotSpace& SnapshotSpace::instance() {
    static SnapshotSpace s;
    return s;
}

bool SnapshotSpace::ensureReservedLocked() {
    if (base_.load(std::memory_order_relaxed) != nullptr) return true;
    // Below the HPointer address limit, so a snapshot address fits an HPointer word; not at a fixed address, so it
    // cannot overlap the heap's mapping, which keeps isInHeap false for it.
    void* p = platform::reserveAddressSpaceBelow(kReserve, HPOINTER_ADDRESS_LIMIT);
    if (p == nullptr) return false;
    base_.store(static_cast<char*>(p), std::memory_order_release);
    return true;
}

char* SnapshotSpace::takeRunLocked(size_t bytes) {
    char* base = base_.load(std::memory_order_relaxed);
    for (auto it = free_.begin(); it != free_.end(); ++it) {
        if (it->second < bytes) continue;
        const size_t off = it->first, len = it->second;
        free_.erase(it);
        if (len > bytes) free_.emplace(off + bytes, len - bytes);
        if (platform::commitAt(base + off, bytes) == nullptr) {
            giveRunLocked(base + off, bytes);
            return nullptr;
        }
        return base + off;
    }
    if (frontier_ + bytes > kReserve) return nullptr;
    char* p = base + frontier_;
    if (platform::commitAt(p, bytes) == nullptr) return nullptr;
    frontier_ += bytes;
    return p;
}

void SnapshotSpace::giveRunLocked(char* p, size_t bytes) {
    platform::decommit(p, bytes);
    size_t off = static_cast<size_t>(p - base_.load(std::memory_order_relaxed));
    size_t len = bytes;
    auto next = free_.lower_bound(off);
    if (next != free_.end() && off + len == next->first) {
        len += next->second;
        next = free_.erase(next);
    }
    if (next != free_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == off) {
            prev->second += len;
            return;
        }
    }
    free_.emplace(off, len);
}

snapshot::Chunk* SnapshotSpace::newChunk(size_t bytes) {
    bytes = (bytes + kGranule - 1) & ~(kGranule - 1);
    if (bytes == 0) bytes = kGranule;
    char* p;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureReservedLocked()) return nullptr;
        p = takeRunLocked(bytes);
    }
    if (p == nullptr) return nullptr;
    auto* c = new snapshot::Chunk();
    c->base = p;
    c->size = bytes;
    live_chunks_.fetch_add(1, std::memory_order_relaxed);
    committed_.fetch_add(bytes, std::memory_order_relaxed);
    return c;
}

void* SnapshotSpace::allocateSmall(size_t bytes, snapshot::Chunk** chunk) {
    bytes = (bytes + 7) & ~size_t(7);
    snapshot::Chunk* toRelease = nullptr;
    void* out = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ensureReservedLocked()) return nullptr;
        if (small_ == nullptr || small_->used + bytes > small_->size) {
            // The space lets go of the full chunk; the snapshots written into it keep it alive.
            toRelease = small_;
            small_ = nullptr;
            char* p = takeRunLocked(kGranule);
            if (p == nullptr) {
                if (toRelease && toRelease->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    giveRunLocked(toRelease->base, toRelease->size);
                    live_chunks_.fetch_sub(1, std::memory_order_relaxed);
                    committed_.fetch_sub(toRelease->size, std::memory_order_relaxed);
                    delete toRelease;
                }
                return nullptr;
            }
            small_ = new snapshot::Chunk();
            small_->base = p;
            small_->size = kGranule;
            live_chunks_.fetch_add(1, std::memory_order_relaxed);
            committed_.fetch_add(kGranule, std::memory_order_relaxed);
        }
        out = small_->base + small_->used;
        small_->used += bytes;
        small_->refs.fetch_add(1, std::memory_order_relaxed);
        *chunk = small_;
    }
    if (toRelease) release(toRelease);
    return out;
}

void SnapshotSpace::release(snapshot::Chunk* c) {
    if (c->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        giveRunLocked(c->base, c->size);
    }
    live_chunks_.fetch_sub(1, std::memory_order_relaxed);
    committed_.fetch_sub(c->size, std::memory_order_relaxed);
    delete c;
}

namespace snapshot {

void ref(Snapshot* s) { s->refs.fetch_add(1, std::memory_order_relaxed); }

void unref(Snapshot* s) {
    if (s == nullptr || s->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    SnapshotSpace& space = SnapshotSpace::instance();
    for (Chunk* c : s->chunks) space.release(c);
    for (ext::Buffer* b : s->externals) ext::unref(b);
    delete s;
}

void* ownBody(Snapshot* s, size_t bytes) {
    Chunk* c = SnapshotSpace::instance().newChunk(bytes);
    if (c == nullptr) return nullptr;
    s->chunks.push_back(c);
    s->ownBodies.emplace_back(c->base, c);
    return c->base;
}

ExternalBodyEntry* externalEntry(Snapshot* s, Writer& w, ext::Buffer* buf, const void* data) {
    auto* e = static_cast<ExternalBodyEntry*>(w.allocate(sizeof(ExternalBodyEntry)));
    if (e == nullptr) return nullptr;
    e->data = const_cast<void*>(data);
    e->buffer = buf;
    s->externals.push_back(buf);
    return e;
}

// ===================================================================================================
// Writing into a snapshot
// ===================================================================================================

void* Writer::fromRun(size_t bytes) {
    const size_t want = std::max(nextRun_, bytes);
    Chunk* c = SnapshotSpace::instance().newChunk(want);
    if (c == nullptr) return nullptr;
    s_->chunks.push_back(c);
    nextRun_ = std::min(nextRun_ * 2, size_t(4) << 20);
    cur_ = c->base + bytes;
    end_ = c->base + c->size;
    return c->base;
}

bool Writer::reserve(size_t total) {
    total = (total + 7) & ~size_t(7);
    if (total == 0) return true;
    SnapshotSpace& space = SnapshotSpace::instance();
    if (total < SnapshotSpace::kSmallLimit) {
        Chunk* c = nullptr;
        char* p = static_cast<char*>(space.allocateSmall(total, &c));
        if (p == nullptr) return false;
        s_->chunks.push_back(c);
        cur_ = p;
        end_ = p + total;
        return true;
    }
    Chunk* c = space.newChunk(total);
    if (c == nullptr) return false;
    s_->chunks.push_back(c);
    cur_ = c->base;
    end_ = c->base + c->size;
    return true;
}

void* Writer::allocate(size_t bytes) {
    bytes = (bytes + 7) & ~size_t(7);
    void* p;
    if (cur_ != nullptr && static_cast<size_t>(end_ - cur_) >= bytes) {
        p = cur_;
        cur_ += bytes;
    } else if (written_ + bytes < SnapshotSpace::kSmallLimit) {
        Chunk* c = nullptr;
        p = SnapshotSpace::instance().allocateSmall(bytes, &c);
        if (p == nullptr) return nullptr;
        if (!s_->chunks.empty() && s_->chunks.back() == c) {
            SnapshotSpace::instance().release(c);   // already held once
        } else {
            s_->chunks.push_back(c);
        }
    } else {
        p = fromRun(bytes);
        if (p == nullptr) return nullptr;
    }
    written_ += bytes;
    return p;
}

// ===================================================================================================
// Retain: heap (or snapshot) to snapshot
// ===================================================================================================

namespace {

// Returns whether `t` is the header of a large String or Bytes, whose body is payload and never a child.
inline bool isLargeHeader(u32 t) { return t == Tag_LargeStringHeader || t == Tag_LargeByteHeader; }

// Returns the size in bytes, rounded up to 8, of the body of the large header `o`.
size_t largeBodyBytes(void* o) {
    const Header* h = getHeader(o);
    const size_t n = h->tag == Tag_LargeStringHeader ? size_t(h->size) * sizeof(u16) : size_t(h->size);
    return (n + 7) & ~size_t(7);
}

const void* largeBodyOf(void* o) {
    return getHeader(o)->tag == Tag_LargeStringHeader ? largeBodyAddr(static_cast<LargeStringHeader*>(o))
                                                      : largeBodyAddr(static_cast<LargeByteHeader*>(o));
}

// The `body` word of the large header `o`.
HPointer& largeBodyWord(void* o) {
    return getHeader(o)->tag == Tag_LargeStringHeader ? static_cast<LargeStringHeader*>(o)->body
                                                      : static_cast<LargeByteHeader*>(o)->body;
}

// Returns whether the copy of the large header `o` gets its body in a chunk of its own.
bool ownChunkBody(void* o) {
    return !hasExternalBody(getHeader(o)) && largeBodyBytes(o) >= SnapshotSpace::kOwnChunkMin;
}

// The bytes the copy of the large header `o` takes for its body in the writer's run: an external entry, the body,
// or nothing (a body in a chunk of its own).
size_t inlineBodyBytes(void* o) {
    if (hasExternalBody(getHeader(o))) return sizeof(ExternalBodyEntry);
    return ownChunkBody(o) ? 0 : largeBodyBytes(o);
}

// Returns the object a source word addresses, or null when it is not a copyable object: an embedded constant,
// null, or an address outside both the heap and snapshot space (a permanent object, kept as it is).
void* sourceObject(HPointer hp) {
    if (hp.ptr_ind != 0 || hp.ptr == 0) return nullptr;
    void* addr = hpToAddr(hp);
    if (SnapshotSpace::instance().contains(addr)) return addr;
    if (!Allocator::instance().isInHeap(addr)) return nullptr;
    return Allocator::resolveFast(hp);
}

// Calls `visit(HPointer&)` on each child slot of `o`, skipping a large header's body. Returns false for an object
// the copy declines: a closure, a Task or a process (only a Dynamic's payload can hold one).
template <typename F>
bool visitChildren(void* o, F&& visit) {
    const u32 t = getHeader(o)->tag;
    if (isLargeHeader(t)) return true;
    if (t == Tag_Closure || t == Tag_Task) return false;
    return visitHeapChildren(o, visit);
}

}  // namespace

bool copyInto(Snapshot* s, Writer& w, tg::Slot root, std::unordered_map<void*, void*>& copyOf, bool reserveFirst,
              uint64_t* outBits, std::string* error) {
    *outBits = root.bits;
    if (root.kind != 0) return true;   // an unboxed Int, Float or Char: nothing to copy
    void* top = sourceObject(hpFromBits(root.bits));
    if (top == nullptr) return true;   // a constant or a permanent object
    if (auto it = copyOf.find(top); it != copyOf.end()) {
        *outBits = hpBits(retarget(hpFromBits(root.bits), it->second));
        return true;
    }

    // Phase 1: children-first order, deciding everything before allocating. States: 1 pushed, 2 expanded, 3 done.
    // An object copied by an earlier call (`copyOf`) counts as done.
    std::unordered_map<void*, uint8_t> state;
    std::vector<std::pair<void*, bool>> work;   // (object, expanded)
    std::vector<void*> order;
    size_t total = 0;
    work.emplace_back(top, false);
    state[top] = 1;
    while (!work.empty()) {
        auto [o, expanded] = work.back();
        uint8_t& st = state[o];
        if (st == 3) {
            work.pop_back();
            continue;
        }
        if (expanded) {
            work.pop_back();
            st = 3;
            order.push_back(o);
            total += getObjectSize(o);
            if (isLargeHeader(getHeader(o)->tag)) total += inlineBodyBytes(o);
            continue;
        }
        work.back().second = true;
        st = 2;
        bool ok = visitChildren(o, [&](HPointer& hp) {
            void* c = sourceObject(hp);
            if (c == nullptr || copyOf.count(c)) return;
            uint8_t& cs = state[c];
            if (cs == 3) return;
            // Not yet done: push it (again, if it waits lower on the stack), so it is finished before `o`.
            cs = 1;
            work.emplace_back(c, false);
        });
        if (!ok) {
            if (error) *error = "the value holds a function, a Task or a process, which cannot leave the program";
            return false;
        }
    }

    // Phase 2: copy in that order, and remember each copy.
    if (reserveFirst && !w.reserve(total)) {
        if (error) *error = "snapshot space is exhausted";
        return false;
    }
    std::vector<void*> fresh;
    fresh.reserve(order.size());
    for (void* o : order) {
        const size_t sz = getObjectSize(o);
        void* c = w.allocate(sz);
        if (c == nullptr) {
            if (error) *error = "snapshot space is exhausted";
            return false;
        }
        std::memcpy(c, o, sz);
        if (isLargeHeader(getHeader(o)->tag)) {
            void* body;
            if (hasExternalBody(getHeader(o))) {
                // HEAP_097: the copy shares the buffer, and holds a reference of its own on it.
                auto* src = static_cast<const ExternalBodyEntry*>(hpToAddr(largeBodyWord(o)));
                auto* buf = static_cast<ext::Buffer*>(src->buffer);
                body = externalEntry(s, w, buf, src->data);
                if (body != nullptr) ext::ref(buf);
            } else {
                const size_t bb = largeBodyBytes(o);
                body = ownChunkBody(o) ? ownBody(s, bb) : w.allocate(bb);
                if (body != nullptr) std::memcpy(body, largeBodyOf(o), bb);
            }
            if (body == nullptr) {
                if (error) *error = "snapshot space is exhausted";
                return false;
            }
            largeBodyWord(c) = hpFromBits(reinterpret_cast<u64>(body));
        }
        copyOf.emplace(o, c);
        fresh.push_back(c);
        appendObject(s, c);
        s->heapBytes += sz + (isLargeHeader(getHeader(o)->tag) ? inlineBodyBytes(o) : 0);
    }

    // Phase 3: point the new copies at each other (and at earlier ones), keeping each word's tag bits (HEAP_086).
    for (void* c : fresh) {
        visitChildren(c, [&](HPointer& hp) {
            void* src = sourceObject(hp);
            if (src == nullptr) return;
            auto it = copyOf.find(src);
            if (it != copyOf.end()) hp = retarget(hp, it->second);
        });
    }
    *outBits = hpBits(retarget(hpFromBits(root.bits), copyOf.at(top)));
    return true;
}

Snapshot* retain(tg::Slot root, std::string* error) {
    auto* s = new Snapshot();
    s->graph = tg::graph();
    s->root = root;
    Writer w(s);
    std::unordered_map<void*, void*> copyOf;
    uint64_t bits = 0;
    if (!copyInto(s, w, root, copyOf, /*reserveFirst=*/true, &bits, error)) {
        unref(s);
        return nullptr;
    }
    s->root.bits = bits;
    return s;
}

// ===================================================================================================
// Materialize: snapshot to heap
// ===================================================================================================

namespace {

void (*g_materializeHook)(void*) = nullptr;
void* g_materializeHookCtx = nullptr;

// The release of a snapshot chunk handed to the heap as an external body: the chunk's reference goes back.
void releaseChunk(void* chunk) { SnapshotSpace::instance().release(static_cast<Chunk*>(chunk)); }

// Finds the index of the snapshot object at `addr` in `s.objects`.
class IndexOf {
public:
    explicit IndexOf(const Snapshot& s) : s_(s) {
        if (!s.sorted) {
            map_.reserve(s.objects.size() * 2);
            for (uint32_t i = 0; i < s.objects.size(); ++i) map_.emplace(s.objects[i], i);
        }
    }
    uint32_t operator()(void* addr) const {
        if (s_.sorted) {
            auto it = std::lower_bound(s_.objects.begin(), s_.objects.end(), addr);
            return static_cast<uint32_t>(it - s_.objects.begin());
        }
        return map_.at(addr);
    }

private:
    const Snapshot& s_;
    std::unordered_map<void*, uint32_t> map_;
};

}  // namespace

void setMaterializeHookForTest(void (*fn)(void*), void* ctx) {
    g_materializeHook = fn;
    g_materializeHookCtx = ctx;
}

tg::Slot materialize(const Snapshot& s) {
    tg::Slot out = s.root;
    if (s.objects.empty() || s.root.kind != 0) return out;
    SnapshotSpace& space = SnapshotSpace::instance();
    Allocator& alloc = Allocator::instance();
    const IndexOf indexOf(s);
    alloc::RootedSlots made(s.objects.size());

    for (void* src : s.objects) {
        if (g_materializeHook) g_materializeHook(g_materializeHookCtx);
        const Header* sh = getHeader(src);
        const u32 tag = sh->tag;
        if (isLargeHeader(tag)) {
            const bool isString = tag == Tag_LargeStringHeader;
            // HEAP_097: an external body is shared, and a body in a chunk of its own is handed over as one, both by
            // reference; any other body is copied.
            ext::Buffer* buf = nullptr;
            const void* data = largeBodyOf(src);
            if (hasExternalBody(sh)) {
                buf = static_cast<ext::Buffer*>(static_cast<const ExternalBodyEntry*>(hpToAddr(largeBodyWord(src)))->buffer);
                ext::ref(buf);
            } else {
                for (const auto& [body, chunk] : s.ownBodies) {
                    if (body != data) continue;
                    chunk->refs.fetch_add(1, std::memory_order_relaxed);
                    buf = ext::make(data, largeBodyBytes(src), &releaseChunk, chunk, /*hostLent=*/false);
                    break;
                }
            }
            HPointer hp;
            if (buf != nullptr) {
                hp = alloc.allocExternalLarge(isString, buf, data, sh->size);
            } else if (isString) {
                hp = alloc.allocLargeString(static_cast<const u16*>(data), sh->size);
            } else {
                hp = alloc.allocLargeByteBuffer(static_cast<const u8*>(data), sh->size);
            }
            if (isString) {
                static_cast<LargeStringHeader*>(Allocator::resolveFast(hp))->hashSlot =
                    static_cast<LargeStringHeader*>(src)->hashSlot;
            }
            made.push(hp);
            continue;
        }
        const size_t sz = getObjectSize(src);
        void* p = alloc.allocateFast(sz);
        Header fresh{};
        if (p != nullptr) {
            // A nursery object, header not written: colour, pin, age and builder all 0.
        } else {
            p = alloc.allocate(sz, static_cast<Tag>(tag));   // may collect; `made` keeps the earlier copies
            fresh = *getHeader(p);
        }
        // The collector's bits from the fresh header, the object's own from the source; one 8-byte store.
        Header h = *sh;
        h.color = fresh.color;
        h.pin = fresh.pin;
        h.age = fresh.age;
        h.builder = 0;
        std::memcpy(static_cast<char*>(p) + sizeof(Header), static_cast<const char*>(src) + sizeof(Header),
                    sz - sizeof(Header));
        std::memcpy(p, &h, sizeof(Header));
        // Children: every child is already in `made`, current because nothing has allocated since `p`.
        visitHeapChildren(p, [&](HPointer& hp) {
            if (hp.ptr_ind != 0 || hp.ptr == 0) return;
            void* addr = hpToAddr(hp);
            if (!space.contains(addr)) return;
            hp = retarget(hp, Allocator::resolveFast(made[indexOf(addr)]));
        });
        made.push(alloc.wrap(p));
    }

    void* rootAddr = hpToAddr(hpFromBits(s.root.bits));
    if (hpFromBits(s.root.bits).ptr_ind == 0 && space.contains(rootAddr)) {
        out.bits = hpBits(retarget(hpFromBits(s.root.bits), Allocator::resolveFast(made[indexOf(rootAddr)])));
    }
#if ECO_HEAP_VALIDATE
    // HEAP_095: nothing in the heap points into snapshot space.
    for (size_t i = 0; i < made.size(); ++i) {
        void* o = Allocator::resolveFast(made[i]);
        visitHeapChildren(o, [&](HPointer& hp) {
            if (hp.ptr_ind == 0 && hp.ptr != 0 && space.contains(hpToAddr(hp)) &&
                getHeader(o)->tag != Tag_LargeStringHeader && getHeader(o)->tag != Tag_LargeByteHeader) {
                std::fprintf(stderr, "[heap-validate] materialize left a pointer into snapshot space (HEAP_095)\n");
                std::abort();
            }
        });
    }
#endif
    return out;
}

}  // namespace snapshot
}  // namespace Elm
