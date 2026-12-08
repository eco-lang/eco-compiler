//===- DynamicBuilder.hpp - Building a value of a type from its parts ------===//
//
// `dyn::BasicBuilder<Store>` builds an Elm value of a type in the program's type graph (TypeGraph.hpp) from a
// stream of parts, the way a JSON decoder walks its input (plans/dynamic.md step 6; the Json.Auto decoder of
// plans/json-value-native-representation.md and the host's value builder of plans/native-port-values.md are its
// users):
//
//     Builder b;
//     b.beginRecord(personType);
//       b.selectField("age");  b.putInt(42);
//       b.selectField("name"); b.putString(nameString);
//     b.end();
//     HPointer person;
//     if (!b.finish(&person)) report(b.error());
//
// It builds the heap forms compiled code reads for each type, as the type table describes them: records in
// layout order with their unboxed fields, Customs with their constructor tags, nullary constructors as null-cons
// words, `Nothing` as the Empty constant, lists, tuples, elm/core Arrays, Dicts as balanced red-black trees, and
// Sets; and the optimised forms (plans/json-value-native-representation.md step 7.2): an erased Wrapper as its
// field (MONO_031), a Nullable type's null word and bare value (HEAP_085), a Tagged type's tagged words
// (HEAP_086). It writes exactly what `tg::view` reads.
//
// Where the nodes go is the `Store`'s business: `HeapStore` (below) allocates them in the heap with the HeapHelpers
// functions, and `snapshot::SnapshotStore` (SnapshotStore.hpp) writes the same layouts into a snapshot, on any
// thread. `Builder` is the heap one.
//
// Every part is checked against the type the builder expects next: a record field's, a constructor argument's, a
// list element's, a dict key's or value's, a tuple element's, a Just's or a Dynamic's payload, or the root type
// given at construction. A part that does not fit is refused, with a path in the error, and the builder is spent:
// every later call fails.
//
// It is iterative: the open containers are frames on the C++ heap and the values built so far one stack (rooted
// for the heap store), so neither the nesting depth nor the length of a list uses the native stack. Every value is
// built bottom-up, and nothing is written into an object after it is made.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_DYNAMIC_BUILDER_H
#define ECO_DYNAMIC_BUILDER_H

#include "Heap.hpp"
#include "RootedSlots.hpp"
#include "TypeGraph.hpp"
#include "TypeInfo.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Elm {

namespace ext {
struct Buffer;   // ExternalBody.hpp
}

namespace dyn {

/// Why a builder refused a call (the host API's ECO_BUILD_* codes, in order).
enum class BuildError : uint8_t {
    None = 0, Type, Expired, Cancelled, NoSpace, NotInCallback, NotAPort, WrongPort, Overrun, Incomplete, InFill,
    DirectFinish
};

/// The expected type inside a `Json.Value`: any JSON node.
constexpr uint32_t kJsonAny = 0xFFFFFFFEu;

/// The heap store: nodes allocated in the heap with the HeapHelpers functions. Every node is a GC point; the stack
/// is rooted, and each function reads the values it needs from it immediately before its one allocation, or copies
/// them into a rooted buffer of its own.
struct HeapStore {
    using Stack = alloc::RootedElems;
    bool failed() const { return false; }
    HPointer list(const Stack& s, size_t base, size_t n);
    HPointer array(const Stack& s, size_t base, size_t n, u8 kind);
    HPointer tuple(const Stack& s, size_t base, size_t n);
    HPointer record(const Stack& s, size_t base, size_t n);
    HPointer custom(u16 ctor, const Stack& s, size_t base, size_t n);
    HPointer custom1(u16 ctor, Unboxable v, u8 kind);
    HPointer dict(const Stack& kv, size_t n);
    HPointer jsArray(const Stack& s, size_t base, size_t n);
    HPointer stringUtf16(const u16* units, size_t n);
    HPointer stringUtf8(const char* utf8, size_t n);
    HPointer bytes(size_t n, u8** out);
    HPointer shrinkBytes(HPointer b, size_t n);
    // A String or Bytes over lent memory (`SnapshotStore::lent`): from the large-object threshold an external
    // value holding the caller's reference on `buf` (HEAP_097), below it a copy, the reference dropped.
    HPointer lent(bool isString, ext::Buffer* buf, size_t n);
    HPointer box(Unboxable v, u8 kind);
    // A Dynamic of type `typeId` holding `v` in slot kind `kind` (a raw Int, Float or Char kept raw, HEAP_092).
    HPointer dynamic(uint32_t typeId, Unboxable v, u8 kind);
    // A value given whole: the heap store keeps the word as it is.
    bool copyValue(tg::Slot s, uint64_t* out, std::string*) {
        *out = s.bits;
        return true;
    }
};

template <class Store>
class BasicBuilder {
public:
    using Stack = typename Store::Stack;

    explicit BasicBuilder(Store store = Store{}, uint32_t rootType = tg::kNoType)
        : store_(std::move(store)), rootType_(rootType) {}
    BasicBuilder(const BasicBuilder&) = delete;
    BasicBuilder& operator=(const BasicBuilder&) = delete;

    // Leaf values. Each fills the selected record field, or is the next element of the open container, or
    // the whole result. An Int, Float or Char is kept unboxed (and boxed by `finish` if it is the result). In a
    // `Json.Value` position an Int, Float, Bool or String makes the matching JSON node.
    bool putInt(int64_t v);
    bool putFloat(double v);
    bool putChar(uint32_t codePoint);
    bool putBool(bool v);
    bool putUnit();
    // `s` must be current: a String in any form, the Empty constant being "".
    bool putString(HPointer s);
    bool putStringUtf8(const char* utf8, size_t n);
    bool putStringUtf16(const u16* units, size_t n);
    // A `Json.Value` or `Dynamic` field, or any value already of the expected type, stored as given (unchecked).
    bool putValue(HPointer v);
    // A value of the expected type, given as a typed slot (a host's cursor): checked, then copied into the store or
    // shared, as the store does it.
    bool putValueSlot(tg::Slot s);
    // A Bytes value: copied; or written by `fill(out, capacity, user)`, which returns the bytes it wrote, or
    // `kFillCancel` to send nothing; or written by `fill(in, inLen, out, capacity, user)` reading the Bytes `src`.
    static constexpr size_t kFillCancel = static_cast<size_t>(-1);
    bool putBytes(const uint8_t* data, size_t n);
    bool putBytesFill(size_t capacity, size_t (*fill)(uint8_t*, size_t, void*), void* user);
    bool putBytesFillFrom(tg::Slot src, size_t capacity,
                          size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*), void* user);
    // A Bytes value (`n` bytes) or String (`n` UTF-16 units) over memory the caller lends (HEAP_097): read in place
    // from the large-object threshold, copied below it. Refused (false), `release` is never called and the memory
    // stays the caller's; accepted, `release(ctx)` is called exactly once, when nothing reads the memory any more,
    // queued to the event loop on a thread with a heap or at once on any other (ExternalBody.hpp), and at once for
    // a copied value.
    bool putBytesLent(const uint8_t* data, size_t n, void (*release)(void*), void* ctx);
    bool putStringUtf16Lent(const u16* units, size_t n, void (*release)(void*), void* ctx);
    // A nullary constructor by name.
    bool putCtor(std::string_view ctorName);

    // Containers, each closed by `end()`. A type id of `tg::kNoType` means the expected type.
    bool beginList(uint32_t typeId);
    bool beginArray(uint32_t typeId);
    bool beginTuple(uint32_t typeId);
    // A record: then `selectField` before each field's value; every field must be given.
    bool beginRecord(uint32_t typeId);
    bool selectField(std::string_view name);
    // `selectField` by the field's slot (its index in the type table's layout order), for a caller that knows it.
    bool selectSlot(uint32_t slot);
    // A constructor by name: one value per argument, then `end()`. A constructor without arguments is
    // complete at once (no `end()`).
    bool beginCtor(uint32_t typeId, std::string_view ctorName);
    // A constructor by its index in the type's declaration (the host API's index; see EcoValue.cpp).
    bool beginCtorIndex(uint32_t typeId, uint32_t index);
    // `Just` (then its value and `end()`) or, with `just` false, `Nothing` (complete at once).
    bool beginMaybe(uint32_t typeId, bool just);
    // A Dict: key, value, key, value, ...; a Set: its elements. Duplicate keys keep the last value.
    bool beginDict(uint32_t typeId);
    bool beginSet(uint32_t typeId);
    // A Dynamic holding a value of type `inner`, then that value and `end()`.
    bool beginDynamic(uint32_t inner);
    // JSON, in a `Json.Value` position: null, arrays and objects (an object's members as `jsonKey*` then a value).
    bool putJsonNull();
    bool beginJsonArray();
    bool beginJsonObject();
    bool jsonKeyUtf8(const char* utf8, size_t n);
    bool jsonKeyUtf16(const u16* units, size_t n);
    bool end();

    // Gives the one value built, boxed. Fails while a container is open or when no value was built.
    bool finish(HPointer* out);
    // Gives the one value built as a slot, unboxed values left unboxed.
    bool finishSlot(tg::Slot* out);

    // Why the last call returned false.
    const std::string& error() const { return error_; }
    BuildError errorCode() const { return code_; }
    // Spends the builder with `code`, as a refused call does (for the host API's own refusals).
    bool refuse(BuildError code, std::string message) { return fail(std::move(message), code); }
    // Spends the builder with `code` and drops every value it holds, so that nothing it built is reported to the
    // collector any more (a direct builder whose delivery has ended).
    void abandon(BuildError code, std::string message) {
        fail(std::move(message), code);
        stack_.truncate(0);
        frames_.clear();
    }
    // The type the next part must have, `kJsonAny` inside JSON, or `tg::kNoType` when unchecked.
    uint32_t expectedType() const;
    Store& store() { return store_; }

private:
    // `Wrap` is an optimised constructor of one argument whose value is that argument's own word: an erased
    // Wrapper, a Nullable type's value constructor, a Tagged type's bare constructor (with its tag set).
    enum class FrameKind : uint8_t { List, Array, Tuple, Record, Ctor, Just, Dict, Set, Wrap, Dynamic, JsonArray,
                                     JsonObject };
    struct Frame {
        FrameKind kind;
        uint32_t typeId;
        uint32_t base;       // where this frame's values start on `stack_`
        uint32_t expected;   // Tuple, Record, Ctor, Just: the number of values
        uint16_t ctorId = 0;
        int32_t selected = -1;   // Record: the slot `selectField` chose
        uint32_t filled = 0;     // Record: fields given
        std::vector<bool> seen;  // Record
        bool tagged = false;      // Ctor, Wrap: the result's word carries `ctorId` in bits 43-52 (HEAP_086)
        bool boxedOnly = false;   // Wrap: the argument must be boxed (a Nullable's or a bare constructor's)
        const EcoCtorInfo* ctor = nullptr;   // Ctor: for its argument types
        uint32_t elemType = tg::kNoType;     // List, Array, Set: element; Dict: key; Just, Wrap, Dynamic: payload
        uint32_t valueType = tg::kNoType;    // Dict: value
        bool keyNext = true;                 // JsonObject: a key comes next
    };

    bool fail(std::string message, BuildError code = BuildError::Type);
    bool push(Unboxable v, uint8_t kind);
    bool pushBoxed(HPointer v);
    bool customKindOk(uint32_t typeId, const char* what);
    uint8_t staticKind(uint32_t typeId) const;
    // Checks the next part against the expected type: `prim` for a primitive, or a container of `typeId`.
    bool expectPrim(EcoPrimKind prim, const char* what, bool* json);
    bool expectType(uint32_t* typeId, const char* what);
    bool storeOk();
    std::string path() const;
    void jsonNumber(Unboxable v, uint8_t kind);
    HPointer arrayForm(const Stack& s, size_t base, size_t n);

    Store store_;
    uint32_t rootType_;
    std::vector<Frame> frames_;
    Stack stack_;
    std::string error_;
    BuildError code_ = BuildError::None;
};

/// The heap builder (Json.Auto's decoder, the Dynamic kernels).
using Builder = BasicBuilder<HeapStore>;

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_BUILDER_H
