// A collection may move or free any value in the Elm heap that nothing roots, and values may be built there only on
// the *eco thread*, the one that runs Elm code. So a host program that keeps an Elm value after the call that gave
// it, or builds one on a thread of its own, needs somewhere else to put it. This component is that place, and the two
// copies between it and the heap.
//
// A value kept here is a *snapshot*: a graph of objects laid out as the heap lays them out, with the same headers,
// slot kinds, raw fields, embedded constants and tagged words. A child slot that refers to another object of the same
// snapshot holds its address. All snapshots live in *snapshot space*, one reservation of addresses which, like that
// of `PermanentSpace`, lies below `HPOINTER_ADDRESS_LIMIT` and outside the heap range. Two things follow:
//
//   - a word for a snapshot object is an ordinary `HPointer`, so code that follows heap words to objects, such as the
//     type-graph walker (TypeGraph.hpp), can read a snapshot too. Code that first asks whether an address is in the
//     heap must allow for snapshot space as well;
//   - `Allocator::isInHeap` is false for every snapshot address, so no collector traces, moves or frees a snapshot
//     object, and none needs a root.
//
// Unlike permanent space, snapshot space gives memory back, by two levels of reference counting. Memory is handed out
// in *chunks*, each a run of whole *granules* (`SnapshotSpace::kGranule`). A snapshot is counted by its holders, and it
// holds references on the chunks its objects were written into. The last holder's `unref` drops those, and a chunk's
// memory is given back when its own last reference goes. Small snapshots share a chunk, so one of them can keep the
// memory of others that have gone.
//
// Three rules keep a snapshot sound. Whoever writes one must keep them, and nothing checks them in general:
//
//   - A snapshot object points only at objects of the same snapshot, at permanent objects or at embedded constants,
//     never into the heap, where its target could move or be freed.
//   - No child slot of a heap object points into snapshot space, because the collector would not keep the snapshot
//     alive for it. Validate builds (`ECO_HEAP_VALIDATE`) check this for the objects `materialize` makes, except
//     large Strings and Bytes.
//   - Once a snapshot can be reached from outside the code that wrote it, its objects do not change, so threads that
//     hold it may read it at once. The exception is an empty hash slot (Heap.hpp), which a reader may fill.
//
// The bytes of a large String or Bytes can be shared instead of copied, as an external body (ExternalBody.hpp). The
// memory may be a host's, or a chunk of snapshot space that holds nothing but that body. Only in the second case does
// a heap value read snapshot memory, and the body's `ext::Buffer` then holds a reference on the chunk.
//
// `retain` copies a value from the heap into a new snapshot, `materialize` copies a snapshot into the heap, and a
// `Writer` hands out the memory to build a snapshot in.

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

/// A run of snapshot memory, counted by the references on it.
///
/// `SnapshotSpace` makes chunks, and `SnapshotSpace::release` drops a reference and gives the memory back with the last
/// one. A pointer to a chunk, or into its memory, is valid only while a reference is held, and while one is held any
/// thread may add another. Only `refs` and `used` change once the chunk is made.
struct Chunk {
    char* base = nullptr;                 ///< The start of the run. Never null once the chunk is made.
    size_t size = 0;                      ///< In bytes, a multiple of `SnapshotSpace::kGranule`.
    std::atomic<uint32_t> refs{1};
    /// The bytes handed out so far, in a chunk that small snapshots share; 0 in any other. Guarded by the mutex of
    /// `SnapshotSpace`.
    size_t used = 0;
};

/// A value held outside the heap: its root, the objects it consists of, and the references that keep their memory.
///
/// A snapshot is made with `new`, with one reference, and freed by the `unref` that drops the last. It has identity
/// and cannot be copied. Treat a pointer to one, and any word or address read from it, as good only while a reference
/// is held. Until the snapshot is shared, one thread at a time may write its members; after that only `refs` may
/// change.
struct Snapshot {
    std::atomic<uint32_t> refs{1};
    /// The type graph registered when the snapshot was made, to which `root.type` belongs. Null if there was none. Not
    /// owned.
    const EcoTypeGraph* graph = nullptr;
    /// The value: a raw Int, Float or Char, or a word for an object of this snapshot, a permanent object or a constant.
    tg::Slot root;
    std::vector<Chunk*> chunks;           ///< Each entry is one reference. A chunk may be listed more than once.
    /// The address of every object, each after the objects of this snapshot that it points at. Unless the root is
    /// raw, `materialize` copies all of them, whether or not the root reaches them. Bodies of large Strings and Bytes
    /// are not listed.
    std::vector<void*> objects;
    bool sorted = true;                   ///< Whether `objects` is in ascending order of address.
    /// The total size in bytes of what `copyInto` has written here: objects, bodies without a chunk of their own, and
    /// the entries of external bodies. Bodies in chunks of their own, and objects written in other ways, do not count.
    size_t heapBytes = 0;
    /// Whether the root is to be read as JSON, being the word of a `Json.Value`, and not at `root.type`. Nothing in
    /// this component sets or reads it.
    bool jsonWord = false;
    /// The buffers of the external bodies in this snapshot. Each entry is one reference.
    std::vector<ext::Buffer*> externals;
    /// The large bodies that have a chunk of their own, each with that chunk, which `materialize` shares with the heap
    /// instead of copying. The reference on the chunk is the one its entry in `chunks` holds.
    std::vector<std::pair<void*, Chunk*>> ownBodies;
};

/// Adds a reference to `s`, which must not be null and must already have one that lasts through the call. May be called
/// from any thread.
void ref(Snapshot* s);
/// Drops a reference to `s`, or does nothing if `s` is null. May be called from any thread.
///
/// If it was the last, the snapshot is freed and its references on chunks and external buffers are dropped. On a thread
/// with no heap that can run a host's release function before this returns, as `ext::unref` describes, so such a caller
/// must hold no lock that function could need.
void unref(Snapshot* s);

}  // namespace snapshot

/// The process's snapshot space: one reservation of addresses, outside the heap range, from which snapshots take their
/// memory.
///
/// There is one, which `instance` returns. The addresses are reserved when memory is first asked for, and stay reserved
/// until the process ends. Memory for them is taken from the operating system as chunks are made and given back as they
/// are released. The public functions may be called from any thread.
class SnapshotSpace {
public:
    /// The size of the reservation in bytes, and so the most memory that all live chunks can have together. External
    /// bodies in memory lent by a host do not count.
    static constexpr size_t kReserve = size_t(64) << 30;
    /// The size in bytes of a granule, the unit in which memory is taken and given back. It must be a multiple of the
    /// operating system's page size.
    static constexpr size_t kGranule = size_t(64) << 10;
    /// The size in bytes below which a `Writer` takes memory from a chunk shared with other snapshots; `Writer` says
    /// what is compared with it. Memory from `ownBody` is not counted.
    static constexpr size_t kSmallLimit = 2048;
    /// The size in bytes from which a large body should have a chunk of its own, which `materialize` can share with the
    /// heap instead of copying. From this size on, rounding up to whole granules adds less than a quarter; for a
    /// smaller body it could add more.
    static constexpr size_t kOwnChunkMin = 4 * kGranule;

    /// Returns the process's snapshot space, made on first use. It is valid until static objects are destroyed as the
    /// process exits. The allocator may be destroyed later, so a heap that still exists then must not release a
    /// chunk.
    static SnapshotSpace& instance();

    /// Returns whether `p` lies in the reservation, in a live chunk or not. Before the reservation is made this is
    /// false for any `p`. Takes no lock.
    bool contains(const void* p) const {
        const char* b = base_.load(std::memory_order_acquire);
        const char* c = static_cast<const char*>(p);
        return b != nullptr && c >= b && c < b + kReserve;
    }

    /// Returns a new chunk of `bytes` rounded up to whole granules, at least one, ready to be written. It has one
    /// reference, which is the caller's to drop with `release`.
    ///
    /// Returns null if the addresses cannot be reserved, if the space finds no run that long, or if the operating
    /// system refuses the memory.
    snapshot::Chunk* newChunk(size_t bytes);

    /// Returns `bytes` bytes, 8-byte aligned, of a chunk shared with other callers, so that a small snapshot need not
    /// take a whole granule. `bytes` must be at most `kGranule`; nothing checks it.
    ///
    /// Sets `*chunk` to the chunk and adds a reference to it, which is the caller's to drop with `release`. The memory
    /// is valid while that reference is held. Returns null, leaving `*chunk` alone, if a new chunk is needed and cannot
    /// be had, for the reasons `newChunk` gives.
    void* allocateSmall(size_t bytes, snapshot::Chunk** chunk);

    /// Drops a reference to `c`, which must not be null. If it was the last, the chunk is freed and its memory is given
    /// back.
    void release(snapshot::Chunk* c);

    /// Returns the number of chunks made and not yet freed, the one kept for small snapshots included. Other threads
    /// may change it at any time. For tests.
    size_t liveChunks() const { return live_chunks_.load(std::memory_order_relaxed); }
    /// Returns the total size in bytes of the chunks `liveChunks` counts, with the same caution. For tests.
    size_t committedBytes() const { return committed_.load(std::memory_order_relaxed); }

private:
    /// Reserves nothing yet.
    SnapshotSpace() = default;
    /// Makes the reservation unless it is made already, and returns whether there is one. The caller must hold
    /// `mutex_`. After a failure the next call tries again.
    bool ensureReservedLocked();
    /// Returns a run of `bytes` bytes, ready to be written, or null if it finds none or the operating system refuses
    /// the memory. `bytes` must be a multiple of `kGranule`. The caller must hold `mutex_`, and the reservation must
    /// exist.
    char* takeRunLocked(size_t bytes);
    /// Gives the memory of the run of `bytes` bytes at `p` back to the operating system and makes its addresses free to
    /// take again. The caller must hold `mutex_`.
    void giveRunLocked(char* p, size_t bytes);

    // Guards `frontier_`, `free_`, `small_` and the setting of `base_`. The two counters change without it.
    std::mutex mutex_;
    std::atomic<char*> base_{nullptr};       // The start of the reservation, or null. Set once.
    size_t frontier_ = 0;                    // The offset from `base_` above which no run was ever taken.
    std::map<size_t, size_t> free_;          // Returned runs: offset to length. No two are adjacent.
    // The chunk small snapshots are now written into, on which the space holds a reference of its own, or null.
    snapshot::Chunk* small_ = nullptr;
    std::atomic<size_t> live_chunks_{0};
    std::atomic<size_t> committed_{0};
};

namespace snapshot {

/// The source of memory for the objects of one snapshot that is being written.
///
/// It takes chunks from `SnapshotSpace` as they are needed and puts a reference on each in the snapshot's `chunks`,
/// so the memory lasts as long as the snapshot, not the writer. When `allocate` needs more memory it takes it from a
/// shared chunk while the requests it has met and the new one, each rounded up to a multiple of 8, total less than
/// `SnapshotSpace::kSmallLimit`, and otherwise takes a chunk for this snapshot alone. `reserve` makes the same choice
/// by the size of its one request, rounded in the same way.
///
/// It keeps a pointer to the snapshot, which must outlive its last use. Only one thread at a time may write to a
/// snapshot, through a writer or otherwise: nothing locks the writer or the snapshot's lists. Do not copy one that
/// has been used, because both copies could hand out the same memory.
class Writer {
public:
    /// Creates a writer for `s`, which must not be null. Takes no memory yet.
    explicit Writer(Snapshot* s) : s_(s) {}
    /// Returns `bytes` bytes of memory, 8-byte aligned, or null if `SnapshotSpace` has none to give. The memory is not
    /// cleared, and it is valid as long as the snapshot.
    void* allocate(size_t bytes);
    /// Sets memory aside so that the next allocations are contiguous, as long as their sizes, each rounded up to a
    /// multiple of 8, add up to no more than `total`. Returns false if `SnapshotSpace` has no memory to give. On
    /// success, what was left of the memory taken before is abandoned, unless `total` is 0, which changes nothing.
    bool reserve(size_t total);

private:
    /// Takes a new chunk for the snapshot and returns its first `bytes` bytes, or null if there is none. `bytes` must
    /// be a multiple of 8. The rest of the chunk serves later allocations. The least size of a chunk doubles with each
    /// call that succeeds, up to 4 MiB, so that a large snapshot needs few.
    void* fromRun(size_t bytes);
    Snapshot* s_;          // The snapshot being written. Not owned, never null.
    // The unused part of the current run. Both are null until there is one.
    char* cur_ = nullptr;
    char* end_ = nullptr;
    size_t written_ = 0;   // The bytes `allocate` has returned so far, each request rounded up to a multiple of 8.
    size_t nextRun_ = SnapshotSpace::kGranule;   // The least size in bytes of the next chunk `fromRun` takes.
};

/// Returns `bytes` bytes of memory for a large body, in a new chunk that holds nothing else, or null if `SnapshotSpace`
/// has none to give.
///
/// The snapshot `s`, which must not be null, holds the chunk's reference and lists the body in `ownBodies`. The caller
/// must fill the body before `s` is shared. The memory is valid as long as `s`, and longer if `materialize` has shared
/// it with the heap.
void* ownBody(Snapshot* s, size_t bytes);

/// Writes into `s`, through its writer `w`, the entry that a large String or Bytes needs to read its contents at
/// `data`, memory that `buf` keeps valid. Returns the entry, or null if `SnapshotSpace` has no memory to give.
///
/// No pointer may be null. On success `s` takes over the caller's reference on `buf`, and drops it when it is freed. On
/// failure the reference is still the caller's. The caller must store the entry's address in the header object's `body`
/// and set `kLargeExternalFlag` there. The entry is valid as long as `s`.
ExternalBodyEntry* externalEntry(Snapshot* s, Writer& w, ext::Buffer* buf, const void* data);

/// Adds `obj` to the objects of `s`. It must be the address of an object in the memory of `s`, and every object of `s`
/// that it will point at must have been added before it.
inline void appendObject(Snapshot* s, void* obj) {
    if (!s->objects.empty() && obj < s->objects.back()) s->sorted = false;
    s->objects.push_back(obj);
}

/// Copies the value `root`, in the heap or in another snapshot, into a new snapshot. Returns it with one reference,
/// which is the caller's to drop with `unref`.
///
/// Each object the value reaches in the heap or in snapshot space is copied once, so sharing is kept. Embedded
/// constants and permanent objects are not copied, and a word keeps its constructor index and view bit. A large String
/// or Bytes is copied with its body, except that an external body is shared: the snapshot holds a reference on its
/// buffer.
///
/// Returns null if an object to be copied is a function, a Task or a process, or if `SnapshotSpace` has no memory to
/// give, and puts the reason in `*error` unless `error` is null. A function, Task or process that is a permanent
/// object, or that only permanent objects reach, does not count, because permanent objects are neither copied nor
/// looked into.
///
/// Never collects, and allocates nothing on the Elm heap. For a value that reaches into the heap, `root` must be
/// current, and the call must be made on the eco thread, because the copy works with raw addresses and a collection
/// meanwhile would make them stale. A value in snapshots alone may be copied on any thread that holds references on
/// them throughout the call.
Snapshot* retain(tg::Slot root, std::string* error);

/// Copies the value `root` into the snapshot `s` through its writer `w`, under the rules of `retain`, and sets
/// `*outBits` to the bits of the copy. Does not change `s->root`. `s` and `outBits` must not be null.
///
/// `copyOf` maps the address of each object already copied into `s` to its copy. An object found there is not copied
/// again; the new copies point at the copy it has. Objects copied now are added. An entry is good only while the source
/// object stays where it was, so a map kept from one call to the next must not outlive a collection, or the release of
/// a snapshot that was copied from. With `reserveFirst` the copies are contiguous, except for bodies in chunks of their
/// own.
///
/// Returns false on failure, as `retain` returns null. If the value was declined, nothing has been written and `s` can
/// still be used. If memory ran out, `s` and `copyOf` may hold copies that still point at the source objects, so `s`
/// must not be read, copied or added to, only dropped with `unref`. `*outBits` is then not the word of a copy.
bool copyInto(Snapshot* s, Writer& w, tg::Slot root, std::unordered_map<void*, void*>& copyOf, bool reserveFirst,
              uint64_t* outBits, std::string* error);

/// Copies the objects of `s` into the heap, keeping sharing, and returns the copy of its root. A root that is a
/// constant or a permanent object is returned as it is, and so is a raw one, for which nothing is copied.
///
/// An external body is shared, not copied. So is a body in a chunk of its own: the copy reads the chunk as an external
/// body, and a new `ext::Buffer` holds a reference on the chunk, which can therefore outlive `s`. The caller must hold
/// a reference on `s` during the call, and the copy does not need it afterwards.
///
/// Must be called on the eco thread. May collect. The result is not rooted, so a heap word in it may be stale after
/// the next call that may collect, such as an allocation.
tg::Slot materialize(const Snapshot& s);

/// Makes `materialize` call `fn(ctx)`, on the thread that called `materialize`, before it copies each object, until
/// the next call here. A null `fn` ends that. `fn` may collect. `ctx` is only passed on, and may be null if `fn`
/// allows it. Nothing locks the setting, so no other thread may be in `materialize` meanwhile. For tests, to force
/// collections there.
void setMaterializeHookForTest(void (*fn)(void*), void* ctx);

}  // namespace snapshot
}  // namespace Elm

#endif  // ECO_SNAPSHOT_SPACE_H
