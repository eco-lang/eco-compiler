---
status: partial
updated: 2026-12-16
remaining: "the release-preset (-march=x86-64-v3) run of MJSKernel and the LinearAlgebra E2E filter (no musl toolchain in this container; FMA evidence from a scratch -march=x86-64-v3 build instead); macOS arm64 and clang-cl builds not tried"
---

# eco 0.3.0 explorations 03: linear-algebra on Tensor

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline A1 = B2, decision D6).

**Depends on:**
- 01 (kernel folder and wiring): `elm-explorations-kernel/`, the native library for the `MJS`
  module, `ECO_EXPLORATIONS_KERNEL_MODS`, the JVM source root and binding row, the test projects
  `test/elm-explorations` and `test/eco-divergence` registration, the package caches, and 01's
  kernel-wiring checklist.
- 02 (the `Tag_Tensor` heap object): `ElmTensor`, `alloc::allocTensorBlank`, the `==`, hash and
  printer arms, `eco.runtime.ElmTensor` on the JVM.
- 04 owns `TensorOps.hpp`. 03 is implemented before 04 (index, Part 4), so 03 creates that header with the small core it needs
  (step 2), in 04's folder and namespace, and 04 extends it.

**Depended on by:** 04 (`Tensor.Math` conversions are zero-copy because a `Vec3` *is* a tensor),
08 (WebGL uploads `Mat4`/`Vec*` values), 13.

## Current state (verified 2026-12-16)

### The package

`~/.eco/0.2.0/packages/elm-explorations/linear-algebra/1.0.3/`: `src/Elm/Kernel/MJS.js` (1,018
lines) and `src/Math/{Vector2,Vector3,Vector4,Matrix4}.elm`.
- Each module has `import Elm.Kernel.MJS`; `Matrix4.elm` also imports `Math.Vector3 exposing (Vec3)`.
  No effect modules.
- The types are dummies: `type Vec2 = Vec2`, `type Vec3 = Vec3`, `type Vec4 = Vec4`, `type Mat4 = Mat4`.
- `MJS.js` imports only `Maybe exposing (Just, Nothing)`.
- **Storage:** every value is a `Float64Array` (no `Float32Array` anywhere) of length 2, 3, 4 or 16.
- **Mat4 is column-major:** `m4x4fromRecord` writes `m[0]=r.m11; m[1]=r.m21; m[2]=r.m31; m[3]=r.m41;
  m[4]=r.m12; ... m[15]=r.m44`, so `m[4*(c-1)+(r-1)]` = `m_rc`. `makeTranslate3` writes `r[12..14]`.
- **No exported function mutates an argument.** The module-level scratch arrays
  (`_MJS_v3temp1Local`..`3`, `_MJS_m4x4temp1Local`, `2`) are intermediates of `v3mul4x4`,
  `m4x4makeRotate` and `m4x4makeLookAt`; every export returns a fresh array, except
  `m4x4identity`, which is one shared `Float64Array` constant.
- License: MIT (Mozilla 2010, Vukicevic 2010, Mayer 2013, Kuzmin 2018); the port must carry the
  notice.

### The 86 kernel functions

JS arity is the `F`n wrapper; "-" is a bare one-argument function; Elm names are the
`Math.*` functions that alias them (MONO_037: declared arity = the alias annotation's arrows).

**Vector2 (18):**

| kernel | JS | Elm : type |
|---|---|---|
| `v2` | F2 | `vec2 : Float -> Float -> Vec2` |
| `v2getX`, `v2getY` | - | `getX`, `getY : Vec2 -> Float` |
| `v2setX`, `v2setY` | F2 | `setX`, `setY : Float -> Vec2 -> Vec2` |
| `v2toRecord` | - | `toRecord : Vec2 -> { x : Float, y : Float }` |
| `v2fromRecord` | - | `fromRecord : { x : Float, y : Float } -> Vec2` |
| `v2add`, `v2sub`, `v2direction` | F2 | `Vec2 -> Vec2 -> Vec2` |
| `v2negate`, `v2normalize` | - | `Vec2 -> Vec2` |
| `v2length`, `v2lengthSquared` | - | `Vec2 -> Float` |
| `v2distance`, `v2distanceSquared`, `v2dot` | F2 | `Vec2 -> Vec2 -> Float` |
| `v2scale` | F2 | `scale : Float -> Vec2 -> Vec2` |

**Vector3 (22):** as Vector2 with three components, plus:

| kernel | JS | Elm : type |
|---|---|---|
| `v3` | F3 | `vec3 : Float -> Float -> Float -> Vec3` (also `i`, `j`, `k` are `Elm.Kernel.MJS.v3 1 0 0` etc.: direct kernel calls with *integer* literals, see Unverified) |
| `v3getZ`, `v3setZ` | -, F2 | |
| `v3cross` | F2 | `cross : Vec3 -> Vec3 -> Vec3` |
| `v3mul4x4` | F2 | behind `Matrix4.transform : Mat4 -> Vec3 -> Vec3` |

**Vector4 (22):** as Vector2 with four components (`v4` F4, getters/setters for X, Y, Z, W), no cross.

**Matrix4 (24):**

| kernel | JS | Elm : type |
|---|---|---|
| `m4x4identity` | value | `identity : Mat4` |
| `m4x4inverse` | - | `inverse : Mat4 -> Maybe Mat4` (the only `Maybe`) |
| `m4x4inverseOrthonormal`, `m4x4transpose` | - | `Mat4 -> Mat4` |
| `m4x4makeFrustum`, `m4x4makeOrtho` | F6 | `Float -> Float -> Float -> Float -> Float -> Float -> Mat4` |
| `m4x4makePerspective`, `m4x4makeOrtho2D` | F4 | `Float -> Float -> Float -> Float -> Mat4` |
| `m4x4mul`, `m4x4mulAffine` | F2 | `Mat4 -> Mat4 -> Mat4` |
| `m4x4makeRotate` | F2 | `Float -> Vec3 -> Mat4` |
| `m4x4rotate` | F3 | `Float -> Vec3 -> Mat4 -> Mat4` |
| `m4x4makeScale3`, `m4x4makeTranslate3` | F3 | `Float -> Float -> Float -> Mat4` |
| `m4x4makeScale`, `m4x4makeTranslate` | - | `Vec3 -> Mat4` |
| `m4x4scale3`, `m4x4translate3` | F4 | `Float -> Float -> Float -> Mat4 -> Mat4` |
| `m4x4scale`, `m4x4translate` | F2 | `Vec3 -> Mat4 -> Mat4` |
| `m4x4makeLookAt`, `m4x4makeBasis` | F3 | `Vec3 -> Vec3 -> Vec3 -> Mat4` |
| `m4x4toRecord` / `m4x4fromRecord` | - | `Mat4` <-> `{ m11 : Float, m21 : Float, ... m44 : Float }` (16 fields) |

Shapes: 24 kernels return a Float (Vector2: `getX`, `getY`, `length`, `lengthSquared`, `distance`,
`distanceSquared`, `dot` = 7; Vector3: 8 with `getZ`; Vector4: 9 with `getZ`, `getW`); 8 take or return records; 1 returns `Maybe`; none take or return tuples,
lists or functions. `design_docs/elm_kernel_functions.csv` has exactly 86 `Elm.Kernel.MJS` rows,
all `deny-all (not listed)`, `C++ Body none`.

Arithmetic details the port must copy:
- `direction` and `normalize` compute `im = 1.0 / len` and multiply, so a zero vector gives NaN.
- `m4x4inverse` computes the 16 cofactors with fixed expressions, `det = m[0]*r[0] + m[1]*r[4] +
  m[2]*r[8] + m[3]*r[12]`, returns `Nothing` when `det === 0` (so -0 too; NaN gives `Just` of NaNs),
  then `det = 1.0 / det` and multiplies each entry.
- `m4x4makePerspective`: `ymax = znear * Math.tan(fovy * Math.PI / 360.0)`.
- `m4x4makeRotate`, `m4x4rotate` use `Math.cos`/`Math.sin`.
- `m4x4inverseOrthonormal` transposes, zeroes `r[3]`, `r[7]`, `r[11]`, and uses `_MJS_v3dotLocal` over
  plain JS arrays.

### Stock Elm semantics on these values (`~/.elm/0.19.1/packages/elm/core/1.0.5/src/Elm/Kernel/`)

- `_Utils_eqHelp`: `if (x === y) return true;` then, for objects without `$`,
  `for (var key in x) if (!_Utils_eqHelp(x[key], y[key], ...)) return false; return true;`. On two
  `Float64Array`s: the same object is equal even with NaN; elements compare with `===`, so NaN is
  unequal and -0 equals 0. (Only `x`'s keys are walked, but two values of one type have equal lengths.)
  02's native and JVM arms give the same answers.
- `_Debug_toAnsiString` (debug builds): a `Float64Array` has no `$` and is not a `DataView`, so it
  prints through the plain-object branch: `{ 0 = 1, 1 = 2, 2 = 3 }`, keys in index order (a Mat4 in
  column-major order), numbers as `value + ''` (-0 prints `0`). This is 02's "MJS form".

### How eco builds and reads such values

- **Kernel ABI** (`elm-kernel/src/KernelExports.h`): "An Int is passed as `int64_t` and a Float as
  `double` ... Every other Elm value is an `HPtr`." Precedents with doubles:
  `double Elm_Kernel_Basics_atan2(double y, double x)`, `double Elm_Kernel_Basics_pi()`,
  `HPtr Elm_Kernel_Browser_setViewportOf(HPtr id, double x, double y)` (`browser/BrowserExports.cpp`).
  The compiler names the symbol `Elm_Kernel_<home>_<name>` (`GenerateMlir/KernelAbi.elm`) and maps
  argument types with `Types.monoTypeToAbi`; there is no per-kernel signature table. MJS kernels are
  monomorphic, so each has one signature. `test/scripts/check-kernel-alias-arity.py` checks MONO_037.
- **Records** (`GenerateMlir/Types.elm` `computeRecordLayout`): "The unboxed fields come first, then
  the boxed ones, each group in order of field name". So the slots are `x, y`; `x, y, z`;
  **`w, x, y, z`** for Vec4; and **`m11, m12, m13, m14, m21, ..., m44`** for Mat4: slot
  `4*(r-1)+(c-1)` holds `m_rc`, which is storage index `4*(c-1)+(r-1)` (a transpose).
- **Building a record:** `alloc::record(const std::vector<Unboxable>&, u64 unboxed_mask)`
  (`runtime/src/allocator/HeapHelpers.hpp`); kind 2 (Float) in every slot is the mask
  `0xAAAA...` (`0xAAAAAAAA` for 16 fields; 16 ≤ `RECORD_HDR_SLOTS` = 32, no extension words). No kernel
  builds a Float record today; the precedents with Int slots are `createMatch` (`regex/RegexExports.cpp`,
  `record(fields, 0b0101)`) and `buildMetadata` (`http/HttpExports.cpp`). Float slots are written as
  `values[i].f` (`TimeExports.cpp`, `BytesExports.cpp`).
- **Reading a record:** `Record* r = static_cast<Record*>(Export::toPtr(enc))` (`ExportHelpers.hpp`,
  as `RegexExports.cpp` does), then by slot. `elm-kernel/src/core/Utils.hpp` warns that a primitive slot
  may be boxed; read `recordSlotKind(r, i)` and take `values[i].f` for kind 2 or the `ElmFloat` value
  for kind 0.
- **Maybe:** `Mat4` is `kernelOwned`, so `Maybe Mat4` is never nullable (MONO_033: "a candidate needs
  only an admissible payload (... not ... a kernel-owned type)"). The kernel returns
  `alloc::just(alloc::boxed(m), true)` (ctor 0) or `alloc::nothing()` (the Empty constant).
- **Visibility** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`): the four types are in both
  `opaqueTypes` and `kernelOwned`. `kernelUse` has no MJS entry: "A kernel it has no entry for is
  treated as building and reading every type in its signature".
- **JVM:** kernel classes are `public final class <Module>` with one `public static` method per
  kernel (`elm-kernel/jvm/src/eco/kernel/elm/Basics.java`: `public static double atan2(double y, double x)`).
  Float is `double`, every non-primitive `Object`. `runtime/src/codegen/jvm/JvmSymbols.cpp`
  `kernelBindingRules()` starts with `{"Elm_Kernel_", "eco/kernel/elm/", "", "", {}}`, which matches
  every `Elm_Kernel_` module: without a row listed before it, `Elm_Kernel_MJS_v2` binds to
  `eco/kernel/elm/MJS.v2`. The same table is copied in `test/scripts/jvm-check-kernel-abi.sh` and
  `test/scripts/jvm-e2e/report.js`, and `test/scripts/jvm-check-kernel-table.py` compares them.
  Records: `eco.runtime.Record` (`arity()`, `kind(i)`, `get(i)`, `getDouble(i)`); built with
  `Shapes.record(...)` / `SlotRow.setD`; Nothing is `Empty.INSTANCE`, Just is `Shapes.customO(0, x)`
  (`elm-kernel/jvm/src/eco/kernel/elm/Regex.java` is the precedent for a record argument and a Maybe).
- **Floating point:** clang contracts `a*b + c` into an FMA by default (`-ffp-contract=on`)
  whenever the target has FMA. That holds for:
  - the release preset, which compiles C++ with `-march=x86-64-v3` (`CMakePresets.json`);
  - **every** macOS arm64 build (`mac-build`: AArch64 always has FMA);
  - clang-cl on Windows, where `/fp:precise` still allows contraction.

  The default `build` preset (no `-march`, baseline x86-64) has no FMA, so it cannot show the
  problem. No kernel target sets `-ffp-contract=off` today. HotSpot's scalar `double` code and
  V8 never contract.
- **Trigonometry:** eco already computes `Basics.sin/cos/tan` with the C++ library natively
  (`elm-kernel/src/core/BasicsExports.cpp`, `Basics::sin`) and `Math.*` on the JVM (`Basics.java`),
  not with V8's fdlibm port; last-bit differences from node are possible there today.
- `elm-kernel/src/DirectCall.hpp` is "one closure, called many times by a kernel that calls it once
  per element". MJS kernels take no closures, so it does not apply to them.

## Design

D6 stands. What this plan adds:

1. **Representation.** `Vec2`, `Vec3`, `Vec4` are F64 tensors of rank 1 and shape `[2]`, `[3]`,
   `[4]`; `Mat4` is an F64 tensor of shape `[4,4]` holding the 16 numbers in MJS's column-major order.
   A `Vec3` is 16 + 8 + 24 = 48 bytes (02's layout). Through 04's `Tensor` API, `get [i, j]` of a
   converted `Mat4` is `m_(j+1)(i+1)`: the tensor is the transpose of the mathematical matrix (D6).
2. **One C++ file, literal formulas.** `MJSExports.cpp` ports each MJS function as a literal
   transcription: the same expressions, the same operand order, the same `1.0/x`-then-multiply.
   Generic tensor loops are not used for MJS arithmetic: a loop that starts from `0.0` turns a sum of
   -0 terms into +0, which `MJS.js` does not.
3. **No FMA (ruling M6).** Two layers, because a flag alone is easy to lose and clang-cl spells it
   differently:
   - `MJSExports.cpp` begins with `#pragma clang fp contract(off)` at file scope, after its
     includes and before any function. clang honours it under clang++ and clang-cl alike, so it
     holds on every preset. `TensorOps.hpp` (04, Design 5) puts the same pragma at the start of each
     floating-point inline function body instead, so that it does not leak into its includers.
   - `ElmExplorations_MJS` (01's target name for this module) also gets `-ffp-contract=off`
     (`target_compile_options`, PRIVATE; on clang-cl `/clang:-ffp-contract=off`).

   Then release (`-march=x86-64-v3`), macOS arm64 and Windows builds compute exactly what JS and
   Java compute. A unit test pins one product-sum whose contracted result differs (step 6).
4. **Bit agreement claim, made precise (ruling M6).** Results equal node's bit for bit for every function whose
   operations are `+ - * /` and `sqrt` (all except three). `m4x4makePerspective` (tan),
   `m4x4makeRotate` and `m4x4rotate` (sin, cos) use the same library each backend uses for
   `Basics.tan/sin/cos`, so they can differ from node in the last bit exactly as `Basics` can. Tests print
   those three rounded (step 7); a difference found unrounded becomes an `eco-divergence` test.
5. **Records.** `fromRecord`/`toRecord` map slots by field-name order (Vec4 slot 0 is `w` =
   element 3; Mat4 slot `4*(r-1)+(c-1)` is element `4*(c-1)+(r-1)`). Reading tolerates a boxed slot.
   The mask for building (2 bits per slot, kind 2 = Float) is `0xA` (Vec2), `0x2A` (Vec3), `0xAA`
   (Vec4) and `0xAAAAAAAA` (Mat4).
6. **Maybe.** `m4x4inverse` returns `alloc::just(alloc::boxed(t), true)` or `alloc::nothing()`.
7. **Identity.** `m4x4identity` allocates a fresh identity each call. `Matrix4.identity` is a CAF,
   so a program evaluates it once (and PermanentSpace may promote it); `identity == identity` is
   `True` either way.
8. **Allocation discipline.** Every kernel that returns a vector or matrix reads its operands into
   C++ locals (`double a[16]` and so on) **before** it allocates the result, then allocates with
   `alloc::allocTensorBlank` and writes the locals. No rooting is needed: nothing is held across the
   allocation. The 24 Float-returning kernels allocate nothing.
9. **Where `TensorOps.hpp` comes in.** MJS uses only its core: allocate an F64 tensor of a given
   shape and get its `double*`, and read a tensor's `const double*` with a dtype and shape assertion.
   It never uses 04's generic arithmetic (point 2).
10. **The include, without a cycle.**
    - `TensorOps.hpp` lives at `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp` and
      is header-only (`inline` functions only; it includes `allocator/Heap.hpp` and
      `allocator/HeapHelpers.hpp` and nothing from any kernel folder).
    - `ElmExplorations_MJS` adds `${CMAKE_SOURCE_DIR}/experimental-kernel/src` to its PRIVATE include
      directories, as `system-kernel/CMakeLists.txt` adds `../elm-kernel/src` to `EcoSystem_FNV` and
      `EcoSystem_SeqDictTrie`. It includes `"eco-experimental/Tensor/TensorOps.hpp"`.
    - No library dependency follows: the header defines no out-of-line symbol, so no archive of
      `experimental-kernel` is needed to link a linear-algebra program, and `experimental-kernel`
      references nothing in `elm-explorations-kernel`. (Every program links all `EcoExperimental_*`
      archives anyway, `EcoNativeDriver.cpp`.)
    - **Rule:** `TensorOps.hpp` stays header-only. If it ever needs a `.cpp`, its object goes into
      `EcoExperimental_Tensor`, and 01's link order must place the explorations archives before the
      experimental ones; the plan that adds the `.cpp` checks that.
11. **JVM.** `elm-explorations-kernel/jvm/src/eco/kernel/explorations/linearalgebra/MJS.java`,
    `package eco.kernel.explorations.linearalgebra`, one `public static` method per kernel, over
    `eco.runtime.ElmTensor` with `double[]` data (02). Trigonometry through `Math.sin/cos/tan`, as
    `Basics.java` does. Records through `Record.getDouble` and `Shapes.record`. The binding row
    `{"Elm_Kernel_", "eco/kernel/explorations/linearalgebra/", "", "", {"MJS"}}` goes **before** the
    catch-all `Elm_Kernel_` row (01 owns the row; 03 checks it).
12. **JS:** unchanged; the package's own `MJS.js`.
13. **No compiler change** beyond the tables of step 5 (`Visibility.elm` entries, optional `Facts.elm`
    rows). The four types stay `kernelOwned` and opaque.

## Steps

1. **Check 01's wiring for `MJS`** (do not redo it): `ECO_EXPLORATIONS_KERNEL_MODS` contains `MJS`;
   the library target (01's name, expected `ElmExplorations_MJS`) builds
   `elm-explorations-kernel/src/linear-algebra/MJSExports.cpp`; the JIT, AOT and bundle paths see it;
   the JVM source root `elm-explorations-kernel/jvm/src` is registered with `eco_jvm_add_sources`; the
   binding row of Design 11 exists in `JvmSymbols.cpp`, `jvm-check-kernel-abi.sh` and
   `jvm-e2e/report.js`.
2. **`TensorOps.hpp` core** (only if 04 has not created it): create
   `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`, namespace `Eco::TensorOps`, with:
   ```cpp
   // A new F64 tensor of the given dims; returns its word and its elements (valid until the next allocation).
   inline HPointer newF64(std::initializer_list<i64> dims, double** out);
   // The elements of the F64 tensor `v` of `count` elements (asserts dtype and count).
   inline const double* f64(uint64_t v, i64 count);
   ```
   over 02's `alloc::allocTensorBlank` / `alloc::tensorOf`. Add `CMakeLists.txt`'s include path for
   `ElmExplorations_MJS` (Design 10) and `-ffp-contract=off` plus the pragma (Design 3).
3. **`elm-explorations-kernel/src/linear-algebra/MJSExports.cpp`:**
   - File header: what the file is, the MIT notice of `MJS.js` (the formulas are a port), and the
     storage rules of Design 1 and 5.
   - Includes in elm-kernel style (`BrowserExports.cpp` is the model): the declarations header 01
     prescribes, `ExportHelpers.hpp`, `allocator/HeapHelpers.hpp`, the TensorOps header.
   - Anonymous-namespace helpers: `load2/3/4/16(HPtr, double*)`, `make2/3/4/16(const double*)`,
     the MJS "Local" helpers that `MJS.js` actually has (`v2lengthLocal`, `v3subLocal`,
     `v3directionLocal`, `v3lengthLocal`, `v3normalizeLocal`, `v3dotLocal`, `v3crossLocal`,
     `v4lengthLocal`, `m4x4makeFrustumLocal`, `m4x4makeOrthoLocal`, `m4x4mulLocal`,
     `m4x4makeScale3Local`, `m4x4makeTranslate3Local`, `m4x4transposeLocal`; there is no
     `m4x4makeRotateLocal`) operating on `double[]`, transcribed line by line. `MJS.js`'s shared
     scratch arrays (`_MJS_v3temp1Local` and so on) become C++ locals.
   - `extern "C"` exports, one per kernel, signatures by the ABI rule:
     `HPtr Elm_Kernel_MJS_v2(double x, double y)`, `double Elm_Kernel_MJS_v2getX(HPtr a)`,
     `HPtr Elm_Kernel_MJS_v2setX(double x, HPtr a)`, `HPtr Elm_Kernel_MJS_v2toRecord(HPtr a)`,
     `HPtr Elm_Kernel_MJS_v2fromRecord(HPtr r)`, ..., `HPtr Elm_Kernel_MJS_m4x4identity()`,
     `HPtr Elm_Kernel_MJS_m4x4makeFrustum(double, double, double, double, double, double)`,
     `HPtr Elm_Kernel_MJS_m4x4inverse(HPtr m)`. All 86.
   - The declarations, with one-line contracts, in `elm-explorations-kernel/src/ExplorationsKernelExports.h`
     (01, W2), and `elm_explorations_module(MJS src/linear-algebra/MJSExports.cpp)` in
     `elm-explorations-kernel/CMakeLists.txt` if 01 has not added it.
   - Port order: the 18 Vector2, then Vector3, Vector4, then Matrix4, compiling and running step 7's
     group test after each module.
4. **`MJS.java`** (Design 11): the same 86 methods. Method names are the kernel names; the
   `int`/`long`/`double`/`Object` mapping of `JvmTypes.cpp` gives `double` for Float and `Object`
   otherwise. A JVM self-test `test/jvm/selftest/eco/kernel/explorations/linearalgebra/MJSTest.java`
   (the package's directory, as the other self-tests mirror their package) checks the
   record slot orders (Vec4, Mat4) and `inverse` of a singular matrix.
5. **Compiler tables** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`):
   - `kernelUse`: entries in `inspectingKernels` (every MJS kernel names a linear-algebra type, so
     none belongs in `transparentKernels`), grouped as the existing rows are:
     `List.map (\n -> ( ( "MJS", n ), Inspects [ ( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" ) ] )) [ ... ]`,
     where the list holds the linear-algebra types in that kernel's signature; `m4x4inverse` also
     lists `( "elm/core:Maybe", "Maybe" )`. Cite `MJSExports.cpp` in the comment. Remove linear-algebra from
     the sentence "the kernels left out are those with no C++ body (linear-algebra, WebGL...)".
   - Update the comment on the four `kernelOwned` / `opaqueTypes` rows: "F64 tensors (HEAP_099) built
     and read by elm-explorations-kernel/src/linear-algebra/MJSExports.cpp".
   - `design_docs/elm_kernel_functions.csv`: the 86 rows get `C++ Export yes`, the `Visibility`
     (`Inspects`), the `Inspected Types`, the `C++ Body` location and evidence text, in the style of
     the `Elm.Kernel.Basics.atan2` row.
   - `compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv`: nothing; MJS kernels are
     monomorphic, the license is about type variables.
   - Run `test/scripts/check-kernel-alias-arity.py` and `scripts/check-kernel-opaque.py`.
6. **Native unit tests** `test/kernel/MJSKernelTest.cpp` (+ `.hpp`, suite `MJSKernel`, registered as
   02 registers `TensorObject`; model on an existing kernel test under `test/kernel/`):
   - Every kernel called once directly through its C export on fixed inputs, compared with numbers
     recorded from node (`node -e` over a copy of `MJS.js`; record the script in the test's comment).
   - The FMA canary: `m4x4inverse` of a matrix chosen so that a contracted `a*b - c*d` changes the
     last bit; must equal node's bits. Run it in the release preset once (Gates).
   - Record slot order: `v4toRecord (vec4 1 2 3 4)` has slot 0 = 4; `m4x4toRecord` of a matrix with
     distinct entries puts `m_rc` at slot `4*(r-1)+(c-1)`; `fromRecord` of a record with one boxed
     Float slot reads it.
   - Allocation: a kernel called in a loop of 10^5 under a tiny nursery survives collections between
     operand read and result write (Design 8).
7. **E2E programs** in `test/elm-explorations/src/` (01's project; depends on
   `elm-explorations/linear-algebra 1.0.3`), one per function group, each a `Platform.worker` or
   plain `main` that prints with `Debug.log`/`Debug.toString`, expected output in `-- CHECK:` lines:
   - `LinearAlgebraVector2Test.elm`, `...Vector3Test.elm`, `...Vector4Test.elm`: every function,
     including `normalize`/`direction` of a zero vector (NaN), values whose sums are -0 (printed through
     `1 / x` so -0 shows as `-Infinity`), huge and tiny magnitudes.
   - `LinearAlgebraMatrix4Test.elm`: identity, mul, mulAffine, transpose, inverse (`Just`, `Nothing`
     for a singular matrix and for one with det -0), inverseOrthonormal, make*/scale*/translate*,
     makeLookAt, makeBasis, transform, toRecord/fromRecord round trip.
   - `LinearAlgebraTrigTest.elm`: makePerspective, makeRotate, rotate, printed rounded to 12
     significant digits through a helper in the test (Design 4).
   - `LinearAlgebraEqualityTest.elm`: `==` and `/=` on equal vectors built separately, unequal ones,
     one with NaN (against itself bound to one name: `True`; against an equal copy: `False`), -0
     against 0; vectors inside tuples, lists and records.
   - `LinearAlgebraDebugTest.elm`: `Debug.toString` of each type, of `Just m`, of a record holding a
     `Vec3`, of a list of `Vec2`: the MJS form (02 Design 7), e.g. `{ 0 = 1, 1 = 2, 2 = 3 }`.
   - Record the `-- CHECK:` lines from stock Elm on node:
     `node test/scripts/run-elm-e2e.js --project elm-explorations --record <TestName>`.
8. **Performance check, once, on a named machine** (outline B2.4).
   - Two programs under `benchmarks/linear-algebra/` (not in the E2E suite): `Vec3Loop.elm` (10^7
     `add`/`scale`/`dot` steps folded into one Float) and `Mat4Chain.elm` (10^6 `mul` of rotations and
     translations, then `transform` of a point).
   - Native: `eco make --optimize` binary. JS: the same program compiled by stock `elm make
     --optimize`, run under node. One run each, wall time and peak RSS (`/usr/bin/time -v`).
   - Write the numbers and the machine into this plan's "Notes" section, not into `design_docs/`.
   - **Decision rule:** if native is slower than node by more than 1.5x on either program, look first
     at the call overhead of the 24 non-allocating kernels and the GC cost of the result tensors:
     audited `Compiler.IR.Kernel.Facts` rows (`( "Elm", "MJS", name )`, pure, `GcNone` and
     `cseSafe` for the 24 Float-returning ones only; an allocating kernel must not be `cseSafe`,
     because merging two allocations changes `==` on a NaN tensor, 02 Design 5) let the compiler mark those calls gc-leaf and merge repeated
     ones. Anything larger (inlined MLIR ops for MJS) is a new plan. SIMD (04's B4) is not relevant to
     2-to-16-element values.

## Tests

| Suite | What | Backends |
|---|---|---|
| `MJSKernel` (native unit) | every export, FMA canary, record orders, GC during use | native |
| `MJSTest.java` (JVM self-test) | record orders, Maybe, a sample of formulas against the same recorded numbers | JVM |
| `test/elm-explorations` `LinearAlgebra*Test` (E2E) | every Elm function, `==`, `Debug.toString` | native, JVM, JS (eco's JS backend with `MJS.js`), and stock Elm on node |
| `test/eco-divergence` | any trig last-bit difference found | native, JVM |

- Expected outputs come from stock Elm 0.19.1 on node (`run-elm-e2e.js --record`); the same
  `-- CHECK:` lines must pass on every backend, so `==` and `Debug.toString` are compared with JS.
- The suites run on all three backends from day one (01 registers `test/elm-explorations` with the
  native E2E harness, `test/jvm/manifest.tsv` via `jvm_corpus.py manifest`, and
  `run-js-e2e.js` `projectSpecs`).

## Gates

Targeted builds and filters only; run each once with the output in a file.

```bash
cmake --build build --target test 2>&1 | tee /tmp/b03-build.txt
./build/test/test --filter MJSKernel 2>&1 | tee /tmp/b03-unit.txt
TEST_FILTER=LinearAlgebra cmake --build build --target full 2>&1 | tee /tmp/b03-e2e.txt
node test/scripts/run-elm-e2e.js --project elm-explorations --filter LinearAlgebra 2>&1 | tee /tmp/b03-stock.txt
cmake --build build --target check-jvm 2>&1 | tee /tmp/b03-jvm.txt
cmake --build build --target elm-tests 2>&1 | tee /tmp/b03-elm-tests.txt   # Visibility.elm changed
```

Plus once in the `release` preset (`-march=x86-64-v3`): `MJSKernel` and the `LinearAlgebra` E2E
filter, to prove the FMA rule. JVM E2E of the new programs through `full-jvm`'s E2E step with a
filter, if the runner offers one; otherwise at the series-end gate. The full gate, `build-validate`
and bootstrap are not run here.

## Corrections to the outline

1. D6 "bit for bit wherever JS gives a finite double" holds for 83 of 86 kernels. The three that use
   `Math.tan/sin/cos` can differ in the last bit, as `Basics.sin` already can on eco.
2. D6 needs a build rule the outline does not state: no FP contraction in MJS code (a file-scope
   `#pragma clang fp contract(off)` plus `-ffp-contract=off`). Clang contracts by default wherever
   FMA exists: release builds (x86-64-v3), every macOS arm64 build, and clang-cl.
3. B2.4: `DirectCall.hpp` is for kernels that call a closure per element; MJS calls none. The
   follow-up lever for hot MJS calls is audited `Facts.elm` rows (gc-leaf and CSE for non-allocating
   kernels), then a separate plan for inlined ops.
4. B2.1 "the record helpers of Vector2/3/4": there are no record helpers beyond the eight
   `toRecord`/`fromRecord`. Vec4's record slot order is `w, x, y, z` and Mat4's is row-major, the
   transpose of its storage.
5. B2.1 / B3: `TensorOps.hpp` is used by MJS only for allocation and element access; MJS formulas
   must not go through generic tensor loops (-0 sums).
6. The JVM package name follows D1 (`eco.kernel.explorations.linearalgebra`), and its binding row must
   precede the catch-all `Elm_Kernel_` row, which today would bind `MJS` to `eco.kernel.elm`.

## Cross-plan contracts

- Native symbols: `Elm_Kernel_MJS_<name>` for the 86 names of the tables, with the signatures of step 3.
- Storage: F64 tensors (`TDT_F64`), shapes `[2]`, `[3]`, `[4]`, `[4,4]`; Mat4 column-major (element
  `4*c + r` for zero-based row r, column c).
- `TensorOps.hpp` (owned by 04): path `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`,
  namespace `Eco::TensorOps`, header-only; core functions `newF64`, `f64`.
- Java: `eco.kernel.explorations.linearalgebra.MJS`, over `eco.runtime.ElmTensor`.
- Printing: type names `Math.Vector2.Vec2`, `Math.Vector3.Vec3`, `Math.Vector4.Vec4`,
  `Math.Matrix4.Mat4` select 02's MJS form.

## Unverified / risks

- **01's names**: checked against 01 on 2026-12-16 (`ElmExplorations_MJS`,
  `ExplorationsKernelExports.h`, `elm_explorations_module`, package `linearalgebra`,
  `test/elm-explorations`). Also from 01's checklist step 3: add a `// MAP:` line for
  `Elm_Kernel_MJS_*` to `test/jvm/lowering/kernel-binding.mlir`.
- **`Math.Vector3.i`/`j`/`k`** are `Elm.Kernel.MJS.v3 1 0 0`: integer literals passed straight to
  a kernel whose entry type (from the `vec3` alias) is `Float -> Float -> Float -> Vec3`.
  - PostSolve gives the kernel reference its entry type, but leaves the literals' `number` type to
    the solver.
  - The default mono engine (`EngineSolver`) unifies a call's parameters with its arguments
    (`Translate.elm` `unifyParamsCollect`), and an `Int` literal classified `MFloat` becomes an
    `LFloat`. So the call should pass doubles.
  - This has never run natively (linear-algebra had no C++ body), and the substitution engine was
    not checked.
  - A test is required: `Math.Vector3.getX Math.Vector3.i == 1` and `Debug.toString Math.Vector3.k`
    in `LinearAlgebraVector3Test.elm`.
  - If it fails, it is a compiler bug to fix before this plan. Passing i64 bits as a double would
    print `5e-324`.
- **Node's printing of the MJS form** has been read from `Debug.js`, not yet run; step 7's recording
  confirms it.
- **The JVM profile's record kinds**: whether a JVM `Record` of 16 Floats stores raw doubles or
  `Double` boxes; `Record.getDouble` reads both per the agent's reading of `Regex.java`; `MJSTest.java`
  checks it.
- **CAF and identity**: if a future pass duplicates the `identity` CAF, `identity == identity` stays
  `True` by value; nothing depends on object identity.
- **Trig divergence** may show in the first unrounded run; the plan files it rather than vendoring
  fdlibm (vendoring would be a separate decision, and would also change `Basics`).

## Notes

**Step 8, measured once on 2026-12-16** on the dev container: Intel Xeon 6521P, 24 cores, 15 GB RAM,
Linux 6.12, clang 14, node v22.24.0. Programs in `benchmarks/linear-algebra/` (`Vec3Loop.elm`,
`Mat4Chain.elm`). Native: Stage 1 front end `--optimize --debug` (the programs `Debug.log` their
result), lowered with `eco-boot-native` (AOT). JS: stock `elm make --optimize` of a copy without the
`Debug.log` call, run on node, which evaluates the top-level values (the loops). One run each,
`/usr/bin/time -v`:

| Program | Native wall | Native peak RSS | node wall | node peak RSS | Result (both) |
|---|---|---|---|---|---|
| `Vec3Loop` (10^7 scale + add + dot) | 0.37 s | 214 MB | 1.00 s | 52 MB | `6562498.96875` |
| `Mat4Chain` (10^6 mul, then transform) | 0.05 s | 214 MB | 1.23 s | 52 MB | `-106.59019570565994` |

Native is faster than node on both (node's times include its start-up and the compile of the
bundle; native's RSS is the runtime's 128 MB nursery reservation and heap). The decision rule does not
trigger: no `Facts.elm` rows were added. Natively, `Vec3Loop` allocates 2 Vec3 tensors per step
(2 x 10^7 objects, 15 minor GCs) and `Mat4Chain` 1 Mat4 per step (10^6 objects, 2 minor GCs).

Found while measuring (not an MJS issue, not changed): a top-level value of type `Float` is compiled
without `eco.caf_memo` (an `f64` result is recomputed at each use), so a first version of the programs
that used `result` twice in `main` ran its loop twice. The programs now use it once.

## Review (2026-12-16)

Adversarial review against `MJS.js` (linear-algebra 1.0.3), the kernel ABI, the record layout code,
01's text and the master rulings. Changes:

- **Float-returning kernels: 24, not 14.** Vector2 has 7, Vector3 8 and Vector4 9. Fixed in
  "Shapes", Design 8 and step 8, where the `Facts.elm` rows now restrict `cseSafe` to those 24.
- **Record masks.** They are 2 bits per slot: Vec2 `0xA`, Vec3 `0x2A`, Vec4 `0xAA`, Mat4
  `0xAAAAAAAA`. The draft had "`0xAAAA` / `0xAA`".
- **Helpers.** `m4x4makeRotateLocal` does not exist in `MJS.js`, so step 3 now lists the real
  `*Local` helpers.
- **FMA (M6).** Contraction is not a release-only issue: macOS arm64 always has FMA, and clang-cl
  contracts under `/fp:precise`. Design 3 now requires a file-scope `#pragma clang fp contract(off)`
  besides the flag.
- **01's names.** Step 3 now names `ExplorationsKernelExports.h` and `elm_explorations_module`.
  Step 5 says `inspectingKernels` and gives the row format. The `kernel-binding.mlir` `// MAP:` line
  was added (Unverified).
- **JVM self-test path.** It moved to `.../explorations/linearalgebra/MJSTest.java`.
- **New risk.** `Math.Vector3.i/j/k` pass integer literals to a Float kernel. A required E2E check
  was added.

Verified and left as written:
- the 86-kernel inventory and its arities;
- column-major Mat4;
- `det === 0`;
- `inverseOrthonormal`;
- the JS `==` and `Debug.toString` reasoning (`Utils.js`, `Debug.js`);
- the field-name record order (`computeRecordLayout`);
- `alloc::just(alloc::boxed(t), true)`;
- MONO_033 for `Maybe Mat4`;
- the catch-all JVM binding row;
- the paths of the check scripts (`scripts/check-kernel-opaque.py`,
  `test/scripts/check-kernel-alias-arity.py`, `run-elm-e2e.js --project/--record/--filter`).

Note: `Debug.toString` gives the MJS form only in a debug build. Stock Elm `--optimize` prints
`<internals>`. The E2E recordings use dev-mode node, which matches eco's `--optimize --debug`.

Unverified:
- the `i/j/k` literal path on both mono engines;
- the JVM `Record.getDouble` of a 16-Float record;
- trig last-bit agreement;
- whether `/clang:-ffp-contract=off` is needed on top of the pragma under clang-cl.

## Implementation notes (2026-12-16)

**Built.**
- `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`: header-only, namespace
  `Eco::TensorOps`, `newF64(dims, &out)` and `f64(v, count)` over `alloc::allocTensorBlank` /
  `alloc::tensorOf` (Design 9-10). It has no floating-point functions yet, so no pragma in it.
- `elm-explorations-kernel/src/linear-algebra/MJSExports.cpp`: all 86 `Elm_Kernel_MJS_*` exports,
  literal transcriptions of `MJS.js` with its `*Local` helpers; MIT notice in the header;
  file-scope `#pragma clang fp contract(off)`; operands read into locals before the one allocation;
  records by field-name slot (Vec4 `w` first, Mat4 transposed), masks of Design 5, a boxed `ElmFloat`
  slot read too; `m4x4inverse` returns `Nothing` when `det == 0` (so for -0 too).
  Declarations with one-line contracts in `ExplorationsKernelExports.h`; `elm_explorations_module(MJS ...)`,
  the include of `experimental-kernel/src` and `-ffp-contract=off` (`/clang:-ffp-contract=off` under
  MSVC) in `elm-explorations-kernel/CMakeLists.txt`; `MJS` in `ECO_EXPLORATIONS_KERNEL_MODS`.
- `elm-explorations-kernel/jvm/src/eco/kernel/explorations/linearalgebra/MJS.java`: the 86 methods,
  a port of the C++ over `ElmTensor.ofF64`, records through `SlotRow` + `Shapes.record` and
  `Record.getDouble`. The binding row `{"Elm_Kernel_", "eco/kernel/explorations/linearalgebra/", "", "", {"MJS"}}`
  before the catch-all in `JvmSymbols.cpp`, mirrored in `jvm-check-kernel-abi.sh` and
  `jvm-e2e/report.js`; two `// MAP:` lines (`MJS.v2`, `MJS.v3getX`) and calls in
  `test/jvm/lowering/kernel-binding.mlir`.
- `Visibility.elm`: six `inspectingKernels` groups (Vec2 18, Vec3 21, Vec4 22, Mat4 15, Mat4+Vec3 9,
  Maybe+Mat4 1 = 86), the `kernelOwned`/`opaqueTypes` comments, the `kernelUse` sentence without
  linear-algebra. `design_docs/elm_kernel_functions.csv`: the 86 MJS rows (`yes`, `Inspects`, types,
  `MJSExports.cpp:<line>`, evidence); only those lines were rewritten. If `MJSExports.cpp` changes, the
  line numbers must be regenerated (the rows point at each `^(HPtr|double) Elm_Kernel_MJS_<name>(` line).
- Tests: native unit suite `MJSKernel` (`test/kernel/MJSKernelTest.cpp`, 5 cases: 88 rows of every
  export against node's bits, trig within 4 ulp and everything else bit-exact; the FMA canary,
  `m4x4inverse` of M whose elements 7 and 10 change by one ulp when contracted; record orders,
  including boxed slots; PermanentSpace operands; 10^5 calls under a tiny nursery). JVM self-test
  `MJSTest.java` (21 checks). E2E: `LinearAlgebraVector2/3/4Test`, `Matrix4Test`, `TrigTest`,
  `EqualityTest`, `DebugTest` in `test/elm-explorations` (CHECK lines recorded from stock Elm), and
  `test/eco-divergence/src/LinearAlgebraRecordOrderTest.elm`. `test/jvm/manifest.tsv` regenerated
  (8 new rows).
- `design_docs/elm-divergence.md` 4.10 and a summary-table row; `elm-explorations-kernel/LIBRARY_DEPENDENCIES.md`
  MJS row; `benchmarks/linear-algebra/` (step 8).

**Deviations.**
- The node reference script is a file, `test/kernel/mjs-reference.js` (it loads `MJS.js` from
  `~/.eco/*/packages` and prints the C++ rows), not a comment in the test; the test's comment names it.
- **A divergence the plan did not foresee: field order in `Debug.toString` of a kernel-built record.**
  `MJS.js` builds `Vector4.toRecord`'s result as `{ x, y, z, w }` and `Matrix4.toRecord`'s column by
  column; Elm prints JS objects in insertion order, eco prints every record sorted by field name. The
  values agree. So the shared tests print those records' fields as lists, and the difference is pinned
  in `test/eco-divergence` (`-- ELM:` lines recorded on node) and `elm-divergence.md` 4.10. Vec2 and
  Vec3 records are already sorted in `MJS.js`.
- The E2E programs are `Platform.worker`s (as `ExplorationsPackagesSmokeTest` is): a static `Html`
  `main` crashes eco's JS E2E runner at `init` ("What node should I take over?"), found on the first
  JS run and fixed.
- `TensorOps.hpp` has only the core of step 2; 04 extends it.
- Trigonometry: the plan's 12-significant-digit rounding is done as rounding to 12 decimal places.
  An unrounded probe (the trig test without rounding, recorded on stock Elm) passed natively and on the
  JVM on this machine, so no trig divergence test was added; the probe was then deleted. Other libms
  (macOS, Windows) are unverified.

**Gate results (this container, 2026-12-16).**
- `cmake --build build --target test`: built. `./build/test/test --filter MJSKernel`: 5/5 passed.
- `TEST_FILTER=LinearAlgebra cmake --build build --target full` (`/tmp/b03-e2e.txt`): native E2E 8/8
  (7 elm-explorations + 1 eco-divergence); JS E2E 7/7; JS kernel-override tests 33/33; then stops at
  the known `run-compiler-io-tests` failure (`a --local-package seen for the first time is copied into
  the package cache`: the 0.3.0 version mismatch, not this plan). The first run of this gate failed the
  7 JS E2E tests (the static-`Html` `main` above); the second, after the fix, is the one reported.
- Stock Elm `run-elm-e2e.js --project elm-explorations --filter LinearAlgebra`: 7/7.
- `check-jvm`: green (kernel table "1 elm-explorations modules in 1 rows, three copies agree", the
  `kernel-binding` lowering fixture, `MJSTest` 21 checks 0 failures, fixtures 243/243).
- JVM E2E `TEST_FILTER=LinearAlgebra --target jvm-e2e-full`: 8/8, 0 unresolved kernels.
- `elm-tests`: 22,674 passed, 0 failed.
- `scripts/explorations-kernel-inventory.py --allow-missing`: linear-algebra 86 native, 86 JVM,
  86 CSV rows agree. `check-kernel-alias-arity.py`: 0 disagreements. `check-kernel-opaque.py` still
  fails only on the pre-existing test/benchmark/webgl types (for 05, 06, 08); no linear-algebra line.
- First E2E check (Unverified list): `Math.Vector3.i/j/k` pass doubles natively and on the JVM
  (`i getX == 1: True`, `i: "{ 0 = 1, 1 = 0, 2 = 0 }"`). Only the default mono engine was run.
- FMA: a scratch build of `MJSExports.cpp` with `-march=x86-64-v3` has 0 `vfmadd` with the pragma only,
  0 with the flag only and 216 with neither; the contracted `inverse(M)` differs from node at
  elements 7 and 10, the uncontracted one equals node (the unit test's canary).

**Not verified.** The `release` preset run (no musl toolchain here); macOS arm64 and clang-cl
builds; native AOT of the E2E suite (`ECO_AOT_PACKAGES`), though the step-8 programs were built AOT;
the substitution mono engine on `i/j/k`; the full gate, `build-validate` and bootstrap (not run, by
the series' rules).

**For later sub-plans.** `Eco::TensorOps::newF64` / `f64` (header-only; keep it so, Design 10);
`Elm_Kernel_MJS_*` symbols and `eco.kernel.explorations.linearalgebra.MJS`; the four types are F64
tensors `[2]`, `[3]`, `[4]`, `[4,4]` (Mat4 column-major); a kernel-built record prints sorted by field
name natively, unlike Elm (a webgl or test kernel that builds records in JS meets the same divergence);
a top-level `Float` is not memoized natively (benchmark programs should use such a value once).
