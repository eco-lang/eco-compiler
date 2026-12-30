//===- TextureExports.cpp - Elm.Kernel.Texture (elm-explorations/webgl) ----===//
//
// Lets a program that loads textures with elm-explorations/webgl link and run natively, where there is no image decoder
// and no GPU context. Loading a texture can fail in Elm, so here every load fails and the program can handle the error.
// The kernels of the kernel module `Elm.Kernel.Texture` are defined here. `ExplorationsKernelExports.h` states what
// each one does.
//
// The error is a value of a type that the package declares in Elm, `WebGL.Texture.Error`, so the constructor index used
// here must match that declaration. The compiler module `Compiler.IR.Kernel.Visibility` names the type in
// `kernelOwned`, so the passes that change how custom types are represented leave it alone.
//
// The package's JavaScript kernel, which the JavaScript output uses, differs: it loads the image through the browser's
// `Image`, so its load can succeed, and can also fail with `SizeError`. Under node, which has no `Image`, its Task
// throws a ReferenceError.
//
// The JVM twin is elm-explorations-kernel/jvm/src/eco/kernel/explorations/webgl/Texture.java, whose results must match
// these.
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
    // `LoadError` is constructor 0 of `type Error = LoadError | SizeError Int Int`. It has no fields, so `custom`
    // returns an embedded constant without allocating on the Elm heap, and the word needs no root. The Task does no
    // IO, so it can be a plain failed Task instead of a binding, which is a Task that does its work when it is run.
    HPointer loadError = alloc::custom(0, {}, 0);
    return Elm_Kernel_Scheduler_fail(HPtr::fromBits(Export::encode(loadError)));
}

HPtr Elm_Kernel_Texture_size(HPtr texture) {
    (void)texture;
    unsupportedNatively("WebGL.Texture.size");
}

} // extern "C"
