//===- DynamicBuilder.hpp - Building a value of a type from its parts ------===//
//
// `dyn::Builder` builds an Elm value of a type in the program's type graph (TypeGraph.hpp) from a stream of
// parts, the way a JSON decoder walks its input (plans/dynamic.md step 6; the Json.Auto decoder of
// plans/json-value-native-representation.md is its user):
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
// It is iterative: the open containers are frames on the C++ heap and the values built so far one rooted
// stack (`RootedElems`), so neither the nesting depth nor the length of a list uses the native stack. Every
// value is built bottom-up, and nothing is written into an object after it is made.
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
namespace dyn {

class Builder {
public:
    Builder() = default;
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    // Leaf values. Each fills the selected record field, or is the next element of the open container, or
    // the whole result. An Int, Float or Char is kept unboxed (and boxed by `finish` if it is the result).
    bool putInt(int64_t v);
    bool putFloat(double v);
    bool putChar(uint32_t codePoint);
    bool putBool(bool v);
    bool putUnit();
    // `s` must be current: a String in any form, the Empty constant being "".
    bool putString(HPointer s);
    // A `Json.Value` or `Dynamic` field, or any value already of the expected type, stored as given.
    bool putValue(HPointer v);

    // Containers, each closed by `end()`.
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
    // `Just` (then its value and `end()`) or, with `just` false, `Nothing` (complete at once).
    bool beginMaybe(uint32_t typeId, bool just);
    // A Dict: key, value, key, value, ...; a Set: its elements. Duplicate keys keep the last value.
    bool beginDict(uint32_t typeId);
    bool beginSet(uint32_t typeId);
    bool end();

    // Gives the one value built, boxed. Fails while a container is open or when no value was built.
    bool finish(HPointer* out);

    // Why the last call returned false.
    const std::string& error() const { return error_; }

private:
    // `Wrap` is an optimised constructor of one argument whose value is that argument's own word: an erased
    // Wrapper, a Nullable type's value constructor, a Tagged type's bare constructor (with its tag set).
    enum class FrameKind : uint8_t { List, Array, Tuple, Record, Ctor, Just, Dict, Set, Wrap };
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
    };

    bool fail(std::string message);
    bool push(Unboxable v, uint8_t kind);
    bool pushBoxed(HPointer v);
    bool customKindOk(uint32_t typeId, const char* what);
    uint8_t staticKind(uint32_t typeId) const;

    std::vector<Frame> frames_;
    alloc::RootedElems stack_;
    std::string error_;
};

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_BUILDER_H
