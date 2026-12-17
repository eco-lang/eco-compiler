---
status: partial
updated: 2026-12-16
remaining: "the TensorOps FMA canary on a contracting preset (release or mac-build) is not run; TensorProps.elm is compiled only, it runs under eco test once track C (09-12) lands"
---

# eco 0.3.0 explorations 04: the `Tensor` module of eco/experimental

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline B3 and B4, decision D7).

**Depends on:**
- 02 (`Tag_Tensor`, `ElmTensor`, `alloc::allocTensorBlank`, `==`, hash v7, the printer forms,
  `eco.runtime.ElmTensor`).
- 03 for the `Tensor.Math` conversions only (a `Vec3` must already be a tensor natively and on the
  JVM). The rest of this plan does not need 03.
- 01 for the test project `test/eco-elm-explorations` and its registration on the three backends.

**Depended on by:** 03 (includes `TensorOps.hpp`), 13 (Route 1 builds on this API).

> **Ruling applied (U4, 2026-12-16).** eco/experimental gains two package dependencies:
> - `elm/bytes`, for `Tensor.toBytes`/`fromBytes`, which live in `Tensor`;
> - `elm-explorations/linear-algebra`, for the conversions, which live in the exposed module
>   `Tensor.Math` (`fromVec2/3/4`, `fromMat4`, `toVec2/3/4`, `toMat4`).
>
> Consequences, all carried out in steps 2, 10 and 13:
> - Every project that depends on eco/experimental (for `Dynamic` or `Json.Auto` too) must list both
>   packages in its dependencies (direct or indirect), and needs them in its package cache (offline
>   users included). In-tree that means:
>   - `examples/benchmarks/elm.json` (built by `compiler/CMakeLists.txt` target
>     `eco-system-examples` with `--local-package eco/experimental`);
>   - `test/eco-system/elm.json`, whose dependency list is also copied by
>     `test/scripts/js-kernel-overrides.test.js` and used by the node-addon and JVM corpus
>     scripts (`test/embed/run-node-addon-tests.sh`, `jvm-compile-corpus.sh`,
>     `jvm-bootstrap-smoke.sh`, `jvm-box-census-programs.sh`).
>
>   Both already list `elm/bytes` as a direct dependency; only
>   `elm-explorations/linear-algebra 1.0.3` (indirect) is new.
> - There is no artifact bake step. `experimental-kernel/artifacts.dat` and
>   `typed-artifacts.dat` are caches that the compiler writes in-tree on first use
>   (`compiler/CMakeLists.txt`, `ADDITIONAL_CLEAN_FILES`). After the `elm.json` change, delete
>   them (or build `clean`) so that a stale cache without the new dependencies is not used. The
>   memory note on stale local-package stage caches applies.

## Current state (verified 2026-12-16)

### How `Dynamic` is wired (the recipe to copy)

- **Package:** `experimental-kernel/elm.json`: `"name": "eco/experimental"`, `"version": "1.0.0"`,
  `"exposed-modules": ["Dynamic", "Json.Auto"]`, dependencies `elm/core`, `elm/json`.
  Sources `src/Dynamic.elm`, `src/Dynamic/Internal.elm`, `src/Json/Auto.elm`.
- **Elm to kernel:** only `Dynamic/Internal.elm` has `import Eco.Kernel.Dynamic`; it wraps each kernel
  in an annotated, eta-expanded top-level function (`from v = Eco.Kernel.Dynamic.from v`).
- **Native:** `src/eco-experimental/Dynamic/DynamicExports.cpp`: includes `"eco-system/Core/Core.hpp"`,
  `"allocator/DynamicHeap.hpp"`, `"allocator/RootedSlots.hpp"`, `"allocator/RuntimeExports.h"`, ...;
  helpers in an anonymous namespace; exports in `extern "C" { ... }`, boxed values as `uint64_t`
  (`enc`/`dec` from Core.hpp), Int `int64_t`, Float `double`, bodies in `ECO_KERNEL_GUARD(...)`
  (`eco-kernel/src/eco-kernel/KernelExports.h`); symbols `Eco_Kernel_Dynamic_<name>`.
- **CMake** (`experimental-kernel/CMakeLists.txt`): `function(eco_experimental_module mod)` makes
  `EcoExperimental_${mod}` STATIC with PUBLIC includes `${CMAKE_CURRENT_SOURCE_DIR}/src`,
  `${ECO_SYSTEM_INCLUDE_DIR}`, `${RUNTIME_INCLUDE_DIR}`, `${ECO_KERNEL_INCLUDE_DIR}` and links
  `EcoSystem_Core`; `eco_experimental_module(Dynamic src/eco-experimental/Dynamic/DynamicExports.cpp)`;
  the `EcoExperimental` INTERFACE umbrella; a check that every name in `ECO_EXPERIMENTAL_MODS` has a
  target.
- **`ECO_EXPERIMENTAL_MODS`** (`runtime/src/codegen/CMakeLists.txt`:
  `set(ECO_EXPERIMENTAL_MODS Dynamic JsonAuto CACHE INTERNAL ...)`) feeds `EcoBootConfig.h`
  (`ecoExperimentalLibs()`, `glibcEcoExperimentalLibs()`), `ECO_BOOT_NATIVE_RUNTIME_DEPS`, the AOT link
  (`EcoNativeDriver.cpp` appends them to every program), the `eco` link (`compiler/CMakeLists.txt`),
  the `test` whole-archive link (`test/CMakeLists.txt` `eco_test_link_eco_system`) and the bundle
  installs (root `CMakeLists.txt`, Linux, Darwin, Windows, glibc tree). The JIT finds `Eco_Kernel_*`
  through the process search (`EcoJIT.cpp`), no per-symbol table.
- **JVM:** `experimental-kernel/jvm/src/eco/kernel/experimental/Dynamic.java`, `package
  eco.kernel.experimental`, `public static` methods named as the kernel. Binding row in
  `runtime/src/codegen/jvm/JvmSymbols.cpp`: `{"Eco_Kernel_", "eco/kernel/experimental/", "", "",
  {"Dynamic", "JsonAuto"}}` ("one in no row is an error"); copies in
  `test/scripts/jvm-check-kernel-abi.sh` and `test/scripts/jvm-e2e/report.js`, compared by
  `test/scripts/jvm-check-kernel-table.py`. Sources join `build/jvm/eco-runtime.jar` through
  `eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)`.
- **JS:** `src/Eco/Kernel/Dynamic.js`: a header comment of imports (`import Elm.Kernel.List exposing
  (Nil)`, `import Dynamic.Internal as Internal exposing (Witness)`), functions `_Dynamic_<name>`,
  `F2`/`F3` for more arguments, imports used as `__List_Nil`.
- **Compiler tables** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`): `kernelOwned` has
  `( "eco/experimental:Dynamic.Internal", "Dynamic" )`, `"Witness"`; `kernelUse` has
  `List.map (\n -> ( ( "Dynamic", n ), Inspects [ ... ] )) [ ... ]` and `transparentKernels`.
  A kernel that builds or reads Bytes or Maybe lists `( "elm/bytes:Bytes", "Bytes" )` or
  `( "elm/core:Maybe", "Maybe" )`. `scripts/check-kernel-opaque.py` flags every one-constructor type
  declared in a module that imports a kernel unless it is `kernelOwned` or `checkedSafe`.
  `design_docs/elm_kernel_functions.csv` has a row per kernel (header `Package,Kernel Function,C++
  Export,Referenced From,Visibility,Inspected Types,C++ Body,Evidence`).
- **Name clash rule:** `kernelUse` keys are `( home, name )` and JS names `_<Home>_<name>`, with no
  package; a kernel home must be unique across all kernel packages. `Tensor` is unused today
  (elm-explorations uses `MJS`, `WebGL`, `Texture`, `Test`, `HtmlAsJson`, `Markdown`, `Benchmark`).
  `test/scripts/check-kernel-homes.sh`, `check-kernel-c-symbols.sh` and `check-kernel-abi-bool.sh`
  scan elm-kernel, eco-kernel and system-kernel only, not experimental-kernel.
- **Tests:** Dynamic's are `test/eco-system/src/Dynamic*Test.elm`, with `-- CHECK:` lines,
  `-- SKIP-JS:`, `-- EXIT:`; recorded with `node test/scripts/run-js-e2e.js --project eco-system
  --record <Test>`. Native: `test/eco-system/EcoSystemTest.hpp` passes `--local-package
  eco/experimental=<repo>/experimental-kernel`; JVM: `test/scripts/run-jvm-e2e.js` `LOCAL_PACKAGES`
  and `test/jvm/manifest.tsv`; JS: `run-js-e2e.js` `projectSpecs` with `localPackages`.
- **Crashing:** native `eco_crash(HPtr message)` (`runtime/src/allocator/RuntimeExports.h`) writes
  `Elm runtime error: <msg>` and exits 1; the JVM's `eco.runtime.Rt.crash(msg)` does the same; JS
  kernels `throw new Error(msg)`.
- **Bytes:** native `alloc::allocByteBufferBlank`, `alloc::resolveBytesOrNull` + `alloc::byteBufferView`
  (`HeapHelpers.hpp`); JVM `eco.kernel.elm.bytes.ElmBytes` (`wrap`, `toByteArray`), empty is
  `Empty.INSTANCE`; JS a `DataView` (read through `byteOffset`/`byteLength`).
- **Lists and Maybe (native):** `alloc::listFromFloats`, `alloc::listFromInts`, `alloc::ListCursor`,
  `alloc::just`, `alloc::nothing` (`HeapHelpers.hpp`); rooting with `alloc::RootedSlots`.
- **Closures from a kernel:** `elm-kernel/src/DirectCall.hpp` (header-only; "one closure, called many
  times by a kernel that calls it once per element"), falling back to `eco_apply_closure_eval`.
  `system-kernel/CMakeLists.txt` gives `EcoSystem_FNV` the `../elm-kernel/src` include path; the same
  is needed here.
- **JS printing overrides:** `compiler/kernel-overrides/HashedDebug.js` (`kind kernel`, `requires
  Elm.Kernel.Debug`, `requires Eco.Kernel.FNV`, `package elm/core 1.0.5`) wraps `_Debug_toAnsiString`;
  regenerate `compiler/src/Compiler/GenerateJs/KernelOverride/Files.elm` with
  `node compiler/scripts/gen-kernel-overrides.mjs > compiler/src/Compiler/GenerateJs/KernelOverride/Files.elm`
  (plans/js-kernel-overrides.md). Override bodies are emitted raw and concatenated in **one scope**
  (sorted by file name), so every top-level `var` name must be unique across overrides:
  `HashedDebug.js` already defines `_KernelOverride_stockToAnsiString`. `FlatArrayEquality.js`
  (`requires Elm.Kernel.JsArray`) applies only when JsArray is in the bundle; Tensor's `==` does
  not rely on it (Design 6).
- **Floating point:** clang contracts `a*b + c` into an FMA by default wherever FMA exists: the
  release preset (`-march=x86-64-v3`), every macOS arm64 build, and clang-cl on Windows, where
  `/fp:precise` does not stop clang from contracting (see 03). No experimental target sets
  `-ffp-contract=off`.

## Design

### 1. Modules and names

| What | Name |
|---|---|
| Elm modules (exposed) | `Tensor`, `Tensor.Math` |
| Elm type | `Tensor.Tensor` (opaque, `type Tensor = Tensor`, kernel-owned), `Tensor.DType` (ordinary) |
| Kernel module | `Eco.Kernel.Tensor` (home `Tensor`) |
| Native | `experimental-kernel/src/eco-experimental/Tensor/TensorExports.cpp`, symbols `Eco_Kernel_Tensor_<name>`, target `EcoExperimental_Tensor` |
| Shared C++ | `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`, namespace `Eco::TensorOps`, header-only |
| JVM | `experimental-kernel/jvm/src/eco/kernel/experimental/Tensor.java` (class name fixed by the binding rule), over `eco.runtime.ElmTensor` |
| JS | `experimental-kernel/src/Eco/Kernel/Tensor.js`, functions `_Tensor_<name>` |
| Type ref | `( "eco/experimental:Tensor", "Tensor" )` in `kernelOwned` and `opaqueTypes` |

`Tensor.elm` imports the kernel itself (no `Internal` module): the Tensor type's printed name is
then `Tensor.Tensor`. `Tensor.Math` imports `Eco.Kernel.Tensor` too.

### 2. Validation lives in Elm; kernels crash only where D7 says arithmetic crashes

Every check whose failure is a `Maybe`/`Result` runs in Elm before the kernel call (shape lists are
short), so the kernels return plain values and never build `Maybe` except `inverse`, whose failure is
only known after computing. This keeps the JS, JVM and native kernels free of package-type layouts,
as Dynamic's are, and gives the three backends one copy of the validation logic. The kernels still
check their preconditions and crash with an internal message if Elm passed bad input (a defect, not
user error).

Crashes that D7 decided, with their exact messages (`<shape>` is `[d0,d1,...]`, `[]` for rank 0;
`<dtype>` the constructor name):
- `Tensor.add: shapes <a> and <b> do not broadcast` (and `sub`, `mul`, `div`);
- `Tensor.add: dtypes <x> and <y> differ` (all binary operations; no implicit promotion);
- `Tensor.add: Boolean tensors have no arithmetic` (`add`, `sub`, `mul`, `div`, `sum`, `mean`,
  `matmul`, `dot`, `outer`);
- `Tensor.matmul: shapes <a> and <b> do not match` (either is not rank 2, or the inner dimensions
  differ);
- `Tensor.dot: shapes <a> and <b> do not match` (not both rank 1 of equal length);
- `Tensor.outer: shapes <a> and <b> are not both rank 1`.

Natively these go through `eco_crash`, on the JVM `Rt.crash`, on JS `throw new Error(msg)`; each
backend prints the message, so a test checks the message text and `-- EXIT: 1`.

### 3. The Elm API (first cut, D7, with doc-comment semantics)

```elm
module Tensor exposing
    ( Tensor, DType(..)
    , fromList, fromIntList, fromFloatList, zeros, fill, range
    , shape, dtype, size, get, toList, toIntList
    , add, sub, mul, div, map, cast
    , reshape, transpose, slice, concat
    , sum, mean, max, argmax
    , matmul, dot, outer, inverse
    , toBytes, fromBytes
    )

{-| An immutable n-dimensional array of numbers: a shape (a list of dimensions, row-major), an
element type, and the elements. At most 8 dimensions and 2,147,483,639 elements (02's `kTensorMaxElements`). Shapes and element types
are run-time values. Functions whose result depends on a shape you pass return a `Maybe`; element-wise
arithmetic on shapes that do not broadcast, and `matmul` on mismatched shapes, end the program with a
message naming both shapes, as numpy raises. `==` compares element type, shape and elements (NaN is
never equal to NaN; -0 equals 0). `Debug.toString` prints `<tensor F64 [2,2] [1,2,3,4]>`.
-}

type Tensor = Tensor   -- never constructed in Elm (kernel-owned, HEAP_099)

{-| Element types. Every element reads as a `Float` (or an `Int` through `toIntList`). Writing a
Float into an integer or Boolean tensor converts it as the table below says. -}
type DType = F64 | F32 | I64 | I32 | U8 | Boolean
```

Construction:
- `fromList : DType -> List Int -> List Float -> Maybe Tensor` — shape, then the elements in row-major
  order, converted to the element type. `Nothing` when a dimension is negative, there are more than 8,
  the count exceeds `kTensorMaxElements`, or the list length differs from the product of the shape.
- `fromIntList : DType -> List Int -> List Int -> Maybe Tensor` — as `fromList` from Ints; exact for
  I64 (addition to D7, for integers above 2^53, which a Float cannot carry).
- `fromFloatList : List Float -> Tensor` — a rank-1 F64 tensor; total.
- `zeros : DType -> List Int -> Maybe Tensor` — `fill dtype shape 0`.
- `fill : DType -> List Int -> Float -> Maybe Tensor`.
- `range : Float -> Float -> Float -> Maybe Tensor` — `range start stop step`: rank-1 F64 with
  elements `start + toFloat i * step` for `i` from 0 while below `ceiling ((stop - start) / step)`;
  `Nothing` when `step` is 0 or NaN, or the count exceeds the limit.

Inspection:
- `shape : Tensor -> List Int`, `dtype : Tensor -> DType`, `size : Tensor -> Int` (element count,
  addition to D7).
- `get : List Int -> Tensor -> Maybe Float` — `Nothing` unless the index has one entry per dimension,
  each in range.
- `toList : Tensor -> List Float` (row-major), `toIntList : Tensor -> List Int` (each element as by
  `cast I64`, then exact; addition to D7).

Element-wise:
- `add`, `sub`, `mul`, `div : Tensor -> Tensor -> Tensor` — numpy broadcasting: shapes are aligned
  at their last dimension, each pair of dimensions must be equal or one of them 1, and the result
  takes the larger. Crash otherwise, or on different element types, or on Boolean. Arithmetic per
  type: F64 IEEE double; F32 computed in double and rounded to single (the same result as single
  arithmetic for `+ - * /`); I64, I32, U8 wrap around; integer `div` truncates toward zero, `x div 0`
  is 0, and the most negative value divided by -1 wraps to itself.
- `map : (Float -> Float) -> Tensor -> Tensor` — each element read as a Float, the result written
  back with the conversion table; same shape and type. The order of the calls is not specified.
- `cast : DType -> Tensor -> Tensor`.

Conversion table (Float written into an element):

| to | rule |
|---|---|
| F64 | unchanged |
| F32 | rounded to the nearest single (`Math.fround`) |
| I64 | NaN → 0; truncated toward zero; below -2^63 or at or above 2^63 → clamped to the bounds |
| I32 | JavaScript ToInt32: NaN and ±Infinity → 0, truncate, wrap modulo 2^32 |
| U8 | JavaScript ToUint8: NaN and ±Infinity → 0, truncate, wrap modulo 256 |
| Boolean | 0 for 0, -0 and NaN; 1 otherwise |

An Int written (`fromIntList`, `cast` from I64): I64 unchanged; I32 and U8 wrap; F64, F32 rounded
to nearest; Boolean 1 unless 0. Reading: F32 widens exactly; integers to the nearest double; Boolean
0 or 1.

Shape operations (each returns a new tensor; nothing is shared):
- `reshape : List Int -> Tensor -> Maybe Tensor` — same elements, new shape of the same count.
- `transpose : Tensor -> Tensor` — reverses the dimensions (rank 0 and 1 unchanged).
- `slice : List ( Int, Int ) -> Tensor -> Maybe Tensor` — per leading dimension, `(start, end)`
  with `0 <= start <= end <= dim`; dimensions not listed are kept whole; `Nothing` otherwise or when
  more pairs than dimensions are given.
- `concat : Int -> List Tensor -> Maybe Tensor` — along the given axis; `Nothing` for an empty list,
  an axis out of range, different element types or ranks, or other dimensions that differ.

Reductions (row-major order, left to right, starting from the first element; this order is part of
the contract, so all backends agree bit for bit):
- `sum : Tensor -> Float` — 0 for an empty tensor; integers are summed as doubles.
- `mean : Tensor -> Float` — `sum t / toFloat (size t)` (NaN when empty).
- `max : Tensor -> Maybe Float` — `Nothing` when empty; NaN if any element is NaN.
- `argmax : Tensor -> Maybe Int` — the row-major index of the first maximum (of the first NaN, if
  any); `Nothing` when empty.

Linear algebra:
- `matmul : Tensor -> Tensor -> Tensor` — `[m,k]` times `[k,n]` is `[m,n]`; each entry sums
  `a[i][p] * b[p][j]` for `p` from 0 upward, starting from the `p = 0` product (0 when `k` is 0).
  Crash on other shapes, different types, or Boolean.
- `dot : Tensor -> Tensor -> Float` — two rank-1 tensors of equal length, same order rule.
- `outer : Tensor -> Tensor -> Tensor` — rank-1 `[m]` and `[n]` give `[m,n]`.
- `inverse : Tensor -> Maybe Tensor` — a square rank-2 F64 or F32 tensor; Gauss-Jordan elimination with
  partial pivoting (largest absolute value in the column, the first on ties), computed in double;
  `Nothing` when a pivot is exactly 0, the tensor is not square rank 2, or its type is not F64 or F32.
  (Not bit-equal to `Math.Matrix4.inverse`, which uses cofactors.)

Bytes:
- `toBytes : Tensor -> Bytes` — the elements, row-major, little-endian, no header; Boolean as 0 or 1.
- `fromBytes : DType -> List Int -> Bytes -> Maybe Tensor` — `Nothing` for an invalid shape or a
  width that is not count times element width; a Boolean byte other than 0 becomes 1.

```elm
module Tensor.Math exposing (fromVec2, fromVec3, fromVec4, fromMat4, toVec2, toVec3, toVec4, toMat4)
{-| Zero-copy views between `elm-explorations/linear-algebra` and `Tensor`: natively and on the JVM
both are the same object, on JS the same `Float64Array`. A `Mat4` becomes an F64 tensor of shape [4,4]
holding the matrix column by column, so `Tensor.get [ i, j ] (fromMat4 m)` is the entry in row j+1,
column i+1: the tensor is the matrix's transpose. `toMat4 (fromMat4 m) == m`. -}
fromVec3 : Vec3 -> Tensor
toVec3 : Tensor -> Maybe Vec3   -- Just only for an F64 tensor of shape [3]
-- and likewise Vec2 [2], Vec4 [4], Mat4 [4,4]
```

### 4. Kernel functions (`Eco.Kernel.Tensor`)

The Elm functions above call these after validating; `dtype` crosses as its code (`F64` 0, `F32` 1,
`I64` 2, `I32` 3, `U8` 4, `Boolean` 5: 02's `TensorDType`), shapes and index lists as `List Int`.

| kernel | Elm type at the call | native signature |
|---|---|---|
| `fromList` | `Int -> List Int -> List Float -> Tensor` | `uint64_t (int64_t, uint64_t, uint64_t)` |
| `fromIntList` | `Int -> List Int -> List Int -> Tensor` | same |
| `fill` | `Int -> List Int -> Float -> Tensor` | `uint64_t (int64_t, uint64_t, double)` |
| `range` | `Float -> Float -> Int -> Tensor` (start, step, count) | `uint64_t (double, double, int64_t)` |
| `shape` | `Tensor -> List Int` | `uint64_t (uint64_t)` |
| `dtype`, `size` | `Tensor -> Int` | `int64_t (uint64_t)` |
| `getFlat` | `Int -> Tensor -> Float` | `double (int64_t, uint64_t)` |
| `toList` / `toIntList` | `Tensor -> List Float` / `List Int` | `uint64_t (uint64_t)` |
| `add`, `sub`, `mul`, `div` | `Tensor -> Tensor -> Tensor` | `uint64_t (uint64_t, uint64_t)` |
| `map` | `(Float -> Float) -> Tensor -> Tensor` | `uint64_t (uint64_t, uint64_t)` |
| `cast` | `Int -> Tensor -> Tensor` | `uint64_t (int64_t, uint64_t)` |
| `reshape` | `List Int -> Tensor -> Tensor` | `uint64_t (uint64_t, uint64_t)` |
| `transpose` | `Tensor -> Tensor` | `uint64_t (uint64_t)` |
| `slice` | `List Int -> List Int -> Tensor -> Tensor` (starts, ends) | `uint64_t (uint64_t, uint64_t, uint64_t)` |
| `concat` | `Int -> List Tensor -> Tensor` | `uint64_t (int64_t, uint64_t)` |
| `sum`, `max` | `Tensor -> Float` | `double (uint64_t)` |
| `argmax` | `Tensor -> Int` | `int64_t (uint64_t)` |
| `matmul`, `outer` | `Tensor -> Tensor -> Tensor` | `uint64_t (uint64_t, uint64_t)` |
| `dot` | `Tensor -> Tensor -> Float` | `double (uint64_t, uint64_t)` |
| `inverse` | `Tensor -> Maybe Tensor` | `uint64_t (uint64_t)` |
| `toBytes` | `Tensor -> Bytes` | `uint64_t (uint64_t)` |
| `fromBytes` | `Int -> List Int -> Bytes -> Tensor` | `uint64_t (int64_t, uint64_t, uint64_t)` |
| `fromVec2`, `fromVec3`, `fromVec4`, `fromMat4` | `Vec2 -> Tensor`, ... `Mat4 -> Tensor` | `uint64_t (uint64_t)`: returns its argument (native, JVM) |
| `toVec2`, `toVec3`, `toVec4`, `toMat4` | `Tensor -> Vec2`, ... `Tensor -> Mat4` (after Elm checked dtype and shape) | `uint64_t (uint64_t)`: returns its argument (native, JVM) |

`mean`, `zeros` and all validation are Elm.

**Eight monomorphic conversion kernels, decided (review 2026-12-16).** The draft's polymorphic
`fromMath : a -> Tensor` and `toMath : Tensor -> a` do not work with eco's kernel typing.
`Compiler.Type.PostSolve` gives each kernel function **one** type, "first usage wins", and gives
that entry type to every later reference. So a polymorphic `fromMath` used at `Vec2`, `Vec3`,
`Vec4` and `Mat4` would be typed at the first use (say `Vec2 -> Tensor`) everywhere. The other
three wrappers would then mono-specialise against the wrong parameter type. (Only a point-free
annotated alias keeps its own annotation, and the type checker cannot use that for four
different types of one kernel.)

So there are eight kernels, each used once, through an annotated point-free alias in
`Tensor.Math`:
- the `from*` aliases are exposed directly (`fromVec3 : Vec3 -> Tensor; fromVec3 = Eco.Kernel.Tensor.fromVec3`);
- the `to*` aliases are private (`unsafeToVec3`) behind the exposed checked function
  (`toVec3 t = if dtype t == F64 && shape t == [ 3 ] then Just (unsafeToVec3 t) else Nothing`).

Natively and on the JVM, each body returns its argument. On JS, `fromVec3 v` is
`_Tensor_make(0, [3], v)` and `toVec3 t` is `t.d` (Design 6).

### 5. `TensorOps.hpp` (owned here; 03 includes it)

Header-only, `inline` only, includes `allocator/Heap.hpp`, `allocator/HeapHelpers.hpp`,
`allocator/RootedSlots.hpp`, nothing from a kernel folder. Namespace `Eco::TensorOps`:
- `struct Shape { u32 rank; i64 dims[kTensorMaxRank]; i64 count() const; }`, `shapeOf(const ElmTensor*)`,
  `shapeText(const Shape&)` (for messages), `broadcast(const Shape&, const Shape&, Shape*)`.
- Allocation: `newTensor(u8 dtype, const Shape&, u8** data)` and 03's core `newF64`, `f64`.
- Conversions: `readF64(u8 dtype, const u8* data, i64 i)`, `writeFromF64(...)`, `writeFromI64(...)`
  implementing the table of Design 3 (ToInt32, ToUint8 and the I64 clamp written out, not C casts,
  whose out-of-range behaviour is undefined).
- Kernels' bodies as templates over the element type: `binary<Op>`, `mapIndex`, `reduceSum`,
  `argmaxFirst`, `matmul`, `inverseGaussJordan`, `transposeCopy`, `sliceCopy`, `concatCopy`.
- **GC discipline:** compute the result shape, allocate the result with the operands rooted
  (`RootedSlots`), then re-resolve every operand and write. In `map`, root the input and the output
  and re-read both data pointers after every callback, which may collect; never keep a raw element
  pointer across an allocation or a call into Elm.
- **No FMA (ruling M6):** every inline function in `TensorOps.hpp` that does floating-point
  arithmetic begins its body with `#pragma clang fp contract(off)`. The pragma is legal at the start
  of a compound statement and is scoped to that body, so it neither leaks into includers nor
  depends on their flags. `EcoExperimental_Tensor` and 03's MJS target also compile with
  `-ffp-contract=off` (`/clang:-ffp-contract=off` under clang-cl).
- **Reduction order** is part of the contract (Design 3): no reassociation, no vectorised
  reduction, no parallel sum.

### 6. JS representation

```js
// A tensor: dtype code, rank, shape (a JS array), data (a typed array of exactly count elements).
function _Tensor_make(dtype, shape, data)
{
	return { $: 'Tensor_elm_builtin', a: dtype, b: shape.length, c: shape, d: data };
}
```
- Data arrays: F64 `Float64Array`, F32 `Float32Array`, I64 `BigInt64Array` (stores wrap modulo 2^64
  as natively; values cross to Elm as `Number(x)`, exact up to 2^53, as Elm Ints on JS are), I32
  `Int32Array`, U8 and Boolean `Uint8Array`.
- **`==`** needs no override. Stock `_Utils_eqHelp` returns true on `x === y`, then walks
  `for (var key in x)` in insertion order: `$`, `a` (dtype), `b` (rank), `c` (shape), `d` (data).
  It compares numbers and BigInts with `===`, and returns false at the first difference. It walks
  only `x`'s keys, so the argument rests on the **order**:
  - the rank `b` is compared before the shape array `c`, so two shapes reaching the walk have the
    same length;
  - the shape is compared before the data `d`, so two data arrays reaching it have the same count.

  So `==` gives D7's result (NaN unequal, -0 equals 0) without `FlatArrayEquality.js`, which
  applies only when JsArray is linked. `_Tensor_make` must therefore always build the object
  literal with exactly this key order.
- **Hash:** `FNV.js` hashes an object with a `$` as a custom value over its keys; sound, no change.
- **`Debug.toString`:** a new override `compiler/kernel-overrides/TensorDebug.js`
  (`kind kernel`, `requires Elm.Kernel.Debug`, `requires Eco.Kernel.Tensor`, `package elm/core 1.0.5`),
  modelled on `HashedDebug.js`: `value.$ === 'Tensor_elm_builtin'` prints the Tensor form. Its saved
  stock function needs its own name (`_KernelOverride_tensorStockToAnsiString`), because override
  bodies share one scope with `HashedDebug.js`'s `_KernelOverride_stockToAnsiString`. When both
  overrides apply, they chain in file-name order (`HashedDebug.js` wraps first, then
  `TensorDebug.js` wraps the result), so a Hashed holding a tensor prints through both. The
  override's test covers that case.
- **Zero copy with MJS:** `fromVec3 v` is `_Tensor_make(0, [3], v)` (the same `Float64Array`);
  `toVec3 t` is `t.d`. Tensor data arrays are always dense and never written after creation, so
  sharing is safe (MJS never writes its arguments; 03 verified).

### 7. The printed form (02 Design 7's "Tensor form")

`<tensor DTYPE SHAPE ELEMENTS>`: `DTYPE` the constructor name; `SHAPE` and `ELEMENTS` as Elm prints
a list (`[2,2]`, `[1,2,3,4]`, `[]`), elements row-major; Floats as JS prints a number (native
`print_float`), F32 widened first; integers exactly (I64 too: JS prints the BigInt); Boolean `True` /
`False`. Example: `Debug.toString (Tensor.fromFloatList [ 1, 2.5 ])` is `<tensor F64 [2] [1,2.5]>`.

### 8. B4: speed (decided after 03's numbers)

Only if 03's step-8 numbers, or a Tensor benchmark added then, call for it:
- Element-wise loops in `TensorOps.hpp` written so clang vectorises them (plain counted loops over
  `double*`/`float*`, no intrinsics); this changes no result.
- A blocked `matmul` that tiles `i` and `j` but keeps, for every output entry, the `p` loop ascending
  from 0, so the results are unchanged.
- Reductions are never vectorised (Design 5). No BLAS (decided).

## Steps

1. **`TensorOps.hpp`** (Design 5); if 03 created the core already, extend it.
2. **Elm:** `experimental-kernel/src/Tensor.elm` and `experimental-kernel/src/Tensor/Math.elm` with
   the API and doc comments of Design 3; add both to `exposed-modules`; add `elm/bytes` and
   `elm-explorations/linear-algebra` (1.0.3 <= v < 2.0.0) to the `experimental-kernel/elm.json`
   dependencies (ruling U4). `dtypeCode`/`dtypeOf` are private helpers mapping `DType` to and from
   0-5. Then delete `experimental-kernel/artifacts.dat` and `typed-artifacts.dat` (stale caches).
3. **Native kernels:** `experimental-kernel/src/eco-experimental/Tensor/TensorExports.cpp` in
   `DynamicExports.cpp`'s style (anonymous-namespace helpers, `extern "C"`, `ECO_KERNEL_GUARD`), the
   table of Design 4. Crashes through `eco_crash` with the messages of Design 2. `map` through
   `DirectCall` with the `eco_apply_closure_eval` fallback.
4. **CMake:** `eco_experimental_module(Tensor src/eco-experimental/Tensor/TensorExports.cpp)`;
   `target_include_directories(EcoExperimental_Tensor PRIVATE ${CMAKE_SOURCE_DIR}/elm-kernel/src)`
   (for `DirectCall.hpp`, as `EcoSystem_FNV` does); `target_compile_options(EcoExperimental_Tensor
   PRIVATE $<IF:$<CXX_COMPILER_FRONTEND_VARIANT:MSVC>,/clang:-ffp-contract=off,-ffp-contract=off>)`
   (clang-cl's `/fp:precise` does **not** prevent contraction; the per-body pragma of Design 5 is
   the primary guard);
   `set(ECO_EXPERIMENTAL_MODS Dynamic JsonAuto Tensor ...)` in `runtime/src/codegen/CMakeLists.txt`.
   Every consumer of the list follows by itself; reconfigure (new source file: CMake globs at
   configure time).
5. **JVM:** `experimental-kernel/jvm/src/eco/kernel/experimental/Tensor.java`, one `public static`
   method per kernel (`double` for Float, `long` for Int, `Object` otherwise), over
   `eco.runtime.ElmTensor`. Lists: read `eco.runtime.Cons`, build with `Shapes.cons`. Maybe:
   `Empty.INSTANCE` / `Shapes.customO(0, t)`. Bytes: `ElmBytes.wrap`, `ElmBytes.toByteArray`. Crash:
   `throw Rt.crash(msg)`. The conversion table written out (Java's `(int)` and `(long)` casts saturate,
   so ToInt32/ToUint8 are explicit). Add `"Tensor"` to the experimental row of `JvmSymbols.cpp`
   `kernelBindingRules()`, and to the copies in `jvm-check-kernel-abi.sh` and `jvm-e2e/report.js`.
6. **JS:** `experimental-kernel/src/Eco/Kernel/Tensor.js`, header
   ```
   /*
   import Elm.Kernel.List exposing (Nil, fromArray, toArray)
   import Maybe exposing (Just, Nothing)
   */
   ```
   functions `_Tensor_<name>` (`F2`/`F3` as the arity needs), Design 6's representation, the
   conversion table on typed arrays (an `Int32Array`/`Uint8Array` store already does ToInt32/ToUint8),
   crashes `throw new Error(msg)`. Bytes as a `DataView` over a fresh `ArrayBuffer`, little-endian.
7. **JS override:** `compiler/kernel-overrides/TensorDebug.js`; regenerate `KernelOverride/Files.elm`;
   add it to plans/js-kernel-overrides.md's override table.
8. **Compiler tables** (`Visibility.elm`):
   - `kernelOwned` and `opaqueTypes`: `( "eco/experimental:Tensor", "Tensor" )`, commented "an
     ElmTensor (HEAP_099) built and read by TensorExports.cpp, Tensor.java, Tensor.js".
   - `kernelUse`: every kernel `Inspects [ ( "eco/experimental:Tensor", "Tensor" ) ]`, plus
     `( "elm/bytes:Bytes", "Bytes" )` for `toBytes`/`fromBytes`, `( "elm/core:Maybe", "Maybe" )` for
     `inverse`, and for each of the eight conversion kernels its one linear-algebra type
     (`( "elm-explorations/linear-algebra:Math.Vector3", "Vec3" )` and so on) beside Tensor.
   - `design_docs/elm_kernel_functions.csv`: a row per kernel, as Dynamic's.
   - Optional, measured first: audited `Facts.elm` rows (`( "Eco", "Tensor", name )`) for the pure,
     non-allocating ones (`dtype`, `size`, `getFlat`, `sum`, `max`, `argmax`, `dot`).
9. **Checker coverage:** extend `test/scripts/check-kernel-homes.sh`, `check-kernel-c-symbols.sh` and
   `check-kernel-abi-bool.sh` to scan `experimental-kernel/` (and `elm-explorations-kernel/`, with 01),
   so a home clash with `Tensor` is caught; run them and `scripts/check-kernel-opaque.py`.
10. **Test project dependencies:** `test/eco-elm-explorations/elm.json` (01) must list
    `eco/experimental` (as a local package on all three runners: native `--local-package`,
    `run-jvm-e2e.js` `LOCAL_PACKAGES`, `run-js-e2e.js` `localPackages`), `elm-explorations/linear-algebra`
    and `elm/bytes`. `test/eco-system/elm.json` and `examples/benchmarks/elm.json` gain
    `elm-explorations/linear-algebra 1.0.3` as an indirect dependency (both already have
    `elm/bytes` as a direct one). Check the tools that reuse those projects' dependencies: the
    `eco-system-examples` target, `test/scripts/js-kernel-overrides.test.js`,
    `test/embed/run-node-addon-tests.sh`, and the JVM corpus scripts.
11. **Tests** (below).
12. **Docs:** `experimental-kernel/README.md` (the module, the crash rules, the JS divergence of I64
    above 2^53); `docs/` page if eco/experimental has one; plans/eco-experimental-package.md gets a
    line pointing here.
13. **Bundle:** nothing new to install (the C++ ships in `EcoExperimental_Tensor`, the Elm and JS
    with the package sources). Check that a bundled eco resolves eco/experimental with its new
    dependencies from a package cache.

## Tests

All E2E programs in `test/eco-elm-explorations/src/`, run on native, JVM and JS:
- `TensorConstructTest.elm`: every constructor, valid and each `Nothing` case; the conversion table
  (NaN, ±Infinity, 2^31, -2^31 - 1, 2^63, 255.9, -1 into each dtype); `fromIntList` with
  `2^53 + 1` into I64 and back through `toIntList` (`-- SKIP-JS:` for that one line's test, as JS
  Ints round; or a separate test with a `-- DIVERGENCE:` note).
- `TensorShapeTest.elm`: `reshape`, `transpose`, `slice`, `concat`, `get`, all `Nothing` cases.
- `TensorArithmeticTest.elm`: broadcasting cases (`[2,3]+[3]`, `[2,1]+[1,3]`, scalar `[]`), each
  dtype's wrap-around, integer division by 0, F32 rounding, `map`, `cast`.
- `TensorReduceTest.elm`: `sum`/`mean`/`max`/`argmax`, empty tensors, NaN, a -0 sum.
- `TensorLinalgTest.elm`: `matmul`, `dot`, `outer`, `inverse` of an integer-valued invertible matrix
  (exact result), of a singular one (`Nothing`), of a non-square one.
- `TensorEqualityTest.elm`: D7 equality: separate equal tensors, NaN, -0, different dtype same values,
  same count different shape; inside lists and records; `Debug.toString` of each dtype and rank 0.
- `TensorBytesTest.elm`: `toBytes`/`fromBytes` round trips per dtype, read back with `Bytes.Decode`
  little-endian.
- `TensorMathTest.elm`: `Tensor.Math` round trips; `get [i,j] (fromMat4 m)` is the transpose; `toVec3`
  of the wrong shape or dtype is `Nothing`; a converted `Vec3` still works with `Math.Vector3.add`.
- Crash tests, one program each (`-- EXIT: 1`, `-- CHECK:` the message):
  `TensorCrashBroadcastTest.elm`, `TensorCrashDtypeTest.elm`, `TensorCrashMatmulTest.elm`,
  `TensorCrashBooleanTest.elm`.
- `TensorJsonAutoTest.elm` (native and JVM): `Json.Auto.encode` of a record holding a tensor writes the
  sentinel; a port carrying a tensor is a compile error (`-- COMPILE-ERROR:`), as for other opaque
  types.
- `TensorLargeTest.elm`: a 10^6-element tensor through `add`, `sum` and `reshape` in a loop (exercises
  02's YLOS placement and minor-time reclamation; checks the result only).

**Expected outputs.** Stock Elm cannot compile `Eco.Kernel.*`, so record with eco's JS backend:
`node test/scripts/run-js-e2e.js --project eco-elm-explorations --record <Test>`, then **review every
line by hand** against Design 3 (the JS kernel is ours, not an oracle). Use integer-valued inputs where
exact answers are known. Native and JVM must match the recorded lines.

**Property suite** `test/eco-elm-explorations/tests/TensorProps.elm` (elm-explorations/test fuzzers):
`reshape` round trips, `transpose (transpose t) == t`, broadcasting commutes for `add`/`mul`,
`fromBytes (toBytes t) == Just t`, `sum` of `concat` equals the sum of sums for integer data. It runs
under `eco test` once track C (plans 09-12) lands; until then it is compiled only.

**Unit:** `test/kernel/TensorOpsTest.cpp` (suite `TensorOps`) for the conversion table, broadcasting
and Gauss-Jordan directly; JVM self-test `test/jvm/selftest/eco/kernel/experimental/TensorTest.java`
for the same conversion table (Java's saturating casts are the trap).

## Gates

Targeted only; each command once, output to a file:

```bash
cmake --preset build && cmake --build build --target test 2>&1 | tee /tmp/b04-build.txt
./build/test/test --filter TensorOps 2>&1 | tee /tmp/b04-unit.txt
TEST_FILTER=Tensor cmake --build build --target full 2>&1 | tee /tmp/b04-e2e.txt
node test/scripts/run-js-e2e.js --project eco-elm-explorations --filter Tensor 2>&1 | tee /tmp/b04-js.txt
cmake --build build --target check-jvm 2>&1 | tee /tmp/b04-jvm.txt
cmake --build build --target elm-tests 2>&1 | tee /tmp/b04-elm-tests.txt   # Visibility.elm, Files.elm changed
scripts/check-kernel-opaque.py 2>&1 | tee /tmp/b04-opaque.txt
```

Read the JS runner's own totals and grep for `FAIL` (its exit code was unreliable until 2026-12-09).
JVM E2E of the new suite at the series-end `full-jvm`, unless the JVM runner takes a filter. The full
gate, `build-validate` and bootstrap run once at the end of the series on the user's go.

## Corrections to the outline

1. B3.5 / D7 "conversions to and from Bytes, and to and from Math.*" add two package dependencies to
   eco/experimental (ruling U4), and the conversions are eight monomorphic kernels (Design 4).
2. B3.4: the kernel needs `Inspects` entries for Bytes, Maybe and the four linear-algebra types, not
   only the Tensor type.
3. B3.2 JVM file: `eco.kernel.experimental.Tensor` is the kernel class; the runtime value class is 02's
   `eco.runtime.ElmTensor`.
4. D7 lists `fromList` and `fromFloatList` without types; this plan fixes `fromList : DType -> List Int
   -> List Float -> Maybe Tensor` and adds `fromIntList`, `toIntList`, `size` and `cast` (without
   `cast` only F64 tensors could be made by most constructors; without the Int variants I64 values above
   2^53 could not enter or leave).
5. D7 says nothing about mixed element types or Boolean arithmetic; this plan crashes on both, with
   messages, in line with "arithmetic stays plain".
6. The kernel-checking scripts do not cover `experimental-kernel/`; step 9 extends them.
7. B3.6's "property suite run with eco test" cannot run before track C.

## Cross-plan contracts (owned here)

- Elm: modules `Tensor`, `Tensor.Math` in eco/experimental; type ref
  `( "eco/experimental:Tensor", "Tensor" )`; `DType = F64 | F32 | I64 | I32 | U8 | Boolean`, codes 0-5
  equal to 02's `TensorDType`.
- Kernel home `Tensor`: C `Eco_Kernel_Tensor_<name>`, Java `eco.kernel.experimental.Tensor`, JS
  `_Tensor_<name>`; names as in Design 4.
- `TensorOps.hpp`: `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`, `Eco::TensorOps`,
  header-only, compiled with `-ffp-contract=off` wherever included.
- Printed form `<tensor DTYPE SHAPE ELEMENTS>` (02 prints it natively and on the JVM; the JS override
  here).
- JS value `{ $: 'Tensor_elm_builtin', a: dtype, b: rank, c: shape, d: data }` (13's Route 1 reads it on
  JS only if it ever targets JS; it does not in 0.3.0).
- Reduction and matmul order rules of Design 3 (13 compares MAX results against them with a
  tolerance, not bit for bit).

## Unverified / risks

- **JS limits:** the largest `Float64Array`/`BigInt64Array` the eco node version allows was not
  checked; `TensorLargeTest` stays at 10^6 elements. If node allows fewer than `kTensorMaxElements` (2,147,483,639), JS fails
  earlier than the common limit (a documented divergence).
- **`BigInt64Array` speed** on JS is poor; I64 is for correctness, not speed, on JS.
- **Property suite under elm-test-rs:** whether the `elm-stock-post-processed` wrapper links
  `Eco.Kernel.Tensor` for a stock-compiled test bundle is unknown; the plan does not depend on it.
- **Bit agreement under contraction**: Design 5 makes the per-body pragma mandatory, so a TU
  without the flag does not contract inside `TensorOps.hpp`. Unverified: that every FP-computing
  inline function has the pragma. A unit case in `TensorOps` built on a contracting preset
  (release, or mac-build) checks one product-sum.
- **`max` as a top-level name in `Tensor`** shadows `Basics.max` inside the module (allowed in Elm
  0.19, as `String.toFloat` shadows `Basics.toFloat`). Inside `Tensor.elm`, use `Basics.max` when
  the Float maximum is meant.

## Review (2026-12-16)

Adversarial review against the kernel ABI, `PostSolve`/`KernelTypes`, the override mechanism,
stock `Utils.js`/`Debug.js` and the master rulings. Changes:

- **PROBLEM note.** Replaced by ruling U4 and its traced consequences:
  - the in-tree projects and tools that depend on eco/experimental;
  - the draft's "artifacts.dat bake step" does not exist (the caches are in-tree and written on
    use), so the stale-cache deletion replaces it.
- **`fromMath`/`toMath`.** Replaced by eight monomorphic kernels. A polymorphic kernel cannot
  serve four types under PostSolve's first-usage-wins rule.
- **JS `==`.** The argument now rests on the key order (rank before shape before data), not on
  `FlatArrayEquality.js`, which applies only with JsArray.
- **JS override.** It needs a unique top-level name, because override bodies share one scope with
  `HashedDebug.js`. The chaining with `HashedDebug.js` is now stated.
- **FMA (M6).** The claim "MSVC `/fp:precise` is already non-contracting" is wrong for clang-cl,
  and macOS arm64 always contracts. The per-body pragma is now mandatory, and the flag uses a
  clang-cl spelling.
- Added the risk of `max` shadowing `Basics.max`.
- The element limit is now 02's corrected `kTensorMaxElements` (2,147,483,639), not 2^31 - 1.

Verified and left as written:
- the Dynamic wiring recipe (`eco_experimental_module`, `ECO_EXPERIMENTAL_MODS`, the experimental
  binding row with `{"Dynamic", "JsonAuto"}`);
- `eco_crash` / `Rt.crash`;
- the Bytes and list helpers;
- the checker scripts' scope (elm-, eco- and system-kernel only);
- `FNV.js` on the JS tensor object: it hashes as a custom value; BigInts contribute nothing,
  which is sound;
- the `Visibility.elm` row formats.

Unverified:
- node's typed-array maximum;
- whether `elm-stock-post-processed` links `Eco.Kernel.Tensor` for the property suite;
- that a bundled eco resolves eco/experimental's new dependencies offline;
- **which plan runs `TensorProps.elm` under `eco test`.** No plan of 09-12 names it; reported to
  the master.

## Implementation notes (2026-12-16)

### What was built

- **Elm:** `experimental-kernel/src/Tensor.elm` (the API of Design 3 with doc comments; validation in
  Elm, one annotated `kernel*` wrapper per kernel that takes a code or validated input) and
  `src/Tensor/Math.elm` (eight point-free conversion aliases; `toVecN`/`toMat4` check dtype and shape).
  `elm.json`: exposed `Tensor`, `Tensor.Math`; dependencies `elm/bytes 1.0.0 <= v < 2.0.0` and
  `elm-explorations/linear-algebra 1.0.3 <= v < 2.0.0` (U4).
- **Native:** `src/eco-experimental/Tensor/TensorOps.hpp` (03's header extended: shapes, broadcasting,
  the conversion table, element arithmetic, reductions, matmul/dot, Gauss-Jordan, transpose, slice,
  concat; header-only, `#pragma clang fp contract(off)` in every FP body) and `TensorExports.cpp`
  (38 `Eco_Kernel_Tensor_*` exports, `ECO_KERNEL_GUARD`, file-level pragma, `-ffp-contract=off` on the
  target); `eco_experimental_module(Tensor ...)`, `ECO_EXPERIMENTAL_MODS ... Tensor`.
- **JVM:** `experimental-kernel/jvm/src/eco/kernel/experimental/Tensor.java` (same algorithms; explicit
  ToInt32/ToUint8/I64 clamp instead of Java's saturating casts); binding rows in `JvmSymbols.cpp`,
  `jvm-check-kernel-abi.sh`, `jvm-e2e/report.js`, `runtime/jvm/README.md`.
- **JS:** `src/Eco/Kernel/Tensor.js` (typed arrays, BigInt64Array for I64, `Math.imul` for I32,
  matmul/dot through one-element typed scratch arrays so each step rounds as natively) and
  `compiler/kernel-overrides/TensorDebug.js` (the Tensor form; chains after `HashedDebug.js`);
  `Files.elm` regenerated; `plans/js-kernel-overrides.md` table row.
- **Compiler:** `Visibility.elm`: `( "eco/experimental:Tensor", "Tensor" )` in `opaqueTypes` and
  `kernelOwned`; `inspectingKernels` rows for all 38 kernels (Tensor; plus Bytes, Maybe or the
  linear-algebra type where they touch one). No `Facts.elm` rows (none measured; no `cseSafe` on an
  allocating kernel).
- **Checkers:** `check-kernel-homes.sh` gains the eco/experimental homes set (disjoint from all others;
  negative-tested with a dummy `Stream.js`), `check-kernel-c-symbols.sh` scans
  `libEcoExperimental_*.a`, `check-kernel-abi-bool.sh` scans `experimental-kernel/src`.
  `design_docs/elm_kernel_functions.csv`: 38 rows.
- **Printed dtype:** 02's native and JVM printers said `Bool`; renamed `Boolean` (the constructor name)
  in `RuntimeExports.cpp print_tensor` and `ElmTensor.DTYPE_NAMES`, with their two unit expectations.
- **Projects (U4):** `test/eco-elm-explorations` has `elm/bytes` direct; `test/eco-system` and
  `examples/benchmarks` list `elm-explorations/linear-algebra 1.0.3` indirect.
- **Docs:** `experimental-kernel/README.md` (modules, error rules, I64-on-JS and Bytes limits),
  `docs/jvm-backend.md`, a pointer in `plans/eco-experimental-package.md`.
- **Tests:** 16 E2E programs in `test/eco-elm-explorations/src/` (+ `TensorTestHelp.elm`): Construct,
  Shape, Arithmetic, Reduce, Linalg, Equality, Bytes, Math, four Crash tests, Int64Exact (SKIP-JS),
  JsonAuto (SKIP-JS), PortType (COMPILE-ERROR, SKIP-JS), Large (10^6 elements x 50). Expected lines
  recorded with eco's JS backend and reviewed by hand against Design 3. Unit suite `TensorOps`
  (`test/kernel/TensorOpsTest.cpp`, 7 cases incl. an FMA canary and 10^5 kernel calls under the smallest
  nursery), JVM self-test `TensorTest.java` (65 checks), two TensorDebug cases in
  `js-kernel-overrides.test.js`, property suite `test/eco-elm-explorations/tests/TensorProps.elm`
  (compiled: "Success! Compiled 1 module"; not run). `test/jvm/manifest.tsv` regenerated (16 rows).

### Deviations

- `mean` is its own kernel (so its Boolean crash names `Tensor.mean`); 38 kernels, not 37.
- Broadcasting follows numpy exactly, including `1` against `0` giving `0`.
- `matmul`, `dot` and `outer` compute each step in the element type's arithmetic (as `add`/`mul`);
  `inverse` keeps the input dtype (F64 or F32) and returns `Just` an empty tensor for `[0,0]`.
- A result past 2,147,483,639 elements crashes with `Tensor.<op>: the result would have N elements,
  more than 2147483639` (broadcast, matmul, outer; Elm-side checks cover the constructors).
- `slice` takes pairs for leading dimensions only; the rest are kept whole (as its doc says).
- `range` tests `isNaN span` before comparing: elm/core's JavaScript compiles `span > toFloat
  maxElements` to `_Utils_cmp(...) > 0`, which ranks NaN above every number, so JS gave `Nothing` where
  native gave `Just []`. Found by the JS recording.
- The JVM `toBytes` crashes past 2,147,483,639 bytes (a `byte[]`) instead of overflowing `int`.
- No `kernel-binding.mlir` MAP lines, no B4 SIMD/blocking (no measurement called for it; no Tensor
  benchmark exists), no Facts rows.

### Gate results (this container, 2026-12-16)

- `cmake --build build --target test`: clean. `test --filter TensorOps`: 7/7; `TensorObject` 9/9;
  `MJSKernel` 5/5.
- `TEST_FILTER=Tensor --target full`: first run 30/32 (two test-program bugs: Large added `[1000,1000]`
  to `[1000000]`, Reduce summed a Boolean tensor); after the fixes 32/32 native, JS E2E 13 run / 13
  passed / 3 skipped, kernel-override tests 35/35, compiler-IO tests 15 passed / 5 skipped, so the chain
  now gets past `run-compiler-io-tests`. It then stopped at `run-node-addon-tests`: the parity fixtures
  compile with test/eco-divergence's elm.json, which lists `eco/system` (since earlier today) without
  `--local-package`; `run-node-addon-tests.sh` now passes it. Run alone afterwards:
  `run-node-addon-tests` all passed (29 PASS), `run-driver-cli-tests` all passed, `run-max-smoke` OK.
- `check-jvm`: 243/243, ABI 77/77, `TensorTest` 65/0, `ElmTensorTest` 38/0.
  `TEST_FILTER=Tensor --target jvm-e2e-full`: 16/16.
- `elm-tests`: 22,674 passed, 0 failed.
- `check-kernel-homes.sh`, `check-kernel-abi-bool.sh`, `check-kernel-c-symbols.sh`,
  `check-kernel-alias-arity.py`, `check-kernel-overrides.sh`: OK (in the `full` chain).
- `scripts/check-kernel-opaque.py`: exit 1 with 7 lines, none about Tensor: `Benchmark.LowLevel.Operation`,
  `Test.Html.Internal.Inert.Node`, `Test.Runner.Runnable`/`Simplifiable`, `WebGL.Texture.Bigger`/`Smaller`
  (packages of later sub-plans).
- Bundle (step 13): a compiler copied to `/tmp/.../bin` with `share/eco/{system,experimental}` beside it
  compiled a program using `Tensor` with no `--local-package`, resolving `elm/bytes` and
  linear-algebra from `~/.eco/0.3.0`.
- Version bump: hard-coded `~/.eco/0.2.0` paths in six old benchmark scripts (`benchmarks/l3-corunner.sh`,
  `fhr-gc-points-runs.sh`, `tt-loop-run.sh`, `fhr-matrix.sh`, `fe-loop-build.sh`, `fe-loop-run.sh`)
  now read `version.txt`.
- The FMA canary (`[[1, 1+2^-27], [1-2^-27, 1]]` is singular without contraction) holds in the unit
  test, the JVM self-test and `TensorLinalgTest` on all three backends.

### Unverified

- The canary on a contracting preset (release, mac-build): not built here.
- `TensorProps.elm` is not run (needs `eco test`, track C); whether `elm-stock-post-processed` links
  `Eco.Kernel.Tensor` for elm-test-rs is still unknown.
- node 22.24's typed arrays: `new Float64Array(2**31)` and an 8 GiB `ArrayBuffer` succeed, so JS is not
  below the common element limit (resolves the first item of "Unverified / risks").

### Found on the way (not fixed here)

- A Float literal of 2^63 or more written without a decimal point or exponent
  (`9223372036854775808`) wraps natively to -2^63 (JS keeps it). The test uses `9.223372036854775808e18`.
- `x > y` with a NaN `x` and a non-literal `y` is True in elm/core's JavaScript (`_Utils_cmp`) and False
  natively (IEEE); `compare` already agrees (FloatEdgeTest).

