//===- ExplorationsKernelExports.h - C-linkage kernels of elm-explorations -===//
//
// The compiler's native code calls a kernel function by symbol name, with no C++ type checking in between, so each one
// needs C linkage and one fixed name and signature. This header declares them for the kernels of the elm-explorations
// packages: linear-algebra (module MJS), webgl (WebGL and Texture), test (Test and HtmlAsJson), markdown (Markdown)
// and benchmark (Benchmark).
//
// The JavaScript and JVM outputs do not call these functions: they have kernels of their own. The definitions are in
// each module's `<Module>Exports.cpp`, in the folder of its package.
//
// How values are passed, and what a C++ caller must observe, is as `KernelExports.h` describes for the kernels of the
// elm packages. In short, an Int is an `int64_t`, a Float is a `double`, and every other value here, a Bool included,
// is an `HPtr`. No function here takes or returns a Char.
//
// Names. The kernel function `Module.fn` is the symbol Elm_Kernel_ followed by `Module_fn`. The kernels of the elm
// packages have the same prefix, so a module here must not have the name of a module there.
// `test/scripts/check-kernel-homes.sh` checks this.
//
// Parameters. Most kernels have an alias in their package: an Elm definition that is nothing but the kernel's name,
// as `Math.Vector2.getX` is `Elm.Kernel.MJS.v2getX`. The number of C parameters is then the number of arrows in the
// alias's type annotation, leaving out those inside the type of an argument. For a kernel without an alias, the
// arrows are those in the type the kernel has where the package names it. There can be more of them than arguments
// written there: see `HtmlAsJson.taggerFunction` below.
//
// Linking. Each module is a static library, `ElmExplorations_<Module>`. The build generates the JIT's symbol table
// from the same libraries. `elm-explorations-kernel/README.md` lists the steps for adding a kernel function. The
// sections below are in the order of the packages above.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_EXPLORATIONS_KERNEL_EXPORTS_H
#define ELM_EXPLORATIONS_KERNEL_EXPORTS_H

#include <cstdint>
#include "KernelExports.h" // HPtr

extern "C" {

// ===== MJS (elm-explorations/linear-algebra) =====
//
// Vectors and matrices, for linear-algebra 1.0.3. A Vec2, Vec3 or Vec4 is a tensor, a heap object that holds its
// numbers inline, with 2, 3 or 4 Float elements in the order x, y, z, w. A Mat4 is a tensor of shape [4,4] that holds
// the matrix column by column: the element in row r and column c, both counted from 1, is at index 4*(c-1) + (r-1).
// Read as a row-major tensor, it is therefore the transpose of the matrix.
//
// The functions follow the formulas of the package's JavaScript kernel in the same order of operations, without fused
// multiply-adds, so that the results equal JavaScript's to the last bit. The three that call the C++ library's tan,
// sin or cos can give other results; their comments say so.
//
// A function that returns a vector or a matrix returns a new one and leaves its arguments unchanged. The functions
// that return a `double` allocate nothing.
//
// A record whose fields are all Floats holds them in the order of their names, so `{ x, y, z, w }` has the slots
// w, x, y, z. The `toRecord` functions store the Floats raw. The `fromRecord` functions accept a boxed Float in a slot
// as well.
//
// Unless a comment names another, the Elm function is the one in `Math.Vector2`, `Math.Vector3`, `Math.Vector4` or
// `Math.Matrix4` with the name that follows `v2`, `v3`, `v4` or `m4x4`.

// Vector2

/// Returns the vector (`x`, `y`). It is `Math.Vector2.vec2`.
HPtr Elm_Kernel_MJS_v2(double x, double y);
/// Returns the x element of `a`.
double Elm_Kernel_MJS_v2getX(HPtr a);
/// Returns the y element of `a`.
double Elm_Kernel_MJS_v2getY(HPtr a);
/// Returns a copy of `a` with `x` as its x element.
HPtr Elm_Kernel_MJS_v2setX(double x, HPtr a);
/// Returns a copy of `a` with `y` as its y element.
HPtr Elm_Kernel_MJS_v2setY(double y, HPtr a);
/// Returns the elements of `a` as a record `{ x, y }`, whose slots are x, y.
HPtr Elm_Kernel_MJS_v2toRecord(HPtr a);
/// Returns the vector with the elements of the record `r`, a `{ x, y }` whose slots are x, y.
HPtr Elm_Kernel_MJS_v2fromRecord(HPtr r);
/// Returns `a + b`, element by element.
HPtr Elm_Kernel_MJS_v2add(HPtr a, HPtr b);
/// Returns `a - b`, element by element.
HPtr Elm_Kernel_MJS_v2sub(HPtr a, HPtr b);
/// Returns `a` with the sign of each element changed.
HPtr Elm_Kernel_MJS_v2negate(HPtr a);
/// Returns `a - b` multiplied by 1 / |a - b|: the unit vector that points from `b` to `a`. The elements are NaN when
/// `a` equals `b`.
HPtr Elm_Kernel_MJS_v2direction(HPtr a, HPtr b);
/// Returns the length of `a`, sqrt(x*x + y*y).
double Elm_Kernel_MJS_v2length(HPtr a);
/// Returns the square of the length of `a`, x*x + y*y.
double Elm_Kernel_MJS_v2lengthSquared(HPtr a);
/// Returns the length of `a - b`.
double Elm_Kernel_MJS_v2distance(HPtr a, HPtr b);
/// Returns the square of the length of `a - b`.
double Elm_Kernel_MJS_v2distanceSquared(HPtr a, HPtr b);
/// Returns `a` multiplied by 1 / |a|: the unit vector in the direction of `a`. The elements are NaN when `a` is the
/// zero vector.
HPtr Elm_Kernel_MJS_v2normalize(HPtr a);
/// Returns `a` with each element multiplied by `k`.
HPtr Elm_Kernel_MJS_v2scale(double k, HPtr a);
/// Returns the dot product of `a` and `b`, a.x*b.x + a.y*b.y.
double Elm_Kernel_MJS_v2dot(HPtr a, HPtr b);

// Vector3

/// Returns the vector (`x`, `y`, `z`). It is `Math.Vector3.vec3`, and `i`, `j` and `k` call it too.
HPtr Elm_Kernel_MJS_v3(double x, double y, double z);
/// Returns the x element of `a`.
double Elm_Kernel_MJS_v3getX(HPtr a);
/// Returns the y element of `a`.
double Elm_Kernel_MJS_v3getY(HPtr a);
/// Returns the z element of `a`.
double Elm_Kernel_MJS_v3getZ(HPtr a);
/// Returns a copy of `a` with `x` as its x element.
HPtr Elm_Kernel_MJS_v3setX(double x, HPtr a);
/// Returns a copy of `a` with `y` as its y element.
HPtr Elm_Kernel_MJS_v3setY(double y, HPtr a);
/// Returns a copy of `a` with `z` as its z element.
HPtr Elm_Kernel_MJS_v3setZ(double z, HPtr a);
/// Returns the elements of `a` as a record `{ x, y, z }`, whose slots are x, y, z.
HPtr Elm_Kernel_MJS_v3toRecord(HPtr a);
/// Returns the vector with the elements of the record `r`, a `{ x, y, z }` whose slots are x, y, z.
HPtr Elm_Kernel_MJS_v3fromRecord(HPtr r);
/// Returns `a + b`, element by element.
HPtr Elm_Kernel_MJS_v3add(HPtr a, HPtr b);
/// Returns `a - b`, element by element.
HPtr Elm_Kernel_MJS_v3sub(HPtr a, HPtr b);
/// Returns `a` with the sign of each element changed.
HPtr Elm_Kernel_MJS_v3negate(HPtr a);
/// Returns `a - b` multiplied by 1 / |a - b|: the unit vector that points from `b` to `a`. The elements are NaN when
/// `a` equals `b`.
HPtr Elm_Kernel_MJS_v3direction(HPtr a, HPtr b);
/// Returns the length of `a`, sqrt(x*x + y*y + z*z).
double Elm_Kernel_MJS_v3length(HPtr a);
/// Returns the square of the length of `a`, x*x + y*y + z*z.
double Elm_Kernel_MJS_v3lengthSquared(HPtr a);
/// Returns the length of `a - b`.
double Elm_Kernel_MJS_v3distance(HPtr a, HPtr b);
/// Returns the square of the length of `a - b`.
double Elm_Kernel_MJS_v3distanceSquared(HPtr a, HPtr b);
/// Returns `a` multiplied by 1 / |a|: the unit vector in the direction of `a`. The elements are NaN when `a` is the
/// zero vector.
HPtr Elm_Kernel_MJS_v3normalize(HPtr a);
/// Returns `a` with each element multiplied by `k`.
HPtr Elm_Kernel_MJS_v3scale(double k, HPtr a);
/// Returns the dot product of `a` and `b`, a.x*b.x + a.y*b.y + a.z*b.z.
double Elm_Kernel_MJS_v3dot(HPtr a, HPtr b);
/// Returns the cross product of `a` and `b`, in that order.
HPtr Elm_Kernel_MJS_v3cross(HPtr a, HPtr b);
/// Returns the point `v` transformed by `m`: the product of `m` and (x, y, z, 1), with its first three elements
/// divided by the fourth. The elements are infinite or NaN when the fourth is 0. It is `Math.Matrix4.transform`.
HPtr Elm_Kernel_MJS_v3mul4x4(HPtr m, HPtr v);

// Vector4

/// Returns the vector (`x`, `y`, `z`, `w`). It is `Math.Vector4.vec4`.
HPtr Elm_Kernel_MJS_v4(double x, double y, double z, double w);
/// Returns the x element of `a`.
double Elm_Kernel_MJS_v4getX(HPtr a);
/// Returns the y element of `a`.
double Elm_Kernel_MJS_v4getY(HPtr a);
/// Returns the z element of `a`.
double Elm_Kernel_MJS_v4getZ(HPtr a);
/// Returns the w element of `a`.
double Elm_Kernel_MJS_v4getW(HPtr a);
/// Returns a copy of `a` with `x` as its x element.
HPtr Elm_Kernel_MJS_v4setX(double x, HPtr a);
/// Returns a copy of `a` with `y` as its y element.
HPtr Elm_Kernel_MJS_v4setY(double y, HPtr a);
/// Returns a copy of `a` with `z` as its z element.
HPtr Elm_Kernel_MJS_v4setZ(double z, HPtr a);
/// Returns a copy of `a` with `w` as its w element.
HPtr Elm_Kernel_MJS_v4setW(double w, HPtr a);
/// Returns the elements of `a` as a record `{ x, y, z, w }`, whose slots are w, x, y, z.
HPtr Elm_Kernel_MJS_v4toRecord(HPtr a);
/// Returns the vector with the elements of the record `r`, a `{ x, y, z, w }` whose slots are w, x, y, z.
HPtr Elm_Kernel_MJS_v4fromRecord(HPtr r);
/// Returns `a + b`, element by element.
HPtr Elm_Kernel_MJS_v4add(HPtr a, HPtr b);
/// Returns `a - b`, element by element.
HPtr Elm_Kernel_MJS_v4sub(HPtr a, HPtr b);
/// Returns `a` with the sign of each element changed.
HPtr Elm_Kernel_MJS_v4negate(HPtr a);
/// Returns `a - b` multiplied by 1 / |a - b|: the unit vector that points from `b` to `a`. The elements are NaN when
/// `a` equals `b`.
HPtr Elm_Kernel_MJS_v4direction(HPtr a, HPtr b);
/// Returns the length of `a`, sqrt(x*x + y*y + z*z + w*w).
double Elm_Kernel_MJS_v4length(HPtr a);
/// Returns the square of the length of `a`, x*x + y*y + z*z + w*w.
double Elm_Kernel_MJS_v4lengthSquared(HPtr a);
/// Returns the length of `a - b`.
double Elm_Kernel_MJS_v4distance(HPtr a, HPtr b);
/// Returns the square of the length of `a - b`.
double Elm_Kernel_MJS_v4distanceSquared(HPtr a, HPtr b);
/// Returns `a` multiplied by 1 / |a|: the unit vector in the direction of `a`. The elements are NaN when `a` is the
/// zero vector.
HPtr Elm_Kernel_MJS_v4normalize(HPtr a);
/// Returns `a` with each element multiplied by `k`.
HPtr Elm_Kernel_MJS_v4scale(double k, HPtr a);
/// Returns the dot product of `a` and `b`, a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w.
double Elm_Kernel_MJS_v4dot(HPtr a, HPtr b);

// Matrix4

/// Returns a new identity matrix.
HPtr Elm_Kernel_MJS_m4x4identity();
/// Returns `Just` the inverse of `m`, or `Nothing` when the determinant, as computed, is 0 or -0. A NaN determinant
/// gives `Just` a matrix of NaNs.
HPtr Elm_Kernel_MJS_m4x4inverse(HPtr m);
/// Returns the inverse of `m`, which must be a rotation or reflection followed by a translation: its upper left 3x3
/// part must be orthonormal and its last row 0, 0, 0, 1. This is not checked. For another matrix the result is in
/// general not the inverse.
///
/// The 3x3 part of the result is the transpose of that of `m`. Its translation is that transpose applied to the
/// translation of `m`, negated.
HPtr Elm_Kernel_MJS_m4x4inverseOrthonormal(HPtr m);
/// Returns the perspective projection of a frustum, for a viewer at the origin who looks along the negative z axis.
/// `left`, `right`, `bottom` and `top` are the edges of the frustum on the near plane. `znear` and `zfar` are the
/// distances of the near and far planes, whose points get the depths -1 and 1. Elements are infinite or NaN when two
/// opposite planes coincide.
HPtr Elm_Kernel_MJS_m4x4makeFrustum(double left, double right, double bottom, double top, double znear,
                                    double zfar);
/// Returns the projection `makeFrustum` gives for a frustum centred on the z axis. `fovy` is the whole vertical angle
/// of view in degrees, and `aspect` is the width divided by the height. It calls tan, so the result can differ from
/// JavaScript's.
HPtr Elm_Kernel_MJS_m4x4makePerspective(double fovy, double aspect, double znear, double zfar);
/// Returns the orthographic projection of the box between the given planes, for a viewer who looks along the negative
/// z axis. The arguments are as for `makeFrustum`, except that the box has the same edges at every depth.
HPtr Elm_Kernel_MJS_m4x4makeOrtho(double left, double right, double bottom, double top, double znear,
                                  double zfar);
/// Returns the result of `makeOrtho` with a `znear` of -1 and a `zfar` of 1.
HPtr Elm_Kernel_MJS_m4x4makeOrtho2D(double left, double right, double bottom, double top);
/// Returns the matrix product `a b`, which transforms by `b` first and then by `a`.
HPtr Elm_Kernel_MJS_m4x4mul(HPtr a, HPtr b);
/// Returns the matrix product `a b` of two affine matrices, those whose last row is 0, 0, 0, 1. The last rows are not
/// used: they are taken to be that, and the result has the same one.
HPtr Elm_Kernel_MJS_m4x4mulAffine(HPtr a, HPtr b);
/// Returns the rotation by `angle` radians about `axis`, a Vec3 of any length but 0. The rotation is counterclockwise
/// for a viewer towards whom `axis` points, in right-handed coordinates. A zero `axis` gives NaNs. It calls sin and
/// cos, so the result can differ from JavaScript's.
HPtr Elm_Kernel_MJS_m4x4makeRotate(double angle, HPtr axis);
/// Returns `m` multiplied on the right by the rotation that `makeRotate` describes, so that the rotation applies
/// before `m`. It calls sin and cos, so the result can differ from JavaScript's.
HPtr Elm_Kernel_MJS_m4x4rotate(double angle, HPtr axis, HPtr m);
/// Returns the matrix that scales by `x`, `y` and `z` along the three axes.
HPtr Elm_Kernel_MJS_m4x4makeScale3(double x, double y, double z);
/// Returns the matrix that scales by the elements of the Vec3 `v` along the three axes.
HPtr Elm_Kernel_MJS_m4x4makeScale(HPtr v);
/// Returns `m` with its first three columns multiplied by `x`, `y` and `z`, so that the scaling applies before `m`.
HPtr Elm_Kernel_MJS_m4x4scale3(double x, double y, double z, HPtr m);
/// Returns `m` with its first three columns multiplied by the elements of the Vec3 `v`, so that the scaling applies
/// before `m`.
HPtr Elm_Kernel_MJS_m4x4scale(HPtr v, HPtr m);
/// Returns the matrix that translates by (`x`, `y`, `z`).
HPtr Elm_Kernel_MJS_m4x4makeTranslate3(double x, double y, double z);
/// Returns the matrix that translates by the Vec3 `v`.
HPtr Elm_Kernel_MJS_m4x4makeTranslate(HPtr v);
/// Returns `m` multiplied on the right by the translation by (`x`, `y`, `z`), so that the translation applies before
/// `m`.
HPtr Elm_Kernel_MJS_m4x4translate3(double x, double y, double z, HPtr m);
/// Returns `m` multiplied on the right by the translation by the Vec3 `v`, so that the translation applies before
/// `m`.
HPtr Elm_Kernel_MJS_m4x4translate(HPtr v, HPtr m);
/// Returns the view matrix of a camera at the point `eye` that looks at the point `center`: it moves `eye` to the
/// origin and turns the direction of view to the negative z axis. `up` is the direction that is to appear upwards. It
/// need not be perpendicular to the direction of view, but must not be parallel to it. NaNs result when `eye` equals
/// `center`, and when `up` is zero.
HPtr Elm_Kernel_MJS_m4x4makeLookAt(HPtr eye, HPtr center, HPtr up);
/// Returns the transpose of `m`.
HPtr Elm_Kernel_MJS_m4x4transpose(HPtr m);
/// Returns the matrix whose first three columns are the Vec3s `vx`, `vy` and `vz`, each with 0 below it, and whose
/// last column is 0, 0, 0, 1.
HPtr Elm_Kernel_MJS_m4x4makeBasis(HPtr vx, HPtr vy, HPtr vz);
/// Returns the elements of `m` as a record of 16 Floats, where the field `m23` is the element in row 2 and column 3.
/// The slots are m11, m12, m13, m14, m21 and so on, row by row, which is the transpose of the order in `m`.
HPtr Elm_Kernel_MJS_m4x4toRecord(HPtr m);
/// Returns the matrix with the elements of the record `r`, which is laid out as `toRecord` describes.
HPtr Elm_Kernel_MJS_m4x4fromRecord(HPtr r);


// ===== WebGL, Texture (elm-explorations/webgl) =====
//
// The kernels of webgl 1.1.3. Nothing is drawn natively: a program that uses WebGL compiles and runs, and its shaders
// and entities are ordinary values that no kernel of this package reads back.

/// Returns a `Shader` that holds the GLSL text `src` and the Lists of names `attributes` and `uniforms`: a Custom of
/// constructor 0 with the three as boxed fields, in that order. No Elm source names this kernel. In a native build,
/// the compiler turns each `[glsl| |]` literal into a call of it.
HPtr Elm_Kernel_WebGL_shader(HPtr src, HPtr attributes, HPtr uniforms);
/// Returns an `Entity` that holds the five arguments: a Custom of constructor 0 with them as boxed fields, in the
/// order given. It is `WebGL.entityWith`.
HPtr Elm_Kernel_WebGL_entity(HPtr settings, HPtr vert, HPtr frag, HPtr mesh, HPtr uniforms);
/// Returns an empty `canvas` element with the attributes in the List `factList`, as `VirtualDom.node "canvas"` makes
/// it. `options` and `entities` are not read. It is the kernel of `WebGL.toHtmlWith`.
HPtr Elm_Kernel_WebGL_toHtml(HPtr options, HPtr factList, HPtr entities);

// The functions below stand for the kernels that turn on an option of the canvas or a setting of the drawing state.
// In the package they are called by `WebGL.Internal.enableOption` and `enableSetting`, which only its JavaScript
// kernel calls. They are defined so that every kernel the package names links. Each ignores its arguments, allocates
// nothing and returns `()`.

/// Does nothing and returns `()`. It stands for the option `Alpha`.
HPtr Elm_Kernel_WebGL_enableAlpha(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the option `Depth`.
HPtr Elm_Kernel_WebGL_enableDepth(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the option `Stencil`.
HPtr Elm_Kernel_WebGL_enableStencil(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the option `Antialias`.
HPtr Elm_Kernel_WebGL_enableAntialias(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the option `ClearColor`.
HPtr Elm_Kernel_WebGL_enableClearColor(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the option `PreserveDrawingBuffer`.
HPtr Elm_Kernel_WebGL_enablePreserveDrawingBuffer(HPtr ctx, HPtr option);
/// Does nothing and returns `()`. It stands for the setting `Blend`.
HPtr Elm_Kernel_WebGL_enableBlend(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `DepthTest`.
HPtr Elm_Kernel_WebGL_enableDepthTest(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `StencilTest`.
HPtr Elm_Kernel_WebGL_enableStencilTest(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `Scissor`.
HPtr Elm_Kernel_WebGL_enableScissor(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `ColorMask`.
HPtr Elm_Kernel_WebGL_enableColorMask(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `CullFace`.
HPtr Elm_Kernel_WebGL_enableCullFace(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `PolygonOffset`.
HPtr Elm_Kernel_WebGL_enablePolygonOffset(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `SampleCoverage`.
HPtr Elm_Kernel_WebGL_enableSampleCoverage(HPtr cache, HPtr setting);
/// Does nothing and returns `()`. It stands for the setting `SampleAlphaToCoverage`, which has no values, so the
/// package passes only `cache`.
HPtr Elm_Kernel_WebGL_enableSampleAlphaToCoverage(HPtr cache);

/// Returns a Task that fails with `LoadError`. No argument is read, and nothing is loaded. It is the kernel of
/// `WebGL.Texture.loadWith`, which passes the numbers inside the options `magnify`, `minify`, `horizontalWrap` and
/// `verticalWrap` as the first four arguments.
HPtr Elm_Kernel_Texture_load(int64_t mag, int64_t min, int64_t hor, int64_t vert, HPtr flipY, HPtr url);
/// Ends the process with "WebGL.Texture.size is not supported natively" and exit status 1. A native program has no
/// `Texture` to pass, because every load fails.
HPtr Elm_Kernel_Texture_size(HPtr texture);


// ===== Test, HtmlAsJson (elm-explorations/test) =====
//
// The kernels of elm-explorations/test 2.2.1.

/// Calls `thunk` with `()` and returns `Ok` of its result. It is the kernel of `Test.Runner.runThunk`.
///
/// It never returns an `Err`: a crash inside `thunk` ends the process, because it cannot be caught natively. The
/// result of `thunk` must not be an Int, a Float or a Char; in the package it is a List. If `thunk` is a closure that
/// returns one of them raw, the process aborts before `thunk` is called.
HPtr Elm_Kernel_Test_runThunk(HPtr thunk);

/// Returns a new `Json.Value` for the node `html`, with the member names of elm/virtual-dom's JavaScript node
/// objects, which the decoders of `Test.Html` read. It is the kernel of `Test.Html.Internal.Inert.toJson`.
///
/// A text node is `{"$": 0, "a": text}`. An element is `{"$": 1, "c": tag, "d": facts, "e": children, "b": count}`,
/// with a member "f" for the namespace if it has one. A keyed element is the same with 2 as its "$", and each of its
/// children is `{"$": "#2", "a": key, "b": node}`. A node made with `Html.map` is
/// `{"$": 4, "j": function, "k": node, "b": count}`. The count is the number of nodes below the node.
///
/// The facts are one object. A property is a member under its own name. The other attributes are in objects of their
/// own, keyed by name: event handlers in "a0", styles in "a1", attributes in "a3", and attributes with a namespace,
/// as `{"f": namespace, "o": value}`, in "a4". Each of these four objects is left
/// out if it would be empty. When two facts of one kind have the same name, the later value replaces the earlier,
/// except that a String `className` property or a `class` attribute is joined to an earlier non-empty String with a
/// space.
///
/// The function given to `Html.map` is in the tree as itself, not as JSON. An event handler is in it as a
/// `VirtualDom.Handler`, with any functions that `Html.Attributes.map` applied to its attribute composed in.
HPtr Elm_Kernel_HtmlAsJson_toJson(HPtr html);
/// Returns a new `Json.Value` object for one attribute, `{"$": tag, "n": key, "o": value}`. The tag is "a0" for an
/// event handler, "a1" for a style, "a2" for a property, "a3" for an attribute and "a4" for an attribute with a
/// namespace. The value of an event handler is a `VirtualDom.Handler`, as in `toJson`. That of a property is wrapped as
/// `{"$": 0, "a": value}`, and that of an attribute with a namespace is `{"f": namespace, "o": value}`. It is the
/// kernel of `Test.Html.Internal.Inert.attributeToJson`.
HPtr Elm_Kernel_HtmlAsJson_attributeToJson(HPtr attribute);
/// Returns `event` unchanged, because `HtmlAsJson.toJson` stores a `VirtualDom.Handler` without a wrapper. It
/// allocates nothing. It is the kernel of `Test.Html.Internal.Inert.eventDecoder`.
HPtr Elm_Kernel_HtmlAsJson_eventHandler(HPtr event);
/// Returns the result of calling `tagger`, a function given to `Html.map`, with `value`. If `tagger` returns an Int, a
/// Float or a Char raw, the result is boxed, which aborts a program that was not built to allow boxes.
///
/// `Test.Html.Internal.Inert` writes `taggerFunction tagger = Elm.Kernel.HtmlAsJson.taggerFunction tagger`, which is
/// not an alias, so the parameters are those of the reference's type, `Tagger -> (a -> msg)`. For the kernel applied to
/// `tagger` alone, the compiler uses `tagger` itself and makes no call.
HPtr Elm_Kernel_HtmlAsJson_taggerFunction(HPtr tagger, HPtr value);


// ===== Markdown (elm-explorations/markdown) =====
//
// The kernel of elm-explorations/markdown 1.0.0.

/// Returns a `div` element with the attributes in the List `factList`, whose children are the elements and texts of
/// the String `markdown`, parsed as `MarkdownTree.hpp` describes. HTML tags in `markdown` become text. It is the
/// kernel of `Markdown.toHtmlWith`.
///
/// `options` is the package's `Options` record, with the slots `defaultHighlighting`, `githubFlavored`, `sanitize`
/// and `smartypants`. `githubFlavored` is a Maybe of a record with the slots `breaks` and `tables`.
/// `defaultHighlighting` has no effect.
HPtr Elm_Kernel_Markdown_toHtml(HPtr options, HPtr factList, HPtr markdown);


// ===== Benchmark (elm-explorations/benchmark) =====
//
// The kernels of elm-explorations/benchmark 1.0.2.

/// Returns `thunk` unchanged: an `Operation` is the function `() -> a` itself. It allocates nothing. It is the kernel
/// of `Benchmark.LowLevel.operation`.
HPtr Elm_Kernel_Benchmark_operation(HPtr thunk);
/// Returns a Task that measures `operation`. Each time the Task runs, it calls `operation` with `()` `n` times, or
/// not at all when `n` is 0 or less, discards the results, and succeeds with the elapsed time in milliseconds, a raw
/// Float. The time is read from a steady clock. It is the kernel of `Benchmark.LowLevel.sample`.
///
/// The Task never fails with one of the package's errors: a crash inside `operation` ends the process.
HPtr Elm_Kernel_Benchmark_sample(int64_t n, HPtr operation);

} // extern "C"

#endif // ELM_EXPLORATIONS_KERNEL_EXPORTS_H
