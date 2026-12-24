//===- JsonAutoExports.cpp - C exports of Eco.Kernel.JsonAuto --------------===//
//
// The module `Json.Auto` of eco/experimental turns Elm values into `Json.Value`s and back without an encoder or decoder
// written by hand. To do that at run time it needs the type of a value as well as the value. This file has the two C
// functions through which its Elm code reaches the parts of the runtime that work from a type.
//
// The type arrives as a *type id*, its index in the program's type graph (`TypeGraph.hpp`). For encoding, it comes with
// the value, in a `Dynamic` (`DynamicHeap.hpp`), and `JsonMapping.hpp` defines the JSON that the value stands for. For
// decoding, it comes alone. The function here only makes a decoder that holds the id, and the decoder interpreter of
// elm/json, `JsonExports.cpp` in elm-kernel, does the decoding when the decoder is run.
//
// The JavaScript and JVM backends have versions of the two functions of their own, in `JsonAuto.js` and
// `JsonAuto.java`. In JavaScript they are stubs: encoding gives the same object for every value, and the decoder always
// fails.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "allocator/DynamicHeap.hpp"
#include "allocator/JsonMapping.hpp"
#include "allocator/TypeGraph.hpp"

using namespace Eco::System;
namespace dyn = Elm::dyn;
namespace json = Elm::json;

extern "C" {

/// Returns the `Json.Value` of the value in the Dynamic `d`, read at the type that `d` gives, for `Json.Auto.encode`.
/// It may collect. `d` must be a Dynamic.
///
/// The result is what `json::fromTyped` gives. For most values whose JSON is an array or object, that is a JSON view,
/// which refers to the typed value and is made in constant time, without converting the contents.
///
/// If the result is a JSON view, the slot it is made from must be of kind 0, as `json::fromTyped` requires. Nothing
/// here checks that. A raw Int, Float or Char of a custom type can break it, even one in a `Just` that is the payload
/// of `d`.
uint64_t Eco_Kernel_JsonAuto_fromDynamic(uint64_t d) {
    ECO_KERNEL_GUARD(
        HPointer h = dec(d);
        return enc(json::fromTyped(dyn::slotOf(h)));
    )
}

/// Returns an elm/json decoder for the type whose type id is `id`, for `Json.Auto.decoder`. It may collect.
///
/// The decoder is a `Custom` with the constructor index `json::kDecAuto` and one field, `id` as a raw Int. Nothing here
/// checks that `id` is in the type graph, or that the type is one that can be decoded.
uint64_t Eco_Kernel_JsonAuto_decoder(int64_t id) {
    ECO_KERNEL_GUARD(return enc(alloc::custom1(json::kDecAuto, alloc::unboxedInt(id), 1));)
}

}  // extern "C"
