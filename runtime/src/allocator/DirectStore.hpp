// The builder store of a host's direct builder (plans/native-port-values.md step 8.7): the heap store, used inside
// a host callback where a builder call may collect (AllowCollectScope, HEAP_083), with stacks that are not on the
// thread's LIFO root-range stack. A host keeps a builder across many calls and may free two in any order, so the
// builder's stack cannot be a RootedElems; it is a ScannedStack, which registers itself in a thread-local list
// that the port root scanner (PORT_004) reports to every collection. Each node is made by copying its slice of the
// stack into a local RootedElems and calling the heap store, which roots what it allocates from.

#ifndef ECO_DIRECT_STORE_H
#define ECO_DIRECT_STORE_H

#include "DynamicBuilder.hpp"

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Elm::dyn {

/**
 * A builder stack whose boxed words the collector sees: elements with their slot kinds, as `RootedElems`, held in
 * plain vectors and registered, for the object's lifetime, in the calling thread's list of scanned stacks. Any
 * order of construction and destruction is fine. Made and destroyed on the eco thread; neither copyable nor movable.
 */
class ScannedStack {
public:
    explicit ScannedStack(size_t reserve = 0);
    ~ScannedStack();
    ScannedStack(const ScannedStack&) = delete;
    ScannedStack& operator=(const ScannedStack&) = delete;

    void push(Unboxable v, u8 kind) {
        uint64_t bits;
        std::memcpy(&bits, &v, sizeof bits);
        vals_.push_back(bits);
        kinds_.push_back(kind & 3);
    }
    Unboxable get(size_t i) const {
        Unboxable u;
        std::memcpy(&u, &vals_[i], sizeof u);
        return u;
    }
    u8 kind(size_t i) const { return kinds_[i]; }
    void set(size_t i, Unboxable v) { std::memcpy(&vals_[i], &v, sizeof(uint64_t)); }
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

    // Calls `f` with every boxed heap word of every scanned stack of the calling thread, for the collector (the
    // port root scanner, inside the pause, on the eco thread). A minor rewrites the word in place.
    static void forEachWord(const std::function<void(uint64_t&)>& f);

private:
    std::vector<uint64_t> vals_;
    std::vector<u8> kinds_;
    ScannedStack* prev_ = nullptr;
    ScannedStack* next_ = nullptr;
};

/// The store of a direct builder: the heap store over scanned stacks. Every call must run under an
/// `AllowCollectScope` or a no-collection region; the host API opens the scope (EcoBuilder.cpp).
struct DirectStore {
    using Stack = ScannedStack;
    // Tests only: a minor collection before every allocation this store makes, and a major one every `every`th
    // (0 for none), so that every build runs with its values moving (plans/native-port-values.md step 8).
    static void setCollectForTest(int every);
    // The collection `setCollectForTest` asks for, if any; called before each allocation.
    static void collectForTest();
    bool failed() const { return false; }
    HPointer list(const Stack& s, size_t base, size_t n);
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    HPointer tuple(const Stack& s, size_t base, size_t n);
    HPointer record(const Stack& s, size_t base, size_t n);
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    HPointer custom1(u16 ctor, Unboxable v, u8 kind) {
        collectForTest();
        return HeapStore{}.custom1(ctor, v, kind);
    }
    HPointer dict(const Stack& kv, size_t n);
    HPointer jsArray(const Stack& s, size_t base, size_t n);
    HPointer stringUtf16(const u16* units, size_t n) {
        collectForTest();
        return HeapStore{}.stringUtf16(units, n);
    }
    HPointer stringUtf8(const char* utf8, size_t n) {
        collectForTest();
        return HeapStore{}.stringUtf8(utf8, n);
    }
    HPointer bytes(size_t n, u8** out) {
        collectForTest();
        return HeapStore{}.bytes(n, out);
    }
    HPointer shrinkBytes(HPointer b, size_t n) { return HeapStore{}.shrinkBytes(b, n); }
    HPointer lent(bool isString, ext::Buffer* buf, size_t n) {
        collectForTest();
        return HeapStore{}.lent(isString, buf, n);
    }
    HPointer box(Unboxable v, u8 kind) {
        collectForTest();
        return HeapStore{}.box(v, kind);
    }
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind) { return HeapStore{}.dynamic(typeId, v, kind); }
    // A value given whole: a heap value is shared (its word kept); a value in snapshot space (an owned value's) is
    // copied into the heap, which may collect.
    bool copyValue(tg::Slot s, uint64_t* out, std::string* error);
};

}  // namespace Elm::dyn

#endif  // ECO_DIRECT_STORE_H
