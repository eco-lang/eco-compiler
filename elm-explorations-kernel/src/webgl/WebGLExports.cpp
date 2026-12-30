//===- WebGLExports.cpp - Elm.Kernel.WebGL (elm-explorations/webgl) ---------===//
//
// Lets a program that uses elm-explorations/webgl link and run natively, where there is no GPU context and no DOM.
// The kernels of the kernel module `Elm.Kernel.WebGL` are defined here, and none of them draws anything.
// `ExplorationsKernelExports.h` states what each one returns.
//
// The package declares `Shader` and `Entity` as a constructor without fields, but the values built here have the fields
// that `ExplorationsKernelExports.h` gives. Two of the places where this difference matters:
//
// - The collector takes the number of fields from the object's header, not from the Elm type.
// - The compiler module `Compiler.IR.Kernel.Visibility` names both types in `kernelOwned`, so the passes that change
//   how custom types are represented leave them alone. It also names both in `functionBearingTypes`. An Entity can hold
//   functions, because the type of its uniforms is a type variable.
//
// The package's JavaScript kernel, which the JavaScript output uses, differs: its `toHtml` draws the entities into a
// live canvas, or shows an "Enable WebGL" link if it gets no WebGL context.
//
// The behaviour is that of WebGL.js (BSD-3-Clause, elm-explorations); the code is new. The JVM twin is
// elm-explorations-kernel/jvm/src/eco/kernel/explorations/webgl/WebGL.java, whose results must match these.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "KernelExports.h"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

using namespace Elm;
using namespace Elm::Kernel;

namespace {

/// Returns the heap handle that the kernel word `h` carries.
HPointer dec(HPtr h) { return Export::decode(h.toBits()); }
/// Returns the kernel word for the heap handle `h`.
HPtr enc(HPointer h) { return HPtr::fromBits(Export::encode(h)); }

/// Returns the word for `()`, the result of every `enable*` kernel. Allocates nothing.
HPtr unitResult() { return enc(alloc::unit()); }

} // namespace

extern "C" {

HPtr Elm_Kernel_WebGL_shader(HPtr src, HPtr attributes, HPtr uniforms) {
    // No guard is needed: `alloc::custom` roots its boxed fields across the one allocation.
    return enc(alloc::custom(0, {alloc::boxed(dec(src)), alloc::boxed(dec(attributes)), alloc::boxed(dec(uniforms))}, 0));
}

HPtr Elm_Kernel_WebGL_entity(HPtr settings, HPtr vert, HPtr frag, HPtr mesh, HPtr uniforms) {
    // `uniforms` can be stored as a heap word whatever its Elm type is: the kernel's Elm signature has a type
    // variable there, so the argument never arrives as a raw Int, Float or Char.
    return enc(alloc::custom(0,
                             {alloc::boxed(dec(settings)), alloc::boxed(dec(vert)), alloc::boxed(dec(frag)),
                              alloc::boxed(dec(mesh)), alloc::boxed(dec(uniforms))},
                             0));
}

HPtr Elm_Kernel_WebGL_toHtml(HPtr options, HPtr factList, HPtr entities) {
    (void)options;
    (void)entities;
    // Allocating the tag String may run a collection, so the attributes are rooted across it. The tag itself needs no
    // root, because nothing allocates between its creation and the call that takes it.
    HPointer facts = dec(factList);
    StackRootGuard guard(&facts);
    HPointer tag = alloc::allocStringFromUTF8("canvas");
    return Elm_Kernel_VirtualDom_node(enc(tag), enc(facts), enc(alloc::listNil()));
}

HPtr Elm_Kernel_WebGL_enableAlpha(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableDepth(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableStencil(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableAntialias(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableClearColor(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enablePreserveDrawingBuffer(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableBlend(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableDepthTest(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableStencilTest(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableScissor(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableColorMask(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableCullFace(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enablePolygonOffset(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableSampleCoverage(HPtr, HPtr) { return unitResult(); }
HPtr Elm_Kernel_WebGL_enableSampleAlphaToCoverage(HPtr) { return unitResult(); }

} // extern "C"
