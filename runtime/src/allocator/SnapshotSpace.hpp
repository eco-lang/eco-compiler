// A value that a host holds past the call that gave it to it, or builds on its own thread before the program
// takes it, needs a home that no collector moves or frees: snapshot space (plans/native-port-values.md,
// HEAP_095).
//
// A *snapshot* is a graph of objects in the heap's own layout (headers, slot kinds, unboxed fields, embedded
// constants and tagged words exactly as the heap has them) whose child slots hold the real addresses of other
// objects of the same snapshot. The objects live in one virtual-address reservation below
// `HPOINTER_ADDRESS_LIMIT` and outside the heap range, as permanent space does (PermanentSpace.hpp), so:
//
//   - every reader of heap objects reads a snapshot unchanged: the type-graph walker, the list, array and dict
//     cursors, `JsonMapping`, the String and Bytes accessors;
//   - `Allocator::isInHeap` is false for every snapshot address, so no collector traces, moves or frees a
//     snapshot object, and a snapshot never needs rooting.
//
// Unlike permanent space, snapshot memory is given back: a snapshot holds references on the chunks its objects
// were written into, and a chunk's pages are decommitted and reused once its last reference goes.
//
// The rules (HEAP_095): a snapshot object points only at objects of the same snapshot, at permanent objects or at
// embedded constants, never into the heap; nothing in the heap points into snapshot space; and nothing changes a
// snapshot object's structure once the snapshot is published. Content-determined hash-slot fills are the one
// exception, as HEAP_036 allows for permanent space.
//
// `retain` makes a snapshot of a value in the heap, and `materialize` copies a snapshot into the heap.

#ifndef ECO_SNAPSHOT_SPACE_H
#define ECO_SNAPSHOT_SPACE_H

#include "Heap.hpp"
#include "TypeGraph.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Elm {

struct EcoTypeGraph;

namespace ext {
struct Buffer;   // ExternalBody.hpp
}

namespace snapshot {

// A run of snapshot pages, shared by the snapshots whose objects were written into it.
struct Chunk {
    char* base = nullptr;
    size_t size = 0;                      // bytes, a multiple of `SnapshotSpace::kGranule`
    std::atomic<uint32_t> refs{1};
    // Only for the space's shared small chunk: the bytes handed out so far (under the space's mutex).
    size_t used = 0;
};

// A value held outside the heap: the objects it consists of and how to find its root.
struct Snapshot {
    std::atomic<uint32_t> refs{1};
    const EcoTypeGraph* graph = nullptr;  // the graph `root.type` belongs to
    tg::Slot root;                        // the value: a word (into this snapshot, or a constant), its kind, its type
    std::vector<Chunk*> chunks;           // one reference each
    std::vector<void*> objects;           // every object, children before parents
    bool sorted = true;                   // whether `objects` is in ascending address order
    size_t heapBytes = 0;                 // the bytes the objects take in the heap, bodies included
    bool jsonWord = false;                // the root is a Json.Value word read as JSON (a host API cursor's flag)
    // HEAP_097: the buffers of this snapshot's external bodies, one reference each, and the large bodies written
    // into a chunk of their own (body, chunk; the chunk is in `chunks` too), which `materialize` hands to the heap
    // as external bodies instead of copying.
    std::vector<ext::Buffer*> externals;
    std::vector<std::pair<void*, Chunk*>> ownBodies;
};

// Adds a reference to `s`.
void ref(Snapshot* s);
// Drops a reference to `s`, freeing it and releasing its chunks when the last one goes. Any thread.
void unref(Snapshot* s);

}  // namespace snapshot

/**
 * The process's snapshot space: a reservation outside the heap range from which snapshots take their memory.
 */
class SnapshotSpace {
public:
    // The size of the reservation: 64 GiB, the most all live snapshots can hold together.
    static constexpr size_t kReserve = size_t(64) << 30;
    // The unit runs are taken and returned in.
    static constexpr size_t kGranule = size_t(64) << 10;
    // A snapshot whose objects total less than this shares a chunk with others.
    static constexpr size_t kSmallLimit = 2048;
    // A large body of at least this many bytes is written into a chunk of its own, so that `materialize` can hand
    // the chunk to the heap instead of copying it (HEAP_097). Below it the chunk's rounding would waste too much.
    static constexpr size_t kOwnChunkMin = 4 * kGranule;

    // Returns the process's snapshot space, made on first use.
    static SnapshotSpace& instance();

    // Returns whether `p` lies in the reservation. Lock-free; false before the reservation is made.
    bool contains(const void* p) const {
        const char* b = base_.load(std::memory_order_acquire);
        const char* c = static_cast<const char*>(p);
        return b != nullptr && c >= b && c < b + kReserve;
    }

    // Returns a new chunk of at least `bytes` (rounded up to `kGranule`), committed, with one reference, or null
    // when the reservation cannot be made or is full.
    snapshot::Chunk* newChunk(size_t bytes);

    // Returns `bytes` (8-aligned) of the shared small chunk and sets `*chunk` to it with a new reference, or
    // returns null. For small snapshots, so that a burst of small values does not take a run each.
    void* allocateSmall(size_t bytes, snapshot::Chunk** chunk);

    // Drops a reference to `c`, returning its pages when the last one goes. Any thread.
    void release(snapshot::Chunk* c);

    // Counters, for tests: live chunks and committed bytes.
    size_t liveChunks() const { return live_chunks_.load(std::memory_order_relaxed); }
    size_t committedBytes() const { return committed_.load(std::memory_order_relaxed); }

private:
    SnapshotSpace() = default;
    bool ensureReservedLocked();
    char* takeRunLocked(size_t bytes);
    void giveRunLocked(char* p, size_t bytes);

    std::mutex mutex_;                       // guards everything below but the atomics
    std::atomic<char*> base_{nullptr};
    size_t frontier_ = 0;                    // bytes of the reservation ever handed out
    std::map<size_t, size_t> free_;          // returned runs: offset -> length, coalesced
    snapshot::Chunk* small_ = nullptr;       // the shared small chunk, holding the space's own reference
    std::atomic<size_t> live_chunks_{0};
    std::atomic<size_t> committed_{0};
};

namespace snapshot {

// Writes objects into a snapshot's memory: small snapshots into the shared small chunk, larger ones into runs of
// their own. Not thread-safe; one writer per snapshot.
class Writer {
public:
    explicit Writer(Snapshot* s) : s_(s) {}
    // Returns 8-aligned memory for `bytes`, or null when snapshot space is exhausted.
    void* allocate(size_t bytes);
    // When the total size is known up front: makes the next allocations, of `total` bytes in all, contiguous.
    bool reserve(size_t total);

private:
    void* fromRun(size_t bytes);
    Snapshot* s_;
    char* cur_ = nullptr;
    char* end_ = nullptr;
    size_t written_ = 0;   // bytes allocated so far
    size_t nextRun_ = SnapshotSpace::kGranule;
};

// Returns `bytes` of a new chunk of `s`'s own for a large body, recorded in `s->ownBodies` (HEAP_097), or null when
// snapshot space is exhausted.
void* ownBody(Snapshot* s, size_t bytes);

// Writes the body of an external large String or Bytes into `s` through `w`: an `ExternalBodyEntry` naming `data`,
// holding the caller's reference on `buf`, which `s` keeps in `s->externals`. Returns the entry, or null when
// snapshot space is exhausted (the reference is then still the caller's).
ExternalBodyEntry* externalEntry(Snapshot* s, Writer& w, ext::Buffer* buf, const void* data);

// Records `obj`, which must be 8-aligned memory from `w`'s snapshot, as the next object in children-first order.
inline void appendObject(Snapshot* s, void* obj) {
    if (!s->objects.empty() && obj < s->objects.back()) s->sorted = false;
    s->objects.push_back(obj);
}

// Copies the value `root` into a new snapshot: every object it reaches in the heap (or in another snapshot), each
// once, so sharing is kept, children before parents. A large String or Bytes is copied with its body, into a chunk
// of its own from `SnapshotSpace::kOwnChunkMin`; an external one shares its buffer (HEAP_097). Embedded
// constants, null-cons words and permanent objects are kept as they are; a tagged word keeps its tag bits.
//
// Returns null, with the reason in `*error`, when the value holds a function, a Task or a process (only a Dynamic
// can), or when snapshot space is exhausted. Allocates nothing on the heap, so nothing collects during the call;
// on the eco thread the heap must not change during it (any point where no collection can run).
Snapshot* retain(tg::Slot root, std::string* error);

// Copies the value `root` into the snapshot `s` through `w`, as `retain` does, skipping (and pointing at) objects
// `copyOf` says were copied before, and recording the new ones there. Sets `*outBits` to the copy's word. With
// `reserveFirst` the copies are allocated contiguously. Returns false, with the reason in `*error`, as `retain` does;
// what was written stays (unreachable) in `s`.
bool copyInto(Snapshot* s, Writer& w, tg::Slot root, std::unordered_map<void*, void*>& copyOf, bool reserveFirst,
              uint64_t* outBits, std::string* error);

// Copies `s` into the heap and returns its root: the same objects, in the same shape, sharing kept. A boxed root
// that is not in the snapshot (a constant or a permanent object) and an unboxed root are returned as they are. An
// external body is shared, not copied, and so is a body in a chunk of its own, which becomes external (HEAP_097).
//
// On the eco thread only. May collect. The result is current until the caller's next allocation.
tg::Slot materialize(const Snapshot& s);

// Test hook: when set, `materialize` calls `fn(ctx)` before each object it allocates (to force collections there).
void setMaterializeHookForTest(void (*fn)(void*), void* ctx);

}  // namespace snapshot
}  // namespace Elm

#endif  // ECO_SNAPSHOT_SPACE_H
