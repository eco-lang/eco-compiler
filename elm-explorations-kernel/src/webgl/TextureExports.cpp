//===- TextureExports.cpp - Elm.Kernel.Texture (elm-explorations/webgl) ----===//
//
// The native kernel of elm-explorations/webgl 1.1.3's `WebGL.Texture` module
// (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2 of the series).
//
// - `load` (behind `Texture.load` and `loadWith`) returns a Task that fails with `LoadError`: there is
//   no image decoder or GPU natively. It does no IO, so it needs no Task binding (KERNEL_TASK_IO_001).
//   `LoadError` is a nullary constructor, so it is the embedded constant `alloc::custom(0, {}, 0)`
//   returns (HEAP_044), not a heap object; `Error` is kernel-owned in Visibility.elm.
// - `size` cannot be reached: no `Texture` value exists natively. It follows D9 of
//   plans/kernel-lib-bug-fixes.md and ends the program with `unsupportedNatively`.
//
// The package's Texture.js loads an `Image` in a browser (and throws a ReferenceError under node). The
// JVM twin is elm-explorations-kernel/jvm/src/eco/kernel/explorations/webgl/Texture.java.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "KernelExports.h"
#include "NotSupportedNatively.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

using namespace Elm;
using namespace Elm::Kernel;

extern "C" {

HPtr Elm_Kernel_Texture_load(int64_t mag, int64_t min, int64_t hor, int64_t vert, HPtr flipY, HPtr url) {
    (void)mag;
    (void)min;
    (void)hor;
    (void)vert;
    (void)flipY;
    (void)url;
    // `type Error = LoadError | SizeError Int Int`: LoadError is constructor 0, with no fields.
    HPointer loadError = alloc::custom(0, {}, 0);
    return Elm_Kernel_Scheduler_fail(HPtr::fromBits(Export::encode(loadError)));
}

HPtr Elm_Kernel_Texture_size(HPtr texture) {
    (void)texture;
    unsupportedNatively("WebGL.Texture.size");
}

} // extern "C"
