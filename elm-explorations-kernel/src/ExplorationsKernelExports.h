//===- ExplorationsKernelExports.h - C-linkage kernels of elm-explorations -===//
//
// Compiled Elm code calls the C++ kernels by symbol name, so every kernel entry point needs one
// C-linkage declaration with a fixed name and signature. This header is that list for the
// elm-explorations packages: linear-algebra (MJS), webgl (WebGL, Texture), test (Test,
// HtmlAsJson), markdown (Markdown) and benchmark (Benchmark). The definitions live in each
// module's src/<pkg>/<Module>Exports.cpp.
//
// Names. A kernel function `Module.fn` is the symbol Elm_Kernel_ followed by `Module_fn`, the
// prefix of the Elm kernels (elm-kernel/src/KernelExports.h), because the packages' author
// (elm-explorations) is a kernel author like elm. So no module here may share its name with an
// elm-kernel module (test/scripts/check-kernel-homes.sh checks it).
//
// The ABI is KernelExports.h's: an Int is `int64_t`, a Float `double`, a Char is received as a
// `uint64_t` whose low 32 bits are used and returned as `uint32_t`, and every other Elm value,
// Bool included (REP_ABI_001), is an `HPtr`. The parameter count is the arity of the kernel
// alias's annotation in the package, or of its reference's type when it has no alias (MONO_037).
//
// The JIT finds these symbols by dlsym in the test hosts, which whole-archive the
// ElmExplorations_* libraries (no KERNEL_SYM rows in RuntimeSymbols.cpp). The wiring of a new
// kernel function is the checklist in elm-explorations-kernel/README.md.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_EXPLORATIONS_KERNEL_EXPORTS_H
#define ELM_EXPLORATIONS_KERNEL_EXPORTS_H

#include <cstdint>
#include "KernelExports.h" // HPtr

extern "C" {

// Each module adds its declarations here, in a section headed by its module name
// (`// ===== MJS (elm-explorations/linear-algebra) =====`), in package order: linear-algebra,
// webgl, test, markdown, benchmark.

// ===== MJS (elm-explorations/linear-algebra) =====
//
// linear-algebra/MJSExports.cpp: a port of the package's MJS.js. A Vec2, Vec3 or Vec4 is an F64 tensor
// (HEAP_099) of shape [2], [3] or [4], a Mat4 an F64 tensor of shape [4,4] in MJS's column-major order
// (element 4*(c-1) + (r-1) is m_rc). Every result equals MJS.js's bit for bit, except that the three
// kernels calling tan, sin or cos may differ in the last bit (ruling M6). Every vector or matrix result is a
// new tensor; the Float results allocate nothing.

// Vector2

/// `Math.Vector2.vec2`: the vector (x, y).
HPtr Elm_Kernel_MJS_v2(double x, double y);
/// `Math.Vector2.getX`: element 0 of `a`.
double Elm_Kernel_MJS_v2getX(HPtr a);
/// `Math.Vector2.getY`: element 1 of `a`.
double Elm_Kernel_MJS_v2getY(HPtr a);
/// `Math.Vector2.setX`: `a` with element 0 replaced by `x`.
HPtr Elm_Kernel_MJS_v2setX(double x, HPtr a);
/// `Math.Vector2.setY`: `a` with element 1 replaced by `y`.
HPtr Elm_Kernel_MJS_v2setY(double y, HPtr a);
/// `Math.Vector2.toRecord`: `{ x, y }`, two unboxed Float slots x, y.
HPtr Elm_Kernel_MJS_v2toRecord(HPtr a);
/// `Math.Vector2.fromRecord`: the vector of the record `{ x, y }` (slots x, y; a boxed Float slot is read too).
HPtr Elm_Kernel_MJS_v2fromRecord(HPtr r);
/// `Math.Vector2.add`: a + b, element by element.
HPtr Elm_Kernel_MJS_v2add(HPtr a, HPtr b);
/// `Math.Vector2.sub`: a - b, element by element.
HPtr Elm_Kernel_MJS_v2sub(HPtr a, HPtr b);
/// `Math.Vector2.negate`: -a.
HPtr Elm_Kernel_MJS_v2negate(HPtr a);
/// `Math.Vector2.direction`: (a - b) times 1 / |a - b|; NaN elements when a = b.
HPtr Elm_Kernel_MJS_v2direction(HPtr a, HPtr b);
/// `Math.Vector2.length`: sqrt(x*x + y*y).
double Elm_Kernel_MJS_v2length(HPtr a);
/// `Math.Vector2.lengthSquared`: x*x + y*y.
double Elm_Kernel_MJS_v2lengthSquared(HPtr a);
/// `Math.Vector2.distance`: |a - b|.
double Elm_Kernel_MJS_v2distance(HPtr a, HPtr b);
/// `Math.Vector2.distanceSquared`: |a - b|^2.
double Elm_Kernel_MJS_v2distanceSquared(HPtr a, HPtr b);
/// `Math.Vector2.normalize`: a times 1 / |a|; NaN elements for the zero vector.
HPtr Elm_Kernel_MJS_v2normalize(HPtr a);
/// `Math.Vector2.scale`: each element of `a` times `k`.
HPtr Elm_Kernel_MJS_v2scale(double k, HPtr a);
/// `Math.Vector2.dot`: a.x*b.x + a.y*b.y.
double Elm_Kernel_MJS_v2dot(HPtr a, HPtr b);

// Vector3

/// `Math.Vector3.vec3` (and `i`, `j`, `k`): the vector (x, y, z).
HPtr Elm_Kernel_MJS_v3(double x, double y, double z);
/// `Math.Vector3.getX`: element 0 of `a`.
double Elm_Kernel_MJS_v3getX(HPtr a);
/// `Math.Vector3.getY`: element 1 of `a`.
double Elm_Kernel_MJS_v3getY(HPtr a);
/// `Math.Vector3.getZ`: element 2 of `a`.
double Elm_Kernel_MJS_v3getZ(HPtr a);
/// `Math.Vector3.setX`: `a` with element 0 replaced by `x`.
HPtr Elm_Kernel_MJS_v3setX(double x, HPtr a);
/// `Math.Vector3.setY`: `a` with element 1 replaced by `y`.
HPtr Elm_Kernel_MJS_v3setY(double y, HPtr a);
/// `Math.Vector3.setZ`: `a` with element 2 replaced by `z`.
HPtr Elm_Kernel_MJS_v3setZ(double z, HPtr a);
/// `Math.Vector3.toRecord`: `{ x, y, z }`, three unboxed Float slots x, y, z.
HPtr Elm_Kernel_MJS_v3toRecord(HPtr a);
/// `Math.Vector3.fromRecord`: the vector of the record `{ x, y, z }` (a boxed Float slot is read too).
HPtr Elm_Kernel_MJS_v3fromRecord(HPtr r);
/// `Math.Vector3.add`: a + b, element by element.
HPtr Elm_Kernel_MJS_v3add(HPtr a, HPtr b);
/// `Math.Vector3.sub`: a - b, element by element.
HPtr Elm_Kernel_MJS_v3sub(HPtr a, HPtr b);
/// `Math.Vector3.negate`: -a.
HPtr Elm_Kernel_MJS_v3negate(HPtr a);
/// `Math.Vector3.direction`: (a - b) times 1 / |a - b|; NaN elements when a = b.
HPtr Elm_Kernel_MJS_v3direction(HPtr a, HPtr b);
/// `Math.Vector3.length`: sqrt(x*x + y*y + z*z).
double Elm_Kernel_MJS_v3length(HPtr a);
/// `Math.Vector3.lengthSquared`: x*x + y*y + z*z.
double Elm_Kernel_MJS_v3lengthSquared(HPtr a);
/// `Math.Vector3.distance`: |a - b|.
double Elm_Kernel_MJS_v3distance(HPtr a, HPtr b);
/// `Math.Vector3.distanceSquared`: |a - b|^2.
double Elm_Kernel_MJS_v3distanceSquared(HPtr a, HPtr b);
/// `Math.Vector3.normalize`: a times 1 / |a|; NaN elements for the zero vector.
HPtr Elm_Kernel_MJS_v3normalize(HPtr a);
/// `Math.Vector3.scale`: each element of `a` times `k`.
HPtr Elm_Kernel_MJS_v3scale(double k, HPtr a);
/// `Math.Vector3.dot`: the dot product of `a` and `b`.
double Elm_Kernel_MJS_v3dot(HPtr a, HPtr b);
/// `Math.Vector3.cross`: the cross product a x b.
HPtr Elm_Kernel_MJS_v3cross(HPtr a, HPtr b);
/// `Math.Matrix4.transform`: the point `v` transformed by `m`, divided by the resulting w.
HPtr Elm_Kernel_MJS_v3mul4x4(HPtr m, HPtr v);

// Vector4

/// `Math.Vector4.vec4`: the vector (x, y, z, w).
HPtr Elm_Kernel_MJS_v4(double x, double y, double z, double w);
/// `Math.Vector4.getX`: element 0 of `a`.
double Elm_Kernel_MJS_v4getX(HPtr a);
/// `Math.Vector4.getY`: element 1 of `a`.
double Elm_Kernel_MJS_v4getY(HPtr a);
/// `Math.Vector4.getZ`: element 2 of `a`.
double Elm_Kernel_MJS_v4getZ(HPtr a);
/// `Math.Vector4.getW`: element 3 of `a`.
double Elm_Kernel_MJS_v4getW(HPtr a);
/// `Math.Vector4.setX`: `a` with element 0 replaced by `x`.
HPtr Elm_Kernel_MJS_v4setX(double x, HPtr a);
/// `Math.Vector4.setY`: `a` with element 1 replaced by `y`.
HPtr Elm_Kernel_MJS_v4setY(double y, HPtr a);
/// `Math.Vector4.setZ`: `a` with element 2 replaced by `z`.
HPtr Elm_Kernel_MJS_v4setZ(double z, HPtr a);
/// `Math.Vector4.setW`: `a` with element 3 replaced by `w`.
HPtr Elm_Kernel_MJS_v4setW(double w, HPtr a);
/// `Math.Vector4.toRecord`: `{ x, y, z, w }`, four unboxed Float slots in field-name order w, x, y, z.
HPtr Elm_Kernel_MJS_v4toRecord(HPtr a);
/// `Math.Vector4.fromRecord`: the vector of the record `{ x, y, z, w }` (slots w, x, y, z).
HPtr Elm_Kernel_MJS_v4fromRecord(HPtr r);
/// `Math.Vector4.add`: a + b, element by element.
HPtr Elm_Kernel_MJS_v4add(HPtr a, HPtr b);
/// `Math.Vector4.sub`: a - b, element by element.
HPtr Elm_Kernel_MJS_v4sub(HPtr a, HPtr b);
/// `Math.Vector4.negate`: -a.
HPtr Elm_Kernel_MJS_v4negate(HPtr a);
/// `Math.Vector4.direction`: (a - b) times 1 / |a - b|; NaN elements when a = b.
HPtr Elm_Kernel_MJS_v4direction(HPtr a, HPtr b);
/// `Math.Vector4.length`: the Euclidean length of `a`.
double Elm_Kernel_MJS_v4length(HPtr a);
/// `Math.Vector4.lengthSquared`: the squared length of `a`.
double Elm_Kernel_MJS_v4lengthSquared(HPtr a);
/// `Math.Vector4.distance`: |a - b|.
double Elm_Kernel_MJS_v4distance(HPtr a, HPtr b);
/// `Math.Vector4.distanceSquared`: |a - b|^2.
double Elm_Kernel_MJS_v4distanceSquared(HPtr a, HPtr b);
/// `Math.Vector4.normalize`: a times 1 / |a|; NaN elements for the zero vector.
HPtr Elm_Kernel_MJS_v4normalize(HPtr a);
/// `Math.Vector4.scale`: each element of `a` times `k`.
HPtr Elm_Kernel_MJS_v4scale(double k, HPtr a);
/// `Math.Vector4.dot`: the dot product of `a` and `b`.
double Elm_Kernel_MJS_v4dot(HPtr a, HPtr b);

// Matrix4

/// `Math.Matrix4.identity`: a new identity matrix (each call allocates one).
HPtr Elm_Kernel_MJS_m4x4identity();
/// `Math.Matrix4.inverse`: `Just` the inverse of `m` (a NaN determinant gives `Just` of NaNs), or
/// `Nothing` when the determinant is 0 or -0.
HPtr Elm_Kernel_MJS_m4x4inverse(HPtr m);
/// `Math.Matrix4.inverseOrthonormal`: the inverse of an orthonormal `m` (transpose, translation negated).
HPtr Elm_Kernel_MJS_m4x4inverseOrthonormal(HPtr m);
/// `Math.Matrix4.makeFrustum`: the frustum projection matrix.
HPtr Elm_Kernel_MJS_m4x4makeFrustum(double left, double right, double bottom, double top, double znear,
                                    double zfar);
/// `Math.Matrix4.makePerspective`: the perspective projection matrix of `fovy` degrees (tan: may differ
/// from node in the last bit).
HPtr Elm_Kernel_MJS_m4x4makePerspective(double fovy, double aspect, double znear, double zfar);
/// `Math.Matrix4.makeOrtho`: the orthographic projection matrix.
HPtr Elm_Kernel_MJS_m4x4makeOrtho(double left, double right, double bottom, double top, double znear,
                                  double zfar);
/// `Math.Matrix4.makeOrtho2D`: `makeOrtho left right bottom top -1 1`.
HPtr Elm_Kernel_MJS_m4x4makeOrtho2D(double left, double right, double bottom, double top);
/// `Math.Matrix4.mul`: the product a b.
HPtr Elm_Kernel_MJS_m4x4mul(HPtr a, HPtr b);
/// `Math.Matrix4.mulAffine`: the product a b of two affine matrices (last row taken as 0 0 0 1).
HPtr Elm_Kernel_MJS_m4x4mulAffine(HPtr a, HPtr b);
/// `Math.Matrix4.makeRotate`: the rotation by `angle` radians about `axis` (sin, cos: may differ from
/// node in the last bit).
HPtr Elm_Kernel_MJS_m4x4makeRotate(double angle, HPtr axis);
/// `Math.Matrix4.rotate`: `m` times the rotation by `angle` about `axis` (sin, cos).
HPtr Elm_Kernel_MJS_m4x4rotate(double angle, HPtr axis, HPtr m);
/// `Math.Matrix4.makeScale3`: the scaling matrix of x, y, z.
HPtr Elm_Kernel_MJS_m4x4makeScale3(double x, double y, double z);
/// `Math.Matrix4.makeScale`: the scaling matrix of the elements of `v`.
HPtr Elm_Kernel_MJS_m4x4makeScale(HPtr v);
/// `Math.Matrix4.scale3`: `m` with its first three columns scaled by x, y, z.
HPtr Elm_Kernel_MJS_m4x4scale3(double x, double y, double z, HPtr m);
/// `Math.Matrix4.scale`: `m` with its first three columns scaled by the elements of `v`.
HPtr Elm_Kernel_MJS_m4x4scale(HPtr v, HPtr m);
/// `Math.Matrix4.makeTranslate3`: the translation matrix of x, y, z.
HPtr Elm_Kernel_MJS_m4x4makeTranslate3(double x, double y, double z);
/// `Math.Matrix4.makeTranslate`: the translation matrix of the elements of `v`.
HPtr Elm_Kernel_MJS_m4x4makeTranslate(HPtr v);
/// `Math.Matrix4.translate3`: `m` times the translation matrix of x, y, z.
HPtr Elm_Kernel_MJS_m4x4translate3(double x, double y, double z, HPtr m);
/// `Math.Matrix4.translate`: `m` times the translation matrix of the elements of `v`.
HPtr Elm_Kernel_MJS_m4x4translate(HPtr v, HPtr m);
/// `Math.Matrix4.makeLookAt`: the view matrix of a camera at `eye` looking at `center` with `up`.
HPtr Elm_Kernel_MJS_m4x4makeLookAt(HPtr eye, HPtr center, HPtr up);
/// `Math.Matrix4.transpose`: the transpose of `m`.
HPtr Elm_Kernel_MJS_m4x4transpose(HPtr m);
/// `Math.Matrix4.makeBasis`: the matrix whose first three columns are vx, vy, vz.
HPtr Elm_Kernel_MJS_m4x4makeBasis(HPtr vx, HPtr vy, HPtr vz);
/// `Math.Matrix4.toRecord`: the 16-Float record `{ m11, m21, ..., m44 }`, slots in field-name order
/// (slot 4*(r-1) + (c-1) is m_rc, the transpose of the storage order).
HPtr Elm_Kernel_MJS_m4x4toRecord(HPtr m);
/// `Math.Matrix4.fromRecord`: the matrix of that record (a boxed Float slot is read too).
HPtr Elm_Kernel_MJS_m4x4fromRecord(HPtr r);


// ===== WebGL, Texture (elm-explorations/webgl) =====
//
// webgl/WebGLExports.cpp and webgl/TextureExports.cpp, the kernels of elm-explorations/webgl 1.1.3
// (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2). Nothing renders natively or on the
// JVM: shaders and entities are ordinary values that no kernel reads back, `toHtml` is an empty `canvas`
// element with the caller's facts, and `Texture.load` fails with `LoadError`.

/// `Elm.Kernel.WebGL.shader src attributes uniforms`, the call monomorphization makes of a `[glsl| |]`
/// literal (no Elm source names it): a ctor-0 Custom of the three arguments as boxed fields, the GLSL text
/// and the Lists of attribute and uniform names. Three parameters, the reference's type (no alias, MONO_037).
HPtr Elm_Kernel_WebGL_shader(HPtr src, HPtr attributes, HPtr uniforms);
/// `WebGL.entityWith settings vert frag mesh uniforms`: a ctor-0 Custom of the five arguments as boxed
/// fields. Five parameters, the arity of the alias's annotation.
HPtr Elm_Kernel_WebGL_entity(HPtr settings, HPtr vert, HPtr frag, HPtr mesh, HPtr uniforms);
/// `WebGL.toHtmlWith options attributes entities`: `VirtualDom.node "canvas" attributes []`; the options
/// and entities are not read.
HPtr Elm_Kernel_WebGL_toHtml(HPtr options, HPtr factList, HPtr entities);
/// The enable kernels of `WebGL.Internal.enableOption` and `enableSetting`: each returns unit and reads
/// nothing. Only the package's JS kernel calls those functions; they are defined so every kernel links.
HPtr Elm_Kernel_WebGL_enableAlpha(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enableDepth(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enableStencil(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enableAntialias(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enableClearColor(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enablePreserveDrawingBuffer(HPtr ctx, HPtr option);
HPtr Elm_Kernel_WebGL_enableBlend(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableDepthTest(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableStencilTest(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableScissor(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableColorMask(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableCullFace(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enablePolygonOffset(HPtr cache, HPtr setting);
HPtr Elm_Kernel_WebGL_enableSampleCoverage(HPtr cache, HPtr setting);
/// `enableSampleAlphaToCoverage cache`: one parameter, as the package calls it.
HPtr Elm_Kernel_WebGL_enableSampleAlphaToCoverage(HPtr cache);

/// `WebGL.Texture.loadWith`'s `load mag min hor vert flipY url`: a Task that fails with `LoadError` (the
/// nullary constructor's constant, HEAP_044) and does no IO.
HPtr Elm_Kernel_Texture_load(int64_t mag, int64_t min, int64_t hor, int64_t vert, HPtr flipY, HPtr url);
/// `WebGL.Texture.size`: unreachable, since no `Texture` value exists natively; ends the program with
/// `unsupportedNatively("WebGL.Texture.size")`.
HPtr Elm_Kernel_Texture_size(HPtr texture);


// ===== Test, HtmlAsJson (elm-explorations/test) =====
//
// test/TestExports.cpp and test/HtmlAsJsonExports.cpp, the kernels of elm-explorations/test 2.2.1
// (plans/eco-0.3.0-elm-explorations-05-test-kernels.md).

/// `Test.Runner.runThunk`: `Ok (thunk ())`. Nothing is caught natively: a crash inside the thunk ends the
/// process (decision D8; the JVM twin catches, ruling M1). The thunk's result must be boxed (it is a
/// `List Expectation` at the one call site); an unboxed result aborts rather than box it.
HPtr Elm_Kernel_Test_runThunk(HPtr thunk);

/// `Test.Html.Internal.Inert.toJson`: a new Json.Value tree in the shape of elm/virtual-dom's JavaScript
/// node objects, which `Test.Html`'s decoders read (HtmlAsJsonExports.cpp's header has the shape).
HPtr Elm_Kernel_HtmlAsJson_toJson(HPtr html);
/// `Test.Html.Internal.Inert.attributeToJson`: {"$":tag, "n":key, "o":value} for one fact.
HPtr Elm_Kernel_HtmlAsJson_attributeToJson(HPtr attribute);
/// `Test.Html.Internal.Inert.eventDecoder`: the identity (the handler is stored as itself).
HPtr Elm_Kernel_HtmlAsJson_eventHandler(HPtr event);
/// `Test.Html.Internal.Inert.taggerFunction tagger value`: the tagger (stored as itself) applied to `value`.
/// Two parameters: `taggerFunction tagger = ...taggerFunction tagger` is no alias, so the arity is that of
/// the reference's type `Tagger -> (a -> msg)` (MONO_037).
HPtr Elm_Kernel_HtmlAsJson_taggerFunction(HPtr tagger, HPtr value);


// ===== Markdown (elm-explorations/markdown) =====
//
// markdown/MarkdownExports.cpp, the kernel of elm-explorations/markdown 1.0.0
// (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md); the parse is markdown/MarkdownTree.cpp over the
// vendored md4c.

/// `Markdown.toHtmlWith options attrs markdown`: an ordinary virtual-dom node, `Element "div"` with the
/// caller's facts as given and children built from the parse (Element and Text nodes, the shapes of the
/// package's `marked`; elm-divergence.md lists where they differ). `options` is the `Options` record (fields
/// by index in alphabetical order: defaultHighlighting, read and ignored; githubFlavored, a Maybe of the
/// record { breaks, tables }; sanitize; smartypants). Three parameters, the arity of the alias's annotation
/// `Options -> List (Attribute msg) -> String -> Html msg` (MONO_037).
HPtr Elm_Kernel_Markdown_toHtml(HPtr options, HPtr factList, HPtr markdown);


// ===== Benchmark (elm-explorations/benchmark) =====
//
// benchmark/BenchmarkExports.cpp, the kernel of elm-explorations/benchmark 1.0.2
// (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md).

/// `Benchmark.LowLevel.operation`: returns its argument; an `Operation` is the `() -> a` closure itself.
HPtr Elm_Kernel_Benchmark_operation(HPtr thunk);
/// `Benchmark.LowLevel.sample n op`: a Binding Task that, each time it runs, applies `op` to `()` n times
/// between two `steady_clock` reads and succeeds with the elapsed milliseconds as an unboxed Float. Nothing
/// is caught: a crash in `op` ends the process. Two parameters, the Int raw: `sample` has no alias, so the
/// arity is that of the reference's type `Int -> Operation -> Task Error Float` (MONO_037).
HPtr Elm_Kernel_Benchmark_sample(int64_t n, HPtr operation);

} // extern "C"

#endif // ELM_EXPLORATIONS_KERNEL_EXPORTS_H
