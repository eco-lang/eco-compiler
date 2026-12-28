//===- KernelMaybe.hpp - The Maybe types that kernels exchange in short form ===//
//
// The compiler stores a `Maybe` whose payload is not an Int, Float or Char without the `Just`, where it can: the
// value of `Just x` is the word of `x` itself, and `Nothing` is a *null word* that no payload can be. This is the short,
// or nullable, form. The ordinary form, that of `alloc::just` and `alloc::nothing`, has an object for `Just` and the
// Empty constant for `Nothing`.
//
// Kernels build and read four `Maybe` types that have the short form, and must do so only through this file:
//
//   - `Maybe String`;
//   - `Maybe ( String, String )`;
//   - `Maybe ( Int, Int, Int )`;
//   - `Maybe { breaks : Bool, tables : Bool }`, of elm-explorations/markdown.
//
// They have it in every program, so nothing here asks which form a program uses. The compiler refuses to generate code
// for a program in which one of them is not in the short form. `kernelMaybes` in
// compiler/src/Compiler/IR/Kernel/Visibility.elm lists the kernels that use them.
//
// All four have the same null word, because it depends only on how many nullable types are nested in the payload, which
// here is none.
//
// The kernel `Bytes.decode` works for every payload type, and is told the null word at each call
// (`Elm_Kernel_Bytes_decodeNullable`). A `Maybe` that kernels use in the ordinary form says so in a comment beside it,
// `// ordinary Maybe: <type>, <reason>`, which test/scripts/check-kernel-maybe.py demands.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "HeapHelpers.hpp"

#include <cassert>
#include <optional>

namespace Elm::alloc {

/// Returns `Nothing` of one of the four types.
inline HPointer shortNothing() { return Elm::hpFromBits(Elm::spareWordFor(NULL_CONS_MAX)); }

/// Returns whether `m`, a value of one of the four types, is `Nothing`.
///
/// `isNothing` must not be used for it: that takes the Empty constant for `Nothing`, and here Empty is `Just ""`.
inline bool isShortNothing(HPointer m) { return Elm::hpBits(m) == Elm::spareWordFor(NULL_CONS_MAX); }

/// Returns `Just payload` of one of the four types, which is `payload` itself. Does not allocate.
inline HPointer shortJust(HPointer payload) {
    assert(!isShortNothing(payload) && "the null word is no payload");
    return payload;
}

/// Returns the payload of `m`, a value of one of the four types, or `std::nullopt` if it is `Nothing`. Does not
/// allocate.
inline std::optional<HPointer> shortPayload(HPointer m) {
    if (isShortNothing(m)) return std::nullopt;
    return m;
}

} // namespace Elm::alloc
