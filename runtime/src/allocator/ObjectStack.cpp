// See ObjectStack.hpp.
#include "ObjectStack.hpp"

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapChildWalk.hpp"
#include "PlatformVirtualMemory.hpp"
#include "RootSet.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" EcoObjectStack eco_object_stack = {nullptr, nullptr, nullptr};

namespace Elm {
namespace {

/// The size of the area. Pages are backed only once they are touched.
constexpr size_t kStackBytes = size_t{16} << 30;
/// Compiled code does not test for the end of the area: it runs into this much inaccessible memory. The pass places no
/// object of more than 4096 bytes.
constexpr size_t kGuardBytes = size_t{64} << 10;

/// The scan of the area at a collection.
///
/// A list on the stack may be long, and most of the area does not change from one collection to the next. So the area is
/// divided into chunks of whole objects, and a chunk that referred to nothing young when it was scanned is not scanned
/// again by a minor collection. The first object of a chunk gets a header word that no new object has. When the stack
/// has been popped below the start of a chunk and has grown over it again, that word is gone, because every word of a new
/// object is written.
struct StackScan {
    struct Chunk {
        char* start;
        uint64_t word;   ///< What the scan left at `start`.
        bool young;      ///< Whether the chunk may refer to a young object.
    };
    static constexpr size_t kChunkBytes = size_t{16} << 10;
    std::vector<Chunk> chunks;   ///< In address order. They cover the area from its base without gaps.

    static uint64_t wordAt(const char* p) {
        uint64_t w;
        std::memcpy(&w, p, sizeof w);
        return w;
    }

    /// Reports the child slots of the object at `p` to `evac`, and calls `f` on each afterwards. Returns the address
    /// after the object.
    template <typename F> static char* scanObject(char* p, const RootSet::EvacuateFn& evac, F&& f) {
        // The body of one of these is not an ordinary child. The pass puts neither on the stack.
        if (const u32 tag = getHeader(p)->tag; tag == Tag_LargeStringHeader || tag == Tag_LargeByteHeader) {
            std::fprintf(stderr, "object stack: a large object's header at %p\n", static_cast<void*>(p));
            std::abort();
        }
        visitHeapChildren(p, [&](HPointer& hp) {
            if (hp.ptr_ind != 0 || hp.ptr == 0) return;
            evac(reinterpret_cast<uint64_t&>(hp));
            f(hp);
        });
        return p + getObjectSize(p);
    }

    /// Scans the chunk that starts at `p` and moves `p` to its end, which is `end` or where the chunk has its size.
    static Chunk scanChunk(char*& p, char* end, const RootSet::EvacuateFn& evac) {
        Allocator& allocator = Allocator::instance();
        char* const start = p;
        bool young = false;
        while (p < end && static_cast<size_t>(p - start) < kChunkBytes) {
            p = scanObject(p, evac, [&](HPointer hp) {
                // A large object may be young although it lies in the range of the old generation (HEAP_062).
                void* const child = hpToAddr(hp);
                young |= allocator.isInHeap(child) &&
                         (!allocator.isInOldGen(child) || getObjectSize(child) >= allocator.getConfig().large_object_threshold);
            });
        }
        Header* const h = getHeader(start);
        h->color = 3;
        h->age = 3;
        return {start, wordAt(start), young};
    }

    void scan(const RootSet::EvacuateFn& evac) {
        char* const base = eco_object_stack.base;
        char* const top = eco_object_stack.ptr;
        if (ObjectStack::scanningAll()) {
            for (char* p = base; p < top;) p = scanObject(p, evac, [](HPointer) {});
            return;
        }
        while (!chunks.empty() && (chunks.back().start >= top || wordAt(chunks.back().start) != chunks.back().word))
            chunks.pop_back();
        // The last chunk may have been written over from its middle on, and may have grown.
        char* p = base;
        if (!chunks.empty()) {
            p = chunks.back().start;
            chunks.pop_back();
        }
        for (size_t i = 0; i < chunks.size(); ++i) {
            if (!chunks[i].young) continue;
            char* q = chunks[i].start;
            chunks[i] = scanChunk(q, i + 1 < chunks.size() ? chunks[i + 1].start : p, evac);
        }
        while (p < top) chunks.push_back(scanChunk(p, top, evac));
    }
} stackScan;

} // namespace
} // namespace Elm

extern "C" void eco_object_stack_init() {
    using namespace Elm;
    if (eco_object_stack.base == nullptr) {
        char* const p = static_cast<char*>(platform::reserveAddressSpaceBelow(kStackBytes, HPOINTER_ADDRESS_LIMIT));
        if (p == nullptr || platform::commitAt(p, kStackBytes - kGuardBytes) == nullptr) {
            std::fprintf(stderr, "object stack: cannot reserve %zu bytes\n", kStackBytes);
            std::abort();
        }
        eco_object_stack = {p, p + kStackBytes, p};
    }
    static bool registered = false;
    static uint64_t generation = 0;
    const uint64_t now = Allocator::instance().heapGeneration();
    if (registered && generation == now) return;
    registered = true;
    generation = now;
    stackScan.chunks.clear();
    Allocator::instance().getRootSet().addExternalRootScanner(
        [](RootSet::EvacuateFn evac) { stackScan.scan(evac); }, "object-stack");
}
