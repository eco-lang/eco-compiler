//===- WebGLExports.cpp - Elm.Kernel.WebGL (elm-explorations/webgl) ---------===//
//
// The native kernel of elm-explorations/webgl 1.1.3's `WebGL` module
// (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2 of the series).
//
// Nothing renders natively: there is no GPU context and no DOM. A WebGL program still compiles, links
// and runs, and its values are ordinary heap values:
//
// - `shader` is the call monomorphization makes of a `[glsl| |]` literal (no Elm source names it): a
//   ctor-0 Custom of the GLSL text and the Lists of attribute and uniform names (W1). The JS target
//   keeps its own `{ src, attributes, uniforms }` object.
// - `entity` is a ctor-0 Custom of its five arguments (settings, the two shaders, the mesh, the
//   uniforms). No kernel reads a Shader or an Entity back in 0.3.0; `Shader` and `Entity` are
//   kernel-owned and function-bearing in Visibility.elm, so no representation pass reshapes them, and the
//   GC reads the field count from the header, not from their (field-less) Elm declarations.
// - `toHtml` is an empty `canvas` element with the caller's facts, built by VirtualDom.node as any
//   `Html.node "canvas" attrs []` is; the options and entities are not read. Html.Dom.htmlToString writes
//   it as `<canvas ...></canvas>`. The package's JS kernel draws into a live canvas instead (or shows an
//   "Enable WebGL" link without a context): design_docs/elm-divergence.md.
// - The fifteen `enable*` kernels set GL state in the JS kernel, which alone calls
//   `WebGL.Internal.enableOption` / `enableSetting`. Here each reads nothing and returns unit; they exist
//   so that every kernel the package names links.
//
// The behaviour is that of WebGL.js (BSD-3-Clause, elm-explorations); the code is new. The JVM twin is
// elm-explorations-kernel/jvm/src/eco/kernel/explorations/webgl/WebGL.java (JVM_KERN_002).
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

/// Returns unit, the result of every enable kernel.
HPtr unitResult() { return enc(alloc::unit()); }

} // namespace

extern "C" {

HPtr Elm_Kernel_WebGL_shader(HPtr src, HPtr attributes, HPtr uniforms) {
    // alloc::custom roots its boxed fields across the one allocation.
    return enc(alloc::custom(0, {alloc::boxed(dec(src)), alloc::boxed(dec(attributes)), alloc::boxed(dec(uniforms))}, 0));
}

HPtr Elm_Kernel_WebGL_entity(HPtr settings, HPtr vert, HPtr frag, HPtr mesh, HPtr uniforms) {
    // Every field boxed, whatever the uniforms' type: the kernel's ABI passes it boxed (a type variable).
    return enc(alloc::custom(0,
                             {alloc::boxed(dec(settings)), alloc::boxed(dec(vert)), alloc::boxed(dec(frag)),
                              alloc::boxed(dec(mesh)), alloc::boxed(dec(uniforms))},
                             0));
}

HPtr Elm_Kernel_WebGL_toHtml(HPtr options, HPtr factList, HPtr entities) {
    (void)options;
    (void)entities;
    // The tag String's allocation is a GC point: the caller's facts are rooted across it.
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
