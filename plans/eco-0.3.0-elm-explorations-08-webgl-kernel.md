---
status: done
updated: 2026-12-16
---

# eco 0.3.0 explorations 08: the webgl kernel

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md`.

This is the outline's A5, under decision D2. It depends on 01 (folder, module list, JVM binding
rows, test projects, eco/system in `test/eco-divergence`, the kernel-wiring checklist in
`plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md`) and on 03 (the linear-algebra
kernel), because a scene's uniforms and vertices are `Vec3`/`Mat4` values and the E2E tests build
them. It adds one compiler change (W1). Nothing in the series depends on it.

> **Shaders need a compiler change (settled by master ruling U3).** D2 says the shader values are
> pure and built natively as ordinary heap values, but today no shader value can be built natively
> or on the JVM: every `[glsl| ... |]` that reaches monomorphization fails the build. The default
> engine is `EngineSolver` (`compiler/src/Compiler/Config.elm`, `Compiler.Config.default`,
> `engine = EngineSolver`). Its `translateDispatch`
> (`compiler/src/Compiler/Monomorphize/Solver/Translate.elm`) turns `TOpt.Shader` into
> `Engine.notePendingFailure (Unsupported "shader (M6)")`, which the driver reports as
> `MONOMORPHIZATION ERROR ... unsupported: shader`. The Subst engine
> (`compiler/src/Compiler/Monomorphize/Subst/Specialize.elm`) silently returns `MonoUnit`.
> webgl 1.1.3 has no other way to make a `Shader` (`type Shader attributes uniforms varyings =
> Shader`, no `unsafeShader`). Per U3 this plan makes the change (W1): both engines translate a
> shader into a call of a new kernel `Elm.Kernel.WebGL.shader`, and the tests that pin the
> rejection become ordinary tests: `test/eco-divergence/src/MonomorphizationErrorAShaderTest.elm`,
> `test/eco-divergence/src/ShaderInLambdasReturnedByCaseTest.elm`,
> `compiler/tests/SourceIR/MonoFailsCases.elm` (`unsupportedCases`),
> `compiler/tests/Compiler/PreMono/ShaderTest.elm` and
> `compiler/tests/Builder/Reporting/ExitTest.elm`.

## Goal

`elm-explorations/webgl` 1.1.3 programs compile, link and run natively and on the JVM. Shaders,
entities, settings and options are ordinary values; `WebGL.toHtml` / `toHtmlWith` build a
virtual-dom `canvas` element with the caller's attributes, which `Html.Dom.htmlToString` prints
as `<canvas ...></canvas>`; `WebGL.Texture.load` / `loadWith` fail with `LoadError`; nothing ends
the program. Real rendering is a later plan (D2). The JS target is unchanged.

## Current state

### The package

`~/.eco/0.2.0/packages/elm-explorations/webgl/1.1.3/` (BSD-3-Clause; depends on `elm/core` and
`elm/html`). Modules `WebGL`, `WebGL.Settings`, `WebGL.Settings.Blend`,
`WebGL.Settings.DepthTest`, `WebGL.Settings.StencilTest`, `WebGL.Texture`, and the unexposed
`WebGL.Internal`.

- `WebGL`: `type Mesh attributes = Mesh1 RenderInfo (List attributes) | Mesh2 ... | Mesh3 ... |
  MeshIndexed3 ...` (pure Elm); `type Shader attributes uniforms varyings = Shader`;
  `type Entity = Entity`; `entityWith = Elm.Kernel.WebGL.entity` (annotation `List Setting ->
  Shader attributes uniforms varyings -> Shader {} uniforms varyings -> Mesh attributes ->
  uniforms -> Entity`); `toHtmlWith options attributes entities = Elm.Kernel.WebGL.toHtml options
  attributes entities`.
- `WebGL.Internal`: `type Option = Alpha Bool | Depth Float | Stencil Int | Antialias |
  ClearColor Float Float Float Float | PreserveDrawingBuffer`; `type Setting = Blend Int Int Int
  Int Int Int Float Float Float Float | DepthTest Int Bool Float Float | StencilTest` (11 Ints) `|
  Scissor Int Int Int Int | ColorMask Bool Bool Bool Bool | CullFace Int | PolygonOffset Float
  Float | SampleCoverage Float Bool | SampleAlphaToCoverage`; `enableOption : () -> Option -> ()`
  and `enableSetting : () -> Setting -> ()` call the enable kernels. Only the JS kernel calls
  `enableOption` / `enableSetting` (its header imports them).
- `WebGL.Texture`: `type Texture = Texture`; `type Error = LoadError | SizeError Int Int`;
  `loadWith { magnify, minify, horizontalWrap, verticalWrap, flipY } url` calls
  `Elm.Kernel.Texture.load mag min hor vert flipY url` (the Ints inside `Resize` and `Wrap`);
  `size : Texture -> ( Int, Int )`, `size = Elm.Kernel.Texture.size`.
- `src/Elm/Kernel/WebGL.js`: `_WebGL_entity = F5(...)` returns `{ $: __0_ENTITY, __settings,
  __vert, __frag, __mesh, __uniforms }`; `_WebGL_toHtml = F3(function (options, factList,
  entities) { return __VirtualDom_custom(factList, { __entities, __cache: {}, __options },
  _WebGL_render, _WebGL_diff); })`; `_WebGL_render` creates a `canvas` and, when it has no WebGL
  context, a `div` whose `innerHTML` is `<a href="https://get.webgl.org/">Enable WebGL</a> to
  see this content!`. Each `_WebGL_enable*` mutates the GL state or the options of the current
  render and returns nothing useful.
- `src/Elm/Kernel/Texture.js`: `_Texture_load = F6(...)` returns a Scheduler binding that creates
  `new Image()`; on node, where `Image` is undefined, this throws a `ReferenceError` when the task
  runs. `_Texture_size` returns `__Utils_Tuple2(texture.__width, texture.__height)`.

### The kernel functions

19 functions (`design_docs/elm_kernel_functions.csv`: 17 `WebGL`, 2 `Texture`, all `deny-all
(not listed)`, `C++ Export` `no`). Arity is the alias annotation's, or the reference's type for a
kernel with no alias (MONO_037); ABI: Int `int64_t`, Float `double`, everything else `HPtr`,
Bool included.

| Function | Elm type at the call | Native | JVM |
|---|---|---|---|
| `WebGL.entity` | `List Setting -> Shader a u v -> Shader {} u v -> Mesh a -> u -> Entity` | Custom ctor 0, the 5 arguments as boxed fields | `Shapes.custom(0, the 5)` |
| `WebGL.toHtml` | `List Option -> List (Attribute msg) -> List Entity -> Html msg` | `Elm_Kernel_VirtualDom_node("canvas", facts, [])` | `VirtualDom.node("canvas", facts, Empty.INSTANCE)` |
| `WebGL.enableAlpha`, `enableDepth`, `enableStencil`, `enableAntialias`, `enableClearColor`, `enablePreserveDrawingBuffer` | `() -> Option -> ()` | return unit | return `Empty.INSTANCE` |
| `WebGL.enableBlend`, `enableDepthTest`, `enableStencilTest`, `enableScissor`, `enableColorMask`, `enableCullFace`, `enablePolygonOffset`, `enableSampleCoverage` | `() -> Setting -> ()` | return unit | return `Empty.INSTANCE` |
| `WebGL.enableSampleAlphaToCoverage` | `() -> ()` (one argument) | return unit | return `Empty.INSTANCE` |
| `WebGL.shader` (new, W1) | `String -> List String -> List String -> Shader a u v` | Custom ctor 0, the 3 arguments as boxed fields | `Shapes.custom(0, the 3)` |
| `Texture.load` | `Int -> Int -> Int -> Int -> Bool -> String -> Task Error Texture` | `Elm_Kernel_Scheduler_fail(LoadError)` | `Tasks.fail(LoadError)` |
| `Texture.size` | `Texture -> ( Int, Int )` | unreachable; `unsupportedNatively("WebGL.Texture.size")` | the same message and exit |

The enable kernels are reachable only from `enableOption` / `enableSetting`, which no Elm code
calls; they are implemented so that every kernel the package names links (and so the inventory
is complete).

### The compiler today

- Shaders: see the note at the top. Further sites that handle `Shader` and need no change:
  `LssInfer.elm`, `Fresh.elm`, `InlineSimplify.elm`, `AssignMVarIds.elm`,
  `NormalizeLambdaBoundaries.elm`. `TOpt.Shader Shader.Source (EverySet String Name) (EverySet
  String Name) (Meta id)` holds the source (JS-escaped; `Compiler.IR.Source.Shader.unescape` gives
  the text) and the attribute and uniform names. The JS back end emits `{ src, attributes,
  uniforms }` (`GenerateJs/Expression.elm`, the `Opt.Shader` branch, with
  `Shader.toJsStringBuilder`).
- A kernel call synthesized by monomorphization has a precedent: `Platform.leaf` for ports. In the
  Solver engine (`Translate.elm` ~1018-1038):
  `Mono.MonoVarKernel region "Elm" "Platform" "leaf" (Mono.mFunction Mono.topSynth [ Mono.MString,
  Mono.portLeafValueType ] resultType)`, called with `Mono.MonoCall region leafKernel [ nameLit,
  paramVar ] resultType Mono.defaultCallInfo`, where `nameLit = Mono.MonoLiteral (Mono.LStr
  portName) Mono.MString`. The Subst engine does the same in `Specialize.elm` (~1790), with
  `Mono.topDeclOther` in place of `Mono.topSynth`. `MonoCall` takes a `CallInfo`, and a list is
  `Mono.MonoList region items (Mono.mList Mono.MString)`.
- `Unsupported` (`Engine.Failure`) has no user other than the shader branch.
  `Builder/Reporting/Exit.elm` recognises its message prefix `"MonoSolver.unsupported: "` as a
  program condition, not a compiler bug, and `compiler/tests/Builder/Reporting/ExitTest.elm` tests
  that with the text `"MonoSolver.unsupported: shader (M6)"`. `design_docs/elm-divergence.md`
  (~262, ~485) lists GLSL shaders as unsupported natively.
- `test/scripts/cli-errors.test.js` has one shader test: an `--optimize` build to **JS** of a
  shader whose attribute no record uses (the `ShortFieldNames` fix). It does not go through
  monomorphization, so W1 does not change it.
- `Mono.MonoVarKernel Region Name Name Name MonoType` (prefix, home, name, type) calls a kernel.
- `Visibility.elm`: `kernelOwned` lists `WebGL` `Entity` and `Shader`, `WebGL.Texture` `Bigger`,
  `Resize`, `Smaller`, `Texture`, `Wrap` (and linear-algebra's types); `opaqueTypes` lists `Entity`
  and `Texture`; `functionBearingTypes` lists `Shader`. `WebGL.Texture.Error` is not listed.
  No `kernelUse` entry exists for `WebGL` or `Texture`.
- Natively, `Html.Dom.htmlToString` of a node is the C++ `HtmlWriter`; on JS, eco/system's
  `Dom.js` renders a virtual-dom custom node as `<div>` with its facts and no children.

## Corrections to the outline

1. **Shader values need a compiler change** (note at the top; ruling U3).
2. **`Texture.load` cannot be tested on JS under node**: the package kernel throws a
   `ReferenceError` (`Image` undefined) instead of failing the task. The JS target's behaviour is
   pinned as it is, in a JS-only test.
3. **`Texture.size` is unreachable natively and on the JVM** (no `Texture` value can exist), so it
   follows D9's "anything else" rule; D2's "nothing ends the program" holds for every reachable
   function.
4. **`WebGL.Texture.Error` must join `kernelOwned`**: the kernel builds `LoadError`.
5. **`LoadError` is a nullary constructor**, so natively it is the embedded constant that
   `alloc::custom(0, {}, 0)` returns (`HeapHelpers.hpp`: "a nullary constructor must have one
   representation", HEAP_044), not a heap object; on the JVM it is `NullCons.of(0)`
   (`Rt.nullCons(0)`; `Custom.java`: "Nullary constructors are NullCons or Empty.INSTANCE, never a
   Custom"), not `Shapes.custom`.

## Design

- **W1. Shaders as a kernel call**, copying the `Platform.leaf` precedent of each engine. With
  `strs = Mono.mList Mono.MString` and `t` the expression's mono type (a `Shader` type):
  `Mono.MonoCall region (Mono.MonoVarKernel region "Elm" "WebGL" "shader" (Mono.mFunction <anno>
  [ Mono.MString, strs, strs ] t)) [ Mono.MonoLiteral (Mono.LStr (Shader.unescape src))
  Mono.MString, Mono.MonoList region <attribute names as LStr literals> strs, Mono.MonoList region
  <uniform names> strs ] t Mono.defaultCallInfo`, where `<anno>` is `Mono.topSynth` in the Solver
  engine and `Mono.topDeclOther` in Subst (as each engine's `Platform.leaf`), and the names are in
  `EverySet.toList` order. `EngineDiff` (`Compiler.Config.MonoEngine`) runs both engines and fails
  unless they agree, so both must build the same call, in the same order. The
  `Unsupported "shader (M6)"` failure is removed. The JS back end is unchanged (a JS shader stays
  the object the JS kernels expect). The kernel has no alias, so its arity is its reference
  type's, 3 (MONO_037).
- **W2. Kernels as in the table.** `entity` and `shader` build ctor-0 Custom objects with boxed
  fields; no kernel ever reads them back in 0.3.0. `toHtml` ignores options and entities.
  `Texture.load` returns a failed Task (`Elm_Kernel_Scheduler_fail(LoadError)`): it does no IO,
  so KERNEL_TASK_IO_001 needs no binding. `LoadError` is the nullary constant
  `alloc::custom(0, {}, 0)` natively and `NullCons.of(0)` on the JVM (correction 5).
- **W3. Compiler tables.**
  - `kernelOwned` gains `( "elm-explorations/webgl:WebGL.Texture", "Error" )` (comment: "built by
    TextureExports.cpp as LoadError").
  - `functionBearingTypes` gains `( "elm-explorations/webgl:WebGL", "Entity" )`: an entity holds
    a mesh and uniforms of any type, closures included, that its declaration does not show.
  - `kernelUse` (01 checklist 10: building a kernel-owned type, a Task or a node is `Inspects`):
    - `transparentKernels` `( "WebGL", [ the 15 enable kernels ] )` (natively they read nothing
      and return unit) and `( "Texture", [ "size" ] )` (it never runs);
    - `inspectingKernels`, one `List.map` line per group, as the file writes them:
      `shader` `Inspects [ ( "elm-explorations/webgl:WebGL", "Shader" ) ]`;
      `entity` `Inspects [ ( "elm-explorations/webgl:WebGL", "Entity" ) ]`;
      `toHtml` `Inspects [ ( "eco/system:Html.Dom", "Fact" ), ( "eco/system:Html.Dom", "Node" ),
      ( "elm/core:Maybe", "Maybe" ), ( "elm/virtual-dom:VirtualDom", "Attribute" ),
      ( "elm/virtual-dom:VirtualDom", "Node" ) ]` (the `VirtualDom.node` set plus the facts it
      passes through);
      `( "Texture", "load" )` `Inspects [ ( "elm-explorations/webgl:WebGL.Texture", "Error" ),
      ( "elm/core:Platform", "Task" ) ]`.
  - No facts, license or types rows.
- **W4. Output on each target.** Natively and on the JVM, `htmlToString (WebGL.toHtml [ width 400,
  height 300 ] [ e ])` is `<canvas width="400" height="300"></canvas>`. On JS it is
  `<div width="400" height="300"></div>` (a custom node; eco/system's rule). This JS-vs-native
  difference is within eco, so it is pinned by two tests in `test/eco-elm-explorations`, not an
  `eco-divergence` test; the difference from Elm's browser behaviour (a live canvas) is one
  `eco-divergence` test.

## Steps

1. **Compiler (W1).**
   - `compiler/src/Compiler/Monomorphize/Solver/Translate.elm` `translateDispatch`, the
     `TOpt.Shader` branch: build the kernel call per W1; delete the failure, its "(F9)" comment
     and the sentence in the `translateDispatch` doc comment (~530) that says a shader fails the
     build.
   - `Unsupported` then has no user. Remove the constructor from `Engine.Failure` (with its doc
     text and the `renderFailure` case), the `"MonoSolver.unsupported: "` prefix and its doc in
     `Builder/Reporting/Exit.elm` (`isProgramCondition`), and the shader case of
     `compiler/tests/Builder/Reporting/ExitTest.elm`. The project removes dead code, so a
     constructor nothing builds should go; if the master prefers to keep it for future
     constructs, keep all three and change only the ExitTest text.
   - `compiler/src/Compiler/Monomorphize/Subst/Specialize.elm`: the same translation instead of
     `MonoUnit` (W1, with `Mono.topDeclOther`).
   - The compiler edits must stay buildable by stock `elm make` (Stage 1 rule): plain Elm only.
   - Check that the call's `MonoType` passes `mono.validate` and the staging passes for a kernel
     call with three arguments (MONO_037: no alias, so the reference's type decides).
   - Tests in `compiler/tests`: move the shader case out of `SourceIR/MonoFailsCases.elm`
     `unsupportedCases` (and its "Unsupported expressions" group and doc lines ~40 and ~99) into
     the passing cases; update `Compiler/PreMono/ShaderTest.elm` and the
     `LocalOpt/Typed/ShaderCoverageTest.elm` docs; add a unit test that a shader monomorphizes to a
     `MonoVarKernel "Elm" "WebGL" "shader"` call carrying the unescaped source, under both engines
     (or under `EngineDiff`).
2. **Module wiring** (01 checklist): `WebGL` and `Texture` in `ECO_EXPLORATIONS_KERNEL_MODS`;
   `elm_explorations_module(WebGL src/webgl/WebGLExports.cpp)` and
   `elm_explorations_module(Texture src/webgl/TextureExports.cpp)`; JVM row `{"Elm_Kernel_",
   "eco/kernel/explorations/webgl/", "", "", {"WebGL", "Texture"}}` before the catch-all, its
   copies in the checks, two `// MAP:` cases.
3. **Declarations** in `src/ExplorationsKernelExports.h`, sections `WebGL` and `Texture`, per the
   table (`load` is `HPtr Elm_Kernel_Texture_load(int64_t mag, int64_t min, int64_t hor, int64_t
   vert, HPtr flipY, HPtr url)`).
4. **`src/webgl/WebGLExports.cpp`**: `entity`, `shader`, the 15 enable kernels (return
   `Export::encode(Elm::alloc::unit())`, as `TimeExports.cpp` does), `toHtml`
   (`Elm_Kernel_VirtualDom_node` with the String `"canvas"` allocated and the caller's facts
   rooted across the allocation). Header comment: D2, why nothing renders.
5. **`src/webgl/TextureExports.cpp`**: `load` returns `Elm_Kernel_Scheduler_fail` of `LoadError`
   (the nullary constant of correction 5);
   `size` calls `unsupportedNatively("WebGL.Texture.size")` (`elm-kernel/src/NotSupportedNatively.hpp`).
6. **Java twins** `elm-explorations-kernel/jvm/src/eco/kernel/explorations/webgl/WebGL.java` and
   `Texture.java`, per the table, with `LoadError` as `NullCons.of(0)`; `Texture.size` prints the
   same message as `unsupportedNatively` and ends the process as `eco.kernel.elm.File` does
   (`File.unsupportedNatively(String)`, package-private in `eco.kernel.elm`, so copy its three
   lines rather than call it).
7. **Compiler tables (W3)** in `Visibility.elm`; run `python3 scripts/check-kernel-opaque.py`.
8. **CSV**: the 19 rows plus a new `Elm.Kernel.WebGL.shader` row (`Referenced From` "eco compiler
   (GLSL literals)"), each with `C++ Export` `yes`, visibility, body line, evidence.
9. **Docs**: `design_docs/elm-divergence.md`: replace the GLSL-shader entries (~262, the
   `MONOMORPHIZATION ERROR` bullet, and ~485, the table row) with "WebGL never renders;
   `Texture.load` always fails". `design_docs/theory/` has no shader text today (grep found
   none), so add a sentence where kernel-built values are described only if it fits.

## Tests

`test/eco-elm-explorations` (native JIT and AOT, JVM; `-- SKIP-JS:` with the reason where noted):

1. `WebGLSceneTest.elm` (`-- SKIP-JS: the JS target renders WebGL.toHtml as a virtual-dom
   widget, which Html.Dom prints as a div`): builds a triangle mesh of `Vec3` attributes, a vertex
   and a fragment shader with `[glsl| |]`, uniforms with a `Mat4` perspective, an entity with
   `entityWith` and several settings (`DepthTest.default`, `Blend.add`, `cullFace back`), then
   prints `htmlToString (toHtmlWith [ alpha True, depth 1, clearColor 0 0 0 1 ] [ width 400,
   height 300, style "display" "block" ] [ e ])`. CHECK: `<canvas width="400" height="300"
   style="display: block;"></canvas>` (take the exact style text from the writer).
2. `WebGLTextureLoadTest.elm` (`-- SKIP-JS: the package kernel throws a ReferenceError on node`):
   `Task.attempt` on `Texture.load "a.png"` and on `loadWith nonPowerOfTwoOptions "b.png"`; prints
   `LoadError` for each, then `after` (the program goes on).
3. `WebGLJsWidgetTest.elm` (`-- JS-ONLY:` with the reason; the JVM runner already skips
   `JS-ONLY`, `test/scripts/jvm-e2e/directives.js`): pins the JS serialisation
   `<div width="400" height="300"></div>`.

`test/elm-explorations` (all five runners, CHECK lines recorded from stock Elm):

4. `WebGLValuesTest.elm`: builds meshes (`triangles`, `indexedTriangles`, `lines`, `points`),
   settings and an entity from a shader inside a `Platform.worker`, and logs `built` plus
   `Debug.toString` of the pure values whose printing does not depend on the kernel
   (`WebGL.Settings.DepthTest.default`); never prints an `Entity` or `Shader` (their printing
   differs: JS objects vs `<internals>`-style output).

`test/eco-divergence` (native JIT and AOT, JVM):

5. `WebGLToHtmlCanvasTest.elm`: `-- DIVERGENCE: Elm renders a live WebGL canvas (or an "Enable
   WebGL" link without a context); eco renders an empty canvas element`. CHECK the canvas line.
6. `MonomorphizationErrorAShaderTest.elm` and `ShaderInLambdasReturnedByCaseTest.elm`: rewritten
   from compile errors into programs that build and use shaders; the first moves to
   `test/elm-explorations` as `ShaderLiteralTest.elm` if it no longer diverges from Elm, the
   second stays a plain compile-and-run test of shaders in lambdas returned by a `case`. Both
   programs use `[glsl| |]` without importing `WebGL`; they build only because 01 adds
   `elm-explorations/webgl` to `test/eco-divergence/elm.json`, and natively the WebGL archive is
   linked into every program. Drop their `-- COMPILE-ERROR:` and `-- DIVERGENCE:` lines.

Native and JVM share every CHECK line.

## Gates

Targeted only; each test command once, output to a file.

1. `cmake --build build --target elm-tests 2>&1 | tee /tmp/elm_tests_output.txt` (the
   compiler unit tests touched by W1).
2. `cmake --build build --target test eco-boot-native`.
3. `TEST_FILTER=WebGL cmake --build build --target full 2>&1 | tee /tmp/test_output.txt` (Stage 1
   must be rebuilt for W1; this is the filtered form CLAUDE.md documents, which rebuilds the
   compiler and runs only the matching tests; it is not the unfiltered full gate), then `TEST_FILTER=Shader cmake --build build --target check 2>&1 | tee
   /tmp/shader_output.txt`.
4. `ECO_AOT_PACKAGES="elm-explorations eco-elm-explorations eco-divergence" TEST_FILTER=WebGL
   cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/aot_output.txt` (and `Shader`).
5. `cmake --build build --target eco-jvm check-jvm`, then `TEST_FILTER=WebGL cmake --build build
   --target jvm-e2e-full 2>&1 | tee /tmp/jvm_output.txt`.
6. `TEST_FILTER=WebGL cmake --build build --target run-js-e2e 2>&1 | tee /tmp/js_output.txt`.
7. `node test/scripts/run-elm-e2e.js --project elm-explorations --filter WebGL`.
8. `python3 scripts/check-kernel-opaque.py`; `python3 scripts/explorations-kernel-inventory.py
   --allow-missing` (all 19 webgl rows present).
9. `node --test test/scripts/cli-errors.test.js 2>&1 | tee /tmp/cli_output.txt`: its only shader
   test is a JS-target `--optimize` build (no monomorphization) and should pass unchanged; run it
   as a regression check of the JS shader path.

## Unverified / risks

- **W1's mono type.** Whether a `Shader` type with phantom arguments, as the result of a kernel
  call, passes `mono.validate`, the staging annotations and the constructor-representation passes
  was not tried. `Shader` is `kernelOwned` and in `functionBearingTypes`, so the passes leave its
  representation alone.
- **Shape mismatch of dummy types.** `Entity` and `Shader` are declared with no fields but the
  kernels build Custom objects with 5 and 3 fields. kernelOwned types are never re-represented,
  and GC reads sizes from the header, but `ECO_HEAP_VALIDATE` or a JVM shape check may compare a
  Custom's field count with its declaration; check before relying on it (the validate run at the
  end of the series will show it).
- **Gate 3 uses `--target full` with `TEST_FILTER`.** That is CLAUDE.md's documented way to
  rebuild Stage 1 and run a subset; it is not the unfiltered full gate, but it does a full
  compiler rebuild. If the master reads "no full gate in a sub-plan" as covering it, use
  `cmake --build build --target eco` and then `check` with the filter (accepting that `check`
  may consume stale `.mlir` for unrelated tests).
- **A program without a webgl dependency** that contains `[glsl| |]` now references
  `Elm_Kernel_WebGL_shader`. Natively the archive is always linked, and on the JVM the class is
  in the runtime jar, so it links; whether any compiler check requires a kernel's package to be
  a dependency of the program was not traced.
- **`Debug.toString` of a Setting** (test 4) prints the Floats of `DepthTest 513 True 0 1`; the
  native and JVM printing of a whole-valued Float must match JS's `0`/`1`, or the CHECK lines
  diverge for a reason unrelated to this plan.
- **Equality and `Debug.toString`** of an `Entity` or `Shader` natively print the hidden fields;
  Elm's JS prints objects. Tests avoid printing them; a user program that does diverges.
- **Unreachable enable kernels.** They exist only for completeness; if a later rendering plan
  calls them, their unit-returning bodies must change.

## Review (2026-12-16)

Adversarial review against the tree; no code built or run.

Changed:
- The "PROBLEM FOR THE MASTER (D2)" note is replaced by the ruling (U3: the compiler change is in
  this plan, both engines, and the rejection tests become normal). The fallback scope is dropped.
- The default engine lives in `Compiler.Config.default` (`src/Compiler/Config.elm`), not in
  `Compiler.Generate.Config.default`. `EngineDiff` requires the two engines to agree.
- W1 was missing the `CallInfo` argument of `MonoCall` and the type helpers. It now copies the
  `Platform.leaf` precedent of each engine (`Mono.mFunction` with `topSynth` / `topDeclOther`,
  `Mono.MonoList` with `Mono.mList Mono.MString`, `Mono.defaultCallInfo`). The "one String
  joined by `\n`" fallback is gone.
- Step 1: `Unsupported` has no other user. The step now names everything that goes with it
  (`Engine.Failure`, the `Exit.elm` prefix, `ExitTest.elm`), plus the `translateDispatch` doc
  sentence and the Stage-1 rule.
- W2 and correction 5: `LoadError` is nullary, so it is the embedded constant natively and
  `NullCons.of(0)` on the JVM. The `BrowserExports.cpp` `NotFound` comparison was wrong:
  `NotFound` carries a String.
- W3: `shader`, `entity`, `toHtml` and `Texture.load` are `Inspects` (they build kernel-owned
  types, nodes or Tasks), with the exact keys from `Visibility.elm`. The enable kernels and
  `size` stay `Transparent`.
- Step 6: the Java `unsupportedNatively` helper is `File.unsupportedNatively`, which is
  package-private, so the step copies it.
- Step 9: the docs to change are in `design_docs/elm-divergence.md` (~262, ~485);
  `design_docs/theory/` has no shader text.
- Test 3 drops `SKIP-JVM`. Test 6 notes that it depends on 01's webgl dependency in
  eco-divergence.
- Gate 9 and its risk: `cli-errors.test.js`'s shader test targets JS, so W1 does not touch it.
- New risks: the filtered `--target full`, a shader without a webgl dependency, Float printing.

Verified: the package's types, kernel references and arities (17 + 2), the `WebGL.js` and
`Texture.js` headers and bodies, the `Visibility.elm` lists (`kernelOwned`, `opaqueTypes`,
`functionBearingTypes`; `Setting`/`Option`/`Texture.Error` absent), the `TOpt.Shader` shape, the
two engine branches, the `Platform.leaf` precedent, `Shader.unescape`/`toJsStringBuilder`, the
pinned tests and their CHECK lines, and the `alloc::custom` nullary path.

Unverified: whether the `Shader` result type with phantom arguments passes `mono.validate`, the
staging passes and the constructor-representation passes; the `ECO_HEAP_VALIDATE` and JVM shape
checks on Customs whose field count differs from the declaration; and whether `EngineDiff`
compares the lambda-set annotation (`topSynth` vs `topDeclOther`). `Platform.leaf` already
differs in the same way, so it is probably tolerated.

## Implementation notes (2026-12-16)

### What was built

- **W1, both engines.** `Solver/Translate.elm` and `Subst/Specialize.elm` each gained `shaderKernelCall`:
  `MonoCall (MonoVarKernel "Elm" "WebGL" "shader" (mFunction <anno> [MString, List String, List String] t))
  [LStr (Shader.unescape src), MonoList attribute names, MonoList uniform names] t defaultCallInfo`, names in
  `EverySet.toList` order, `t` the shader's mono type (`classifyAs tkClassMisc` / `applySubstFV`), `<anno>`
  `topSynth` / `topDeclOther`. `EngineDiff` accepts it (the unit test runs it). M16: `Unsupported` is gone
  from `Engine.Failure` with its docs and `renderFailure` case, the `"MonoSolver.unsupported: "` prefix
  from `Exit.isProgramCondition` and the docs of `toGenerateReport`, `notePendingFailure` and the
  `Translate` module doc.
- **Deviation, found by the new unit test: a missing union crashed the compiler.** With W1 alone, the
  ctor-shape pass (`Analysis.computeCtorShapesForGraph`) crashed with `Missing union for ctor shape:
  elm-explorations/webgl:WebGL.Shader` when the program's type env lacks webgl (the unit tests' mock
  interfaces; a real program with a shader and no webgl dependency), then the same for
  `Math.Vector3.Vec3` (a `vec3` attribute without linear-algebra). The type checker invents these types
  for every shader (`Type.Constrain.Common.glToType`), so `Analysis.lookupUnion` now falls back to their
  package declarations (`shaderTypeUnion`: `WebGL.Shader a u v`, `Vec2`, `Vec3`, `Vec4`, `Mat4`,
  `WebGL.Texture.Texture`, each one nullary constructor named like the type) when the env does not hold
  them. This settles the plan's risk "a program without a webgl dependency" for the compiler; such a
  program also links natively (the archive is always linked) and on the JVM (the class is in the jar),
  though no E2E test builds one (the test projects all depend on webgl).
- **Compiler tests.** New `compiler/tests/Compiler/Monomorphize/ShaderKernelCallTest.elm` (one call, source
  with newlines restored, `["position"]`, `["offset","scale"]`, three kernel parameters; under
  `EngineSolver`, `EngineSubst` and `EngineDiff`). It failed (3/3, the crash above) before the
  `lookupUnion` fallback and passed after. The shader case moved from `MonoFailsCases`
  (`unsupportedCases`, its group and docs removed) to `CovPreMonoCases` ("shader in an eta-expanded body"),
  so every standard-catalogue check now runs a shader. `ExitTest` lost its shader case; `ShaderTest` and
  `ShaderCoverageTest` docs updated. The new test was not run against the compiler before W1 (the W1 edit
  came first); the pinned E2E rejections were converted as the plan says.
- **Kernels.** `elm-explorations-kernel/src/webgl/WebGLExports.cpp` (shader, entity: ctor-0 Customs of
  boxed fields; toHtml: `VirtualDom.node "canvas"` with the facts rooted across the tag allocation; 15
  enable kernels returning unit) and `TextureExports.cpp` (load: `Scheduler.fail` of the nullary
  `alloc::custom(0, {}, 0)`; size: `unsupportedNatively("WebGL.Texture.size")`). Declarations in
  `ExplorationsKernelExports.h`; `elm_explorations_module(WebGL ...)` (PRIVATE `ElmKernel_VirtualDom`) and
  `(Texture ...)` (PRIVATE `ElmKernel_Scheduler`); `WebGL Texture` in `ECO_EXPLORATIONS_KERNEL_MODS` after
  MJS. Java twins `jvm/src/eco/kernel/explorations/webgl/WebGL.java` (`Shapes.custom`,
  `VirtualDom.node`, `Empty.INSTANCE`) and `Texture.java` (`Tasks.fail(NullCons.of(0))`; `size` copies
  `File.unsupportedNatively`'s lines). JVM row `{"Elm_Kernel_", "eco/kernel/explorations/webgl/", "", "",
  {"WebGL", "Texture"}}` before the catch-all, mirrored in `jvm-check-kernel-abi.sh` and
  `jvm-e2e/report.js`; two `// MAP:` lines and calls (`WebGL.shader`, `Texture.load`) in
  `kernel-binding.mlir`.
- **W3, Visibility.elm.** `kernelOwned` + `WebGL.Texture.Error`; `functionBearingTypes` + `Entity` (moved
  from the direct opaque list); `opaqueTypes` + `Bigger`, `Smaller` (the two lines
  `check-kernel-opaque.py` reported; it now exits 0); `transparentKernels` WebGL (15 enables) and Texture
  (`size`); `inspectingKernels` `shader`, `entity`, `toHtml`, `Texture.load` with the plan's types; the
  `kernelUse` doc no longer names WebGL among kernels without a body.
- **CSV.** The 19 rows rewritten (`yes`, verdict, types, `path:line`, evidence) and a new
  `Elm.Kernel.WebGL.shader` row (`Referenced From` "eco compiler (GLSL literals)").
- **Docs.** `design_docs/elm-divergence.md`: the GLSL rejection bullet removed from 4.4, new 4.14 (WebGL
  never renders; `Texture.load` always fails), summary row replaced. `design_docs/theory/kernels/kernels.md`:
  one sentence on kernel calls monomorphization makes (`Platform.leaf`, `WebGL.shader`).
  `elm-explorations-kernel/README.md` (a bullet on the compiler-called kernel, which the inventory does
  not count) and `LIBRARY_DEPENDENCIES.md` rows.
- **E2E tests.** `test/elm-explorations`: `WebGLValuesTest` (9 meshes of every kind, 9 settings, two
  shaders, 9 entities, a `toHtmlWith` node; prints counts and three settings) and `ShaderLiteralTest` (was
  `eco-divergence/MonomorphizationErrorAShaderTest`, deleted: it no longer diverges; adds used, unannotated
  and multi-line shaders), CHECK lines recorded from stock Elm (identical to the ones written).
  `test/eco-elm-explorations`: `WebGLSceneTest` (SKIP-JS; four canvases, the style text is
  `style="display:block;"`), `WebGLTextureLoadTest` (SKIP-JS), `WebGLJsWidgetTest` (JS-ONLY,
  `<div width="400" height="300"></div>`). `test/eco-divergence`: `WebGLToHtmlCanvasTest`;
  `ShaderInLambdasReturnedByCaseTest` is a plain run test (`testValue: 2`). `test/jvm/manifest.tsv`
  regenerated (the deleted row, the changed tier, 6 new rows).
- **Deviation in test 2.** As planned (two `Task.attempt`s in a `Cmd.batch`) the results arrived in the
  opposite order natively (`loadWith b.png` first) from the order the CHECK lines assumed; that is the
  Cmd ordering question of elm-divergence 5.10, not this plan's, so the test now runs both loads in one
  task (`Task.map2` over `Task.onError`-wrapped loads). Its failed first run is the only failure below.

### Gate results (this container, 2026-12-16; each run once unless noted)

1. `elm-tests`: 22,647 passed, 0 failed. (Before it, filtered elm-test-rs runs of the shader test files:
   7 tests, 3 failing, then 3/3 after the `lookupUnion` fallback.)
2. `cmake --build build --target test eco-boot-native`: built.
3. `TEST_FILTER=WebGL` `full`: native JIT 4 run, 3 passed, 1 failed (`WebGLTextureLoadTest`, the ordering
   above); after the rewrite `TEST_FILTER=WebGLTextureLoad` `check`: 1/1. `TEST_FILTER=Shader` `check`:
   3/3 (`ShaderInLambdasReturnedByCaseTest`, `ShaderLiteralTest`, the existing
   `TypeMismatchShaderUnderIntTest`).
4. AOT (`ECO_AOT_PACKAGES="elm-explorations eco-elm-explorations eco-divergence"`): WebGL 4/4 (1 JS-ONLY
   skip), Shader 2/2.
5. `eco-jvm`, then `check-jvm`: green (kernel table "22 modules in 3 rows, 7 elm-explorations modules in 5
   rows, three copies agree"; kernel-abi 77/77; lowering 45/45 with `kernel-binding`; fixtures 243/243).
   `jvm-e2e-full`: WebGL 4/4 (1 skip), 0 unresolved kernels; Shader 3/3.
6. `run-js-e2e`: WebGL 2/2 (2 SKIP-JS), Shader 1/1.
7. `run-elm-e2e.js --project elm-explorations --filter WebGL,Shader`: 2/2.
8. `check-kernel-opaque.py`: exit 0. `explorations-kernel-inventory.py --build build` **without**
   `--allow-missing`: exit 0; linear-algebra 86/86/86, webgl 19/19/19, test 5/5/5, markdown 1/1/1,
   benchmark 2/2/2, total 113 functions, 113 native, 113 JVM, 113 CSV rows agree.
9. `node --test test/scripts/cli-errors.test.js`: 25/25.
- Guards: `check-kernel-homes.sh` (7 explorations homes), `check-kernel-c-symbols.sh`,
  `check-kernel-abi-bool.sh`, `check-large-body-access.sh`, `check-resolve-null-guards.sh`,
  `check-static-tls.sh` (796 of 1024 B), `check-root-bounded.py`, `check-scanner-names.py`,
  `check-kernel-alias-arity.py` (426 aliases, 0 disagreements): all exit 0.

### Unverified

- `ECO_HEAP_VALIDATE` on Customs whose field count (3, 5) differs from the field-less declarations of
  `Shader` and `Entity` (the end-of-series `build-validate` run shows it); the JVM E2E ran them with no
  shape complaint.
- Stage 2 (`eco-boot`, `--optimize` self-compile) and `bootstrap`: owed at the end of the series (no
  `Debug` was added to `compiler/src`).
- The enable kernels and `Texture.size` are never reached by a test (no Elm code calls them natively).
- A program with a shader and no webgl / linear-algebra dependency: covered in the unit tests (mock
  interfaces), not by an E2E program.

