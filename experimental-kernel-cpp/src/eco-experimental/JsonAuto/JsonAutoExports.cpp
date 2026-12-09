//===- JsonAutoExports.cpp - C exports of Eco.Kernel.JsonAuto --------------===//
//
// The native kernel behind eco/experimental's `Json.Auto` (plans/json-value-native-representation.md steps 5-6).
// Everything it needs is in the runtime: the Json.Auto mapping and the Value forms (allocator/JsonMapping.hpp)
// and the Dynamic object (allocator/DynamicHeap.hpp). elm/json's decoder interpreter (elm-kernel-cpp
// JsonExports.cpp) runs the decoder node `decoder` makes.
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

/// `Json.Auto.encode`'s kernel: the Value of the Dynamic `d`'s value at its type. A Value of an array or object
/// is a JSON view of the typed value, made in O(1); any other is the plain form (json::fromTyped).
uint64_t Eco_Kernel_JsonAuto_fromDynamic(uint64_t d) {
    ECO_KERNEL_GUARD(
        HPointer h = dec(d);
        return enc(json::fromTyped(dyn::slotOf(h)));
    )
}

/// `Json.Auto.decoder`'s kernel: the decoder node `{ type id }` (ctor `json::kDecAuto`) that elm/json's
/// interpreter runs.
uint64_t Eco_Kernel_JsonAuto_decoder(int64_t id) {
    ECO_KERNEL_GUARD(return enc(alloc::custom1(json::kDecAuto, alloc::unboxedInt(id), 1));)
}

}  // extern "C"
