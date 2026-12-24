//===- SnapshotStore.hpp - Writing heap-layout objects into a snapshot ------===//
//
// A host program may build an Elm value on a thread that has no Elm heap. The code that puts a value together from its
// parts, `dyn::BasicBuilder` (DynamicBuilder.hpp), leaves the making of each object to a *store*, and this component is
// the store that needs no heap: it writes the objects into a snapshot (SnapshotSpace.hpp), which is memory no collector
// moves or frees.
//
// Two facts shape it:
//
//   - The code that reads heap objects reads snapshot objects too, so each object is laid out as it would be in
//     the heap. The layouts are written out again here, so a change to one in the code that builds values in the heap,
//     such as that in HeapHelpers.hpp, ElmCoreContainers.hpp, DynamicHeap.hpp and ThreadLocalHeap.cpp, must be made
//     here too.
//   - Snapshot objects do not move, so nothing here is a root, and a word for an object stays good as long as the
//     snapshot does.
//
// An object is written after the objects it points at, because `snapshot::materialize`, which copies a snapshot into
// the heap, needs them listed in that order.
//
// Snapshot space can run out. The store then remembers the failure, apart from a case that `SnapshotStore::copyValue`
// describes, and a builder can ask for it after a step instead of checking every word.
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

/// A growable sequence of values, each boxed or raw, none of which is a root.
///
/// It has the interface of `alloc::RootedElems`, for words that no collection can make stale: those for snapshot
/// objects, permanent objects and constants. A word for a heap object put here is not kept up to date. Each element
/// has a slot kind, fixed when it is appended: 0 for a boxed `HPointer`, 1 for a raw Int, 2 for a raw Float and 3 for
/// a raw Char.
class PlainElems {
public:
    /// Creates an empty sequence with room for `reserve` elements before it must allocate memory again.
    explicit PlainElems(size_t reserve = 0) {
        vals_.reserve(reserve);
        kinds_.reserve(reserve);
    }
    /// Appends `v`. The low two bits of `kind` say which member of `v` is live, and the rest are ignored.
    void push(Unboxable v, u8 kind) {
        vals_.push_back(v);
        kinds_.push_back(kind & 3);
    }
    /// Returns element `i`, which must be less than `size()`. `kind(i)` says which member of the result is live.
    Unboxable get(size_t i) const { return vals_[i]; }
    /// Returns the slot kind of element `i`, which must be less than `size()`.
    u8 kind(size_t i) const { return kinds_[i]; }
    /// Replaces element `i`, which must be less than `size()`. The element keeps its slot kind, so `v` must be a value
    /// of that kind.
    void set(size_t i, Unboxable v) { vals_[i] = v; }
    /// Drops the elements from index `n` on. `n` must be at most `size()`.
    void truncate(size_t n) {
        vals_.resize(n);
        kinds_.resize(n);
    }
    /// Returns the number of elements.
    size_t size() const { return vals_.size(); }
    /// Returns whether there are no elements.
    bool empty() const { return vals_.empty(); }
    /// Returns whether all elements have the same slot kind, which is true of an empty sequence.
    bool uniform() const {
        for (size_t i = 1; i < kinds_.size(); ++i)
            if (kinds_[i] != kinds_[0]) return false;
        return true;
    }

private:
    std::vector<Unboxable> vals_;
    std::vector<u8> kinds_;   // The slot kind of each element of `vals_`.
};

/// A snapshot being written, and the functions that add Elm values to it.
///
/// A new store holds a new, empty snapshot with one reference. `release` hands that reference to the caller, and a
/// store destroyed without it drops the reference. Moving a store passes the snapshot on. After `release`, or after
/// being moved from, a store has no snapshot, and no value may be asked of it.
///
/// Each function that makes a value returns its word, or fills in a place for it. The word is good as long as the
/// snapshot. A boxed value given to one of them must be a word for an object of the same snapshot, for a permanent
/// object, or a constant, except in `copyValue`, which takes values from elsewhere. Where a function takes a
/// `Stack` and an index `base`, it reads the `n` values that start there, which must be present; that is not checked.
///
/// When snapshot space runs out, `failed` becomes true and stays so, apart from a case that `copyValue` describes. From
/// then on `copyValue` fails for any value, any other function that would have to make an object returns the null word,
/// and one whose result is a constant, such as an empty list, still returns it. Objects made around the failure may
/// hold null words, so the snapshot must then only be dropped.
///
/// None of the functions collects or allocates in the Elm heap. A store may be used on any thread, with or without a
/// heap, but by one thread at a time, because it has no lock. Only copying a value out of the heap needs the thread
/// that runs Elm code.
class SnapshotStore {
public:
    /// The sequence in which a builder over this store keeps the values it has not yet put into an object.
    using Stack = PlainElems;

    /// Creates a store with an empty snapshot, whose type graph is the one registered now, if any. Takes no snapshot
    /// space yet.
    SnapshotStore();
    ~SnapshotStore();
    /// Takes over the snapshot of `o` and what `o` had recorded of it, a failure included. `o` may then only be
    /// destroyed.
    SnapshotStore(SnapshotStore&& o) noexcept;
    SnapshotStore(const SnapshotStore&) = delete;
    SnapshotStore& operator=(const SnapshotStore&) = delete;

    /// Returns whether snapshot space has run out in an earlier call, apart from a case that `copyValue` describes.
    bool failed() const { return failed_; }
    /// Returns the snapshot being written, or null after `release`. The store keeps its reference, so the pointer is
    /// valid only as long as the store holds the snapshot, unless the caller adds a reference.
    Snapshot* snapshot() const { return snap_; }
    /// Returns the snapshot and gives the caller the store's reference, to drop with `unref`. Returns null if it was
    /// already released. The store does not set the snapshot's `root`; that is left to the caller.
    Snapshot* release();

    /// Returns a List of the `n` values, in order, each kept in its own slot kind.
    HPointer list(const Stack& s, size_t base, size_t n);
    /// Returns an elm/core Array of the `n` values, in order. All must have the slot kind `kind`, which is not
    /// checked. The tree has the shape that `alloc::buildElmArray` gives it.
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    /// Returns a tuple of the `n` values, each kept in its own slot kind. `n` must be 2 or 3, which is not checked: any
    /// number but 2 is taken as 3.
    HPointer tuple(const Stack& s, size_t base, size_t n);
    /// Returns a record of the `n` values, which must be in the record's layout order, each kept in its own slot kind.
    /// With no values it is the empty record constant. Aborts if `n` is over `RECORD_MAX_FIELDS`.
    HPointer record(const Stack& s, size_t base, size_t n);
    /// Returns a value of the constructor with tag `ctor` and the `n` values as its arguments, each kept in its own
    /// slot kind. Aborts if `n` is over `CUSTOM_MAX_FIELDS`.
    ///
    /// With no arguments the result is a null-cons word (Heap.hpp), a constant that holds the tag, and `ctor` must
    /// then be at most `NULL_CONS_MAX`, which is not checked.
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    /// Returns a value of the constructor with tag `ctor` and the one argument `v`, of slot kind `kind`.
    HPointer custom1(u16 ctor, Unboxable v, u8 kind);
    /// Returns an elm/core Dict of `n` entries, given in `kv` from its start as key, value, key, value and so on.
    ///
    /// The keys must be in strictly ascending order of Elm's `compare`. Nothing checks this, and lookups in a Dict
    /// built from other input can miss entries. The tree has the shape and colours that `alloc::dictFromSorted` gives
    /// it.
    HPointer dict(const Stack& kv, size_t n);
    /// Returns an `ElmArray`, the runtime's flat array object, of the `n` values. It has one slot kind for all, which
    /// is taken from the first value, so the others must have the same; that is not checked.
    HPointer jsArray(const Stack& s, size_t base, size_t n);
    /// Returns a String holding a copy of the `n` UTF-16 units at `units`, or the Empty constant if `n` is 0. `units`
    /// may be null only then. `n` must be at most `UINT32_MAX`, which is not checked.
    HPointer stringUtf16(const u16* units, size_t n);
    /// Returns a String holding the text of the `n` bytes of UTF-8 at `utf8`, as `stringUtf16` makes one. `utf8` may
    /// be null only if `n` is 0.
    ///
    /// Malformed input is not reported. A byte that starts no sequence, or one whose sequence would run past the end,
    /// becomes U+FFFD. Continuation bytes are not checked, only their low 6 bits are used, and overlong sequences and
    /// encoded surrogates are accepted. A four-byte sequence for a value above 0x10FFFF gives two units that are not
    /// its text.
    HPointer stringUtf8(const char* utf8, size_t n);
    /// Returns a Bytes value of `n` bytes and sets `*out` to where the caller must write them. Until it does, they may
    /// be anything.
    ///
    /// `*out` is valid as long as the snapshot, and the bytes must be written before the snapshot is shared. It is
    /// null if `n` is 0, where the result is the empty Bytes constant, and if there is no space. `n` must be at most
    /// `UINT32_MAX`, which is not checked.
    HPointer bytes(size_t n, u8** out);
    /// Shortens `b` to its first `n` bytes and returns its word, for a value whose bytes turned out fewer than asked
    /// for.
    ///
    /// `b` must be a result of `bytes` in this store, or the null word, which is returned unless `n` is 0. `n` must be
    /// no more than its length, and must be 0 if `b` is the empty Bytes constant; neither is checked. The object is
    /// changed in place, so every word for it sees the new length, except that for an `n` of 0 the result is the empty
    /// Bytes constant and `b` is left as it was.
    HPointer shrinkBytes(HPointer b, size_t n);
    /// Returns a String of `n` UTF-16 units, or if `isString` is false a Bytes value of `n` bytes, with the contents
    /// of the memory `buf` stands for.
    ///
    /// `buf` must not be null, must cover that many units or bytes, and must have no reference but the caller's, which
    /// this takes over whatever the outcome. `n` must be at most `UINT32_MAX`, which is not checked. A value whose
    /// size in one object would reach the large-object threshold reads the memory in place, and the snapshot keeps the
    /// reference. A smaller one is copied and the reference dropped, so on a thread with no heap the release function
    /// runs before this returns, as `ext::unref` describes.
    ///
    /// If `failed` is true when this returns, the release function is not called and the memory stays with whoever lent
    /// it.
    HPointer lent(bool isString, ext::Buffer* buf, size_t n);
    /// Returns `v` as a boxed value: `v.p` if `kind` is 0, and otherwise a new object holding the raw Int, Float or
    /// Char.
    ///
    /// Programs must never have such an object, so for a raw value this aborts the process, as
    /// `ECO_ASSERT_NO_PRIMITIVE_BOX` (BoxPolicy.hpp) describes, unless they are permitted. Only the low two bits of
    /// `kind` count.
    HPointer box(Unboxable v, u8 kind);
    /// Returns a Dynamic: a value together with its type, which is `typeId` in the type graph. The value `v` is kept
    /// in its own slot kind `kind`, so an Int, Float or Char stays raw.
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind);
    /// Copies the value `s`, from the heap or from another snapshot, into this one under the rules of
    /// `snapshot::copyInto`, and sets `*out` to the bits of the copy, to be read by the slot kind of `s`. Returns
    /// whether it succeeded.
    ///
    /// It fails if the value holds a function, a Task or a process that would have to be copied, if snapshot space runs
    /// out in this call, or if `failed` was already true. A value declined for the first reason leaves the store as
    /// usable as it was. On any failure the reason is put in `*error`, and `*out` is then not the word of a copy.
    /// `error` may be null, but then `failed` does not come to report space that runs out in this call.
    ///
    /// An object already copied by an earlier call is not copied again. It is known by its address alone, for the life
    /// of the store. So between the first call and the last, no object copied may move or be freed: there must be no
    /// collection if any came from the heap, and snapshots copied from must be kept. Otherwise a different object at
    /// the same address is taken for the earlier one, and the result is the copy of that.
    ///
    /// A value in the heap can be copied only on the thread that runs Elm code, and `s` must be current.
    bool copyValue(tg::Slot s, uint64_t* out, std::string* error);

private:
    /// Returns `bytes` bytes of the snapshot's memory, not cleared, or null if there is no space or `failed_` was
    /// already set. `failed_` is set whenever the result is null. The memory is valid as long as the snapshot.
    void* alloc(size_t bytes);
    /// Returns memory for the contents of a large String or Bytes, as `alloc` does. From `SnapshotSpace::kOwnChunkMin`
    /// bytes on it is a chunk of its own, which `materialize` can share with the heap instead of copying.
    void* bodyMemory(size_t bytes);
    /// Returns a new object with tag `tag`, `size` bytes long rounded up to a multiple of 8, and adds it to the
    /// snapshot's objects. Returns null if there is no space.
    ///
    /// Everything but the tag and the header's `size` field is zero. That field holds the size in bytes, which suits
    /// objects of a fixed size; for one whose field is a count, or a Cons, the caller must overwrite it. The pointer is
    /// valid as long as the snapshot.
    template <class T> T* object(Tag tag, size_t size);
    /// Returns the word for the object at `obj`, or the null word if `obj` is null.
    HPointer word(void* obj) const { return hpFromBits(reinterpret_cast<uint64_t>(obj)); }
    /// Returns a new Custom with constructor tag `ctor` if `tag` is `Tag_Custom`, or otherwise a new Record, with the
    /// `n` values as its fields. Returns the null word if there is no space, and aborts if `n` is over the most fields
    /// its kind of object can have.
    HPointer wide(Tag tag, u16 ctor, const Stack& s, size_t base, size_t n);
    /// Builds the Dict of entries `lo` up to but not including `hi` of `kv` and appends its word to `out`.
    ///
    /// The middle entry becomes the root, and the entries on each side its subtrees. `depth` is the root's depth in the
    /// whole tree. Nodes at depth `redDepth` are Red and all others Black. The recursion is about log2 of the number of
    /// entries deep.
    void dictBuild(const Stack& kv, size_t lo, size_t hi, unsigned depth, unsigned redDepth, std::vector<HPointer>& out);

    Snapshot* snap_;     // The store holds one reference. Null after `release` or a move.
    Writer* writer_;     // Owned, and writes to `snap_`. Null only after a move; after `release` it must not be used.
    bool failed_ = false;
    // Each object `copyValue` has copied, by its address then, and its copy. Nothing is ever removed, so an entry is
    // wrong once its source object has moved or been freed.
    std::unordered_map<void*, void*> copied_;
};

}  // namespace snapshot
}  // namespace Elm

#endif  // ECO_SNAPSHOT_STORE_H
