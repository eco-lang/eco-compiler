// `eco_caf_promote` copies the objects in the heap range that a value reaches, and it can find out partway that it
// must give up: one of them may be an object that cannot be copied, or `allocate` may return null. The copy is made
// in two phases. Refusing an object in the first costs no permanent memory, and because the second writes only to the
// copies, giving up at any point leaves the original value as it was and no reachable object pointing at an
// unfinished copy.
//
// Phase 1 only reads. It walks the graph from the root with `visitHeapChildren` and lists each object in the heap range
// once. A child slot that holds null, an embedded constant or an address outside the heap is passed over. The value is
// refused if the walk meets a tag that `visitHeapChildren` declines, or the header of a large String or Bytes.
//
// Phase 2 writes only to the copies. Phase 2a copies each listed object into permanent space, byte for byte, and
// records which copy belongs to which original. The copies still point at the originals, so phase 2b walks each copy,
// passes over the same slots as phase 1, and points the rest at the copies of their targets. A target with no copy
// would mean that the two walks disagree, and the promotion is then given up.
//
// Permanent space takes no memory back, so the copies of a promotion given up in phase 2 stay allocated and are counted
// as abandoned.

#include "PermanentSpace.hpp"
#include "HeapChildWalk.hpp"

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "PlatformVirtualMemory.hpp"
#include "RootSet.hpp"

#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Elm {

/// The size in bytes of permanent space's address reservation, and so the most it can ever hold.
static constexpr std::size_t kPermanentReserve = 8ull << 30;
/// The number of bytes `allocate` commits at a time when the committed part of the reservation is too small.
static constexpr std::size_t kPermanentCommitStep = 16ull << 20;

PermanentSpace &PermanentSpace::instance() {
    static PermanentSpace s;
    return s;
}

bool PermanentSpace::ensureReservedLocked() {
    if (base_.load(std::memory_order_relaxed) != nullptr)
        return true;
    // An address below the limit fits an HPointer word. The heap's range is a reservation of its own, so the two do
    // not overlap, and `isInHeap` is false for every address in this one.
    void *p = Elm::platform::reserveAddressSpaceBelow(kPermanentReserve,
                                                      HPOINTER_ADDRESS_LIMIT);
    if (p == nullptr)
        return false;
    reserved_ = kPermanentReserve;
    base_.store(static_cast<char *>(p), std::memory_order_release);
    return true;
}

void *PermanentSpace::allocate(std::size_t bytes) {
    bytes = (bytes + 7) & ~static_cast<std::size_t>(7);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensureReservedLocked())
        return nullptr;
    std::size_t used = used_.load(std::memory_order_relaxed);
    if (used + bytes > reserved_)
        return nullptr;
    while (used + bytes > committed_) {
        std::size_t step = kPermanentCommitStep;
        if (committed_ + step > reserved_)
            step = reserved_ - committed_;
        if (step == 0 ||
            Elm::platform::commitAt(base_.load(std::memory_order_relaxed) +
                                        committed_,
                                    step) == nullptr)
            return nullptr;
        committed_ += step;
    }
    void *r = base_.load(std::memory_order_relaxed) + used;
    used_.store(used + bytes, std::memory_order_release);
    return r;
}

} // namespace Elm

extern "C" std::uint64_t eco_caf_promote(std::uint64_t bits,
                                         std::uint64_t *slot) {
    using namespace Elm;

    static const bool enabled = [] {
        const char *e = std::getenv("ECO_CAF_PERMANENT");
        return e == nullptr || e[0] != '0';
    }();

    Allocator &alloc = Allocator::instance();
    PermanentSpace &perm = PermanentSpace::instance();

    // Roots `slot`, for a value that is not promoted and may be on the heap.
    const auto rootSlot = [&] {
        alloc.getRootSet().addJitRoot(slot);
        perm.stats.slots_rooted++;
    };

    // Tested before `enabled`, so that an embedded constant is not rooted even when promotion is disabled.
    if (isConstantBits(bits)) {
        perm.stats.values_constant++;
        return bits;
    }

    if (!enabled) {
        rootSlot();
        return bits;
    }

    void *root = Allocator::resolveFast(hpFromBits(bits));
    if (!alloc.isInHeap(root)) {
        perm.stats.values_constant++;
        return bits;
    }

    // Phase 1: list the objects to copy, allocating no permanent memory.
    std::vector<void *> order;
    std::unordered_set<void *> visited;
    std::vector<void *> work;
    work.push_back(root);
    visited.insert(root);
    bool supported = true;
    while (!work.empty() && supported) {
        void *o = work.back();
        work.pop_back();
        order.push_back(o);
        // Refused before the walk, which would pass the body on as a child. A body has no `Header`, so it must not
        // be resolved or walked as an object.
        {
            const u32 t = static_cast<Header *>(o)->tag;
            if (t == Tag_LargeStringHeader || t == Tag_LargeByteHeader) {
                supported = false;
                break;
            }
        }
        supported = visitHeapChildren(o, [&](HPointer &hp) {
            if (hp.ptr_ind != 0 || hp.ptr == 0)
                return; // An embedded constant or null.
            void *c = Allocator::resolveFast(hp);
            if (!alloc.isInHeap(c))
                return;
            if (visited.insert(c).second)
                work.push_back(c);
        });
    }
    if (!supported) {
        perm.stats.values_declined++;
        rootSlot();
        return bits;
    }

    // Phase 2a: copy each object. `map` takes an original to its copy.
    std::unordered_map<void *, void *> map;
    map.reserve(order.size() * 2);
    std::size_t total = 0;
    for (void *o : order) {
        std::size_t sz = getObjectSize(o);
        void *c = perm.allocate(sz);
        if (c == nullptr) {
            perm.stats.values_declined++;
            perm.stats.bytes_abandoned += total;
            rootSlot();
            return bits;
        }
        std::memcpy(c, o, sz);
        map.emplace(o, c);
        total += sz;
    }

    // Phase 2b: point the copies at each other.
    bool fixed = true;
    for (void *o : order) {
        void *c = map[o];
        bool r = visitHeapChildren(c, [&](HPointer &hp) {
            if (!fixed || hp.ptr_ind != 0 || hp.ptr == 0)
                return; // An embedded constant or null, or an earlier slot's target had no copy.
            void *t = Allocator::resolveFast(hp);
            if (!alloc.isInHeap(t))
                return;
            auto it = map.find(t);
            if (it == map.end()) {
                fixed = false; // Phase 1 did not list this target.
                return;
            }
            hp = retarget(hp, it->second);   // Keeps the word's constructor index and view bit.
        });
        if (!r || !fixed) {
            fixed = false;
            break;
        }
    }
    if (!fixed) {
        perm.stats.values_declined++;
        perm.stats.bytes_abandoned += total;
        rootSlot();
        return bits;
    }

    perm.stats.values_promoted++;
    perm.stats.objects_copied += order.size();
    perm.stats.bytes_copied += total;
    return hpBits(retarget(hpFromBits(bits), map[root]));   // Keeps the root word's index and view bit.
}
