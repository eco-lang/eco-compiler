// A host program that answers an Elm port may want to build the Elm value it sends straight in the Elm heap, part by
// part, over many calls of its own. This component is what `dyn::BasicBuilder` (`DynamicBuilder.hpp`) needs for
// that: a store, which decides where finished parts are kept and where new objects are allocated.
//
// Two facts shape it.
//
//   - A collection may run between two parts, or during one, and may move the objects already made. The finished parts
//     must therefore be kept where the collector finds them and corrects them.
//   - A host may have several builders at once, and may free them in any order. `alloc::RootedElems`, in which
//     `HeapStore` keeps its parts, must be destroyed in the reverse order of construction, so it cannot be used.
//
// The parts are kept in a `ScannedStack` instead, a *scanned stack*. The live ones of a thread form a list, and
// `ScannedStack::forEachWord` reports the words in it that refer to objects. The list is not known to the root set: the
// words are roots only because an external root scanner, which `PortRuntime` registers, calls that function.
//
// `DirectStore` is the store. It leaves the making of objects to `HeapStore`. Where a function of the heap store takes
// its parts from a `RootedElems`, the function here first copies them from the scanned stack into a local one, whose
// lifetime does nest.

#ifndef ECO_DIRECT_STORE_H
#define ECO_DIRECT_STORE_H

#include "DynamicBuilder.hpp"

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Elm::dyn {

/// A growable sequence of values, each boxed or raw. From its construction to its destruction, `forEachWord`, called on
/// its thread, reports the words in it that refer to objects.
///
/// Each element has a slot kind, fixed when it is appended: 0 for a boxed `HPointer`, 1 for a raw Int, 2 for a raw
/// Float and 3 for a raw Char. A collection corrects a boxed element only if a root scanner of the thread's heap calls
/// `forEachWord`.
///
/// Objects of this class may be destroyed in any order. Each must be used and destroyed on the thread that made it,
/// because it is in a list that belongs to that thread. It cannot be copied or moved.
class ScannedStack {
public:
    /// Creates an empty sequence with room for at least `reserve` elements before it must allocate C++ memory again.
    explicit ScannedStack(size_t reserve = 0);
    ~ScannedStack();
    ScannedStack(const ScannedStack&) = delete;
    ScannedStack& operator=(const ScannedStack&) = delete;

    /// Appends `v`. The low 2 bits of `kind` are its slot kind, which says which member of `v` is live.
    ///
    /// For kind 0, `v.p` must be current: obtained, or read from a root, since the last point at which a collection
    /// could have run. For any other kind all 64 bits of `v` are kept as they are.
    void push(Unboxable v, u8 kind) {
        uint64_t bits;
        std::memcpy(&bits, &v, sizeof bits);
        vals_.push_back(bits);
        kinds_.push_back(kind & 3);
    }
    /// Returns element `i`, which must be less than `size()`. `kind(i)` says which member of the result is live.
    ///
    /// The returned copy is not a root: a boxed one may be stale after any call that may collect, and must then be read
    /// again.
    Unboxable get(size_t i) const {
        Unboxable u;
        std::memcpy(&u, &vals_[i], sizeof u);
        return u;
    }
    /// Returns the slot kind of element `i`, which must be less than `size()`.
    u8 kind(size_t i) const { return kinds_[i]; }
    /// Replaces element `i`, which must be less than `size()`, with `v`.
    ///
    /// The element keeps its slot kind, so `v` must be a value of that kind. For a boxed element `v.p` must be current,
    /// as for `push`.
    void set(size_t i, Unboxable v) { std::memcpy(&vals_[i], &v, sizeof(uint64_t)); }
    /// Drops every element from `n` on; `n` must be at most `size()`.
    void truncate(size_t n) {
        vals_.resize(n);
        kinds_.resize(n);
    }
    /// Returns the number of elements, boxed and raw.
    size_t size() const { return vals_.size(); }
    /// Returns whether there are no elements.
    bool empty() const { return vals_.empty(); }
    /// Returns whether every element has the same slot kind. An empty sequence is uniform. The cost can be linear in
    /// `size()`.
    bool uniform() const {
        for (size_t i = 1; i < kinds_.size(); ++i)
            if (kinds_[i] != kinds_[0]) return false;
        return true;
    }

    /// Calls `f` with each boxed element, except the embedded constants, of each `ScannedStack` of the calling thread.
    ///
    /// It is for a root scanner, which runs inside a collection pause. `f` may rewrite the word to the object's new
    /// address, which changes the element. The reference is valid only during that call of `f`, which must not make,
    /// destroy, or add to or remove from, a `ScannedStack`.
    static void forEachWord(const std::function<void(uint64_t&)>& f);

private:
    std::vector<uint64_t> vals_;  // Each element's bits.
    std::vector<u8> kinds_;       // Always as long as `vals_`.
    // The neighbours in the thread's list, the newer and the older, null at the ends. Not owned: each unlinks itself
    // when it is destroyed.
    ScannedStack* prev_ = nullptr;
    ScannedStack* next_ = nullptr;
};

/// The store that allocates in the Elm heap and keeps finished parts in a `ScannedStack`.
///
/// Unless its comment says otherwise, a function here has the contract of the `HeapStore` function of the same name:
/// what it makes, what it requires of its arguments, that it may collect, and that the word it returns is not rooted.
/// It must be called on the thread that made the stack it is given, and that thread must have a heap. While
/// `setCollectForTest` forces collections, a function that calls `collectForTest` collects even if its result is an
/// embedded constant.
///
/// A subscriber's callback in a delivery runs in a `NoCollectScope`, where a collection aborts the process unless a
/// granted `AllowCollectScope` has lifted the ban. The store does not open an `AllowCollectScope`: that is up to its
/// caller.
struct DirectStore {
    /// The sequence that holds finished parts. Its lifetime need not nest with any other.
    using Stack = ScannedStack;
    /// Makes `collectForTest` collect, or not, for tests that need values to move during a build.
    ///
    /// If `every` is positive, each call of `collectForTest` runs a minor collection, and each `every`th one a major
    /// collection too. The calls that collect are counted per thread, and the count does not restart when the setting
    /// changes. If `every` is 0 or less, `collectForTest` does nothing, which is also how the process starts. The
    /// setting is one plain variable for the whole process, so no other thread may be using a `DirectStore` meanwhile.
    static void setCollectForTest(int every);
    /// Runs the collections that `setCollectForTest` asked for, if any. The calling thread must then have a heap.
    ///
    /// The functions of this store call it before they pass the work to `HeapStore`, with three exceptions:
    /// `shrinkBytes`, `dynamic` and `copyValue`.
    static void collectForTest();
    /// Returns false. A full heap aborts the process instead, and a `copyValue` that fails for lack of snapshot space
    /// is not reported here.
    bool failed() const { return false; }
    /// Returns a List of the `n` elements of `s` from `base`.
    HPointer list(const Stack& s, size_t base, size_t n);
    /// Returns an elm/core Array of the `n` elements of `s` from `base`, all of slot kind `kind`.
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    /// Returns a tuple of the `n` elements of `s` from `base`.
    HPointer tuple(const Stack& s, size_t base, size_t n);
    /// Returns a record whose slots, in layout order, are the `n` elements of `s` from `base`.
    HPointer record(const Stack& s, size_t base, size_t n);
    /// Returns the value of the constructor with the tag `ctor` whose fields are the `n` elements of `s` from `base`.
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    /// Returns a `Custom` with the tag `ctor` and the one field `v`, of slot kind `kind`.
    ///
    /// `v` is rooted only once `HeapStore` has it. A collection that `collectForTest` forces comes before that and does
    /// not correct a boxed `v`.
    HPointer custom1(u16 ctor, Unboxable v, u8 kind) {
        collectForTest();
        return HeapStore{}.custom1(ctor, v, kind);
    }
    /// Returns an elm/core Dict of `n` entries, taken from the start of `kv` as key, value, key, value and so on.
    HPointer dict(const Stack& kv, size_t n);
    /// Returns an `ElmArray` of the `n` elements of `s` from `base`, which must all be boxed.
    HPointer jsArray(const Stack& s, size_t base, size_t n);
    /// Returns a String holding a copy of the `n` UTF-16 units at `units`.
    HPointer stringUtf16(const u16* units, size_t n) {
        collectForTest();
        return HeapStore{}.stringUtf16(units, n);
    }
    /// Returns a String holding the text of the `n` bytes of UTF-8 at `utf8`.
    HPointer stringUtf8(const char* utf8, size_t n) {
        collectForTest();
        return HeapStore{}.stringUtf8(utf8, n);
    }
    /// Returns a Bytes value of `n` bytes that the caller must write before the next call that may collect, and sets
    /// `*out` to where they go, or to null if `n` is 0.
    HPointer bytes(size_t n, u8** out) {
        collectForTest();
        return HeapStore{}.bytes(n, out);
    }
    /// Returns a copy of the first `n` bytes of the Bytes value `b`.
    HPointer shrinkBytes(HPointer b, size_t n) { return HeapStore{}.shrinkBytes(b, n); }
    /// Returns a String (if `isString`, of `n` UTF-16 units) or a Bytes value (of `n` bytes) with the contents of
    /// `buf`, and takes over the caller's reference on `buf`.
    HPointer lent(bool isString, ext::Buffer* buf, size_t n) {
        collectForTest();
        return HeapStore{}.lent(isString, buf, n);
    }
    /// Returns `v`, of slot kind `kind`, as a boxed word. As in `custom1`, a boxed `v` is not corrected if
    /// `collectForTest` collects.
    HPointer box(Unboxable v, u8 kind) {
        collectForTest();
        return HeapStore{}.box(v, kind);
    }
    /// Returns a `Dynamic` of type `typeId` that holds `v` in the slot kind `kind`.
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind) { return HeapStore{}.dynamic(typeId, v, kind); }
    /// Sets `*out` to the bits that stand for the value `s` in the heap, and returns true.
    ///
    /// They are the bits of `s` itself, so the value is shared, unless `s` refers to an object in `SnapshotSpace`. Such
    /// a value is copied into the heap as `snapshot::retain` and then `snapshot::materialize` copy it, which may
    /// collect. `s` must be current, and the word in `*out` is not rooted. A snapshot that holds the value must last
    /// through the call. If `retain` fails, returns false, leaves `*out` alone, and puts the reason in `*error` unless
    /// `error` is null.
    bool copyValue(tg::Slot s, uint64_t* out, std::string* error);
};

}  // namespace Elm::dyn

#endif  // ECO_DIRECT_STORE_H
