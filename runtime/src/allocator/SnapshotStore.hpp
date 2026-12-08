//===- SnapshotStore.hpp - Writing heap-layout objects into a snapshot ------===//
//
// The store of a builder that runs on any thread (DynamicBuilder.hpp `BasicBuilder<SnapshotStore>`,
// plans/native-port-values.md step 3): each node it is asked for is written into a snapshot's memory
// (SnapshotSpace.hpp) in exactly the layout the heap's helpers give it (HeapHelpers.hpp: `cons`, `tuple2`,
// `custom`, `record`, `allocArray`, `allocString`, `allocByteBuffer`, `buildElmArray`, `dictFromSorted`, the JSON
// forms of JsonValue.hpp), with real addresses in its child slots. Nothing here touches the heap or a thread's heap
// state, and nothing is rooted: snapshot objects never move.
//
// The objects are recorded in the order they are written, which is children before parents, as `materialize`
// needs.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SNAPSHOT_STORE_H
#define ECO_SNAPSHOT_STORE_H

#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "SnapshotSpace.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace Elm {
namespace snapshot {

/// A growable sequence of values with their slot kinds: `RootedElems`'s interface, unrooted (snapshot words do
/// not move).
class PlainElems {
public:
    explicit PlainElems(size_t reserve = 0) {
        vals_.reserve(reserve);
        kinds_.reserve(reserve);
    }
    void push(Unboxable v, u8 kind) {
        vals_.push_back(v);
        kinds_.push_back(kind & 3);
    }
    Unboxable get(size_t i) const { return vals_[i]; }
    u8 kind(size_t i) const { return kinds_[i]; }
    void set(size_t i, Unboxable v) { vals_[i] = v; }
    void truncate(size_t n) {
        vals_.resize(n);
        kinds_.resize(n);
    }
    size_t size() const { return vals_.size(); }
    bool empty() const { return vals_.empty(); }
    bool uniform() const {
        for (size_t i = 1; i < kinds_.size(); ++i)
            if (kinds_[i] != kinds_[0]) return false;
        return true;
    }

private:
    std::vector<Unboxable> vals_;
    std::vector<u8> kinds_;
};

/// The builder store that writes into a snapshot. `failed()` turns true, and every later node is the null word,
/// once snapshot space is exhausted.
class SnapshotStore {
public:
    using Stack = PlainElems;

    SnapshotStore();
    ~SnapshotStore();
    SnapshotStore(SnapshotStore&& o) noexcept;
    SnapshotStore(const SnapshotStore&) = delete;
    SnapshotStore& operator=(const SnapshotStore&) = delete;

    bool failed() const { return failed_; }
    /// The snapshot being written. `release` hands it over (the store keeps no reference).
    Snapshot* snapshot() const { return snap_; }
    Snapshot* release();

    // Nodes. Each returns the new value's word.
    HPointer list(const Stack& s, size_t base, size_t n);
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    HPointer tuple(const Stack& s, size_t base, size_t n);
    HPointer record(const Stack& s, size_t base, size_t n);
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    HPointer custom1(u16 ctor, Unboxable v, u8 kind);
    HPointer dict(const Stack& kv, size_t n);
    HPointer jsArray(const Stack& s, size_t base, size_t n);   // an ElmArray of boxed values
    HPointer stringUtf16(const u16* units, size_t n);
    HPointer stringUtf8(const char* utf8, size_t n);
    /// A Bytes value of `n` bytes, whose bytes are written through `*out` before anything else is built.
    HPointer bytes(size_t n, u8** out);
    /// The Bytes value `b` shortened to its first `n` bytes (a short fill): its length rewritten in place.
    HPointer shrinkBytes(HPointer b, size_t n);
    /// A String (`isString`, `n` UTF-16 units) or Bytes (`n` bytes) over the memory `buf` lends (HEAP_097). Takes
    /// the caller's reference on `buf`: a large value keeps it in an external body; a small one is copied and the
    /// reference dropped (the release follows). When snapshot space is exhausted the lend is disarmed (no release
    /// is called) and the null word returned.
    HPointer lent(bool isString, ext::Buffer* buf, size_t n);
    HPointer box(Unboxable v, u8 kind);
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind);
    /// Copies the value `s` (in the heap or another snapshot) into this snapshot, keeping sharing within the
    /// build. Returns the copy's word, or null with `*error` set (a function inside).
    bool copyValue(tg::Slot s, uint64_t* out, std::string* error);

private:
    void* alloc(size_t bytes);
    // Memory for a large body: a chunk of its own from `SnapshotSpace::kOwnChunkMin`, else the writer's run.
    void* bodyMemory(size_t bytes);
    template <class T> T* object(Tag tag, size_t size);
    HPointer word(void* obj) const { return hpFromBits(reinterpret_cast<uint64_t>(obj)); }
    HPointer wide(Tag tag, u16 ctor, const Stack& s, size_t base, size_t n);
    void dictBuild(const Stack& kv, size_t lo, size_t hi, unsigned depth, unsigned redDepth, std::vector<HPointer>& out);

    Snapshot* snap_;
    Writer* writer_;
    bool failed_ = false;
    std::unordered_map<void*, void*> copied_;   // copyValue's forwarding: source object to its copy
};

}  // namespace snapshot
}  // namespace Elm

#endif  // ECO_SNAPSHOT_STORE_H
