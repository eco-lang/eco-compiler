# 05: Representation, kernels and backends

Before implementing any of this, read `design_docs/invariants.csv` (CLAUDE.md, "Invariants"). The
design relies on REP_ABI_002: SSA, ABI and heap representation are independent unless an invariant
links them.

## Monomorphization

`Mono.MonoType` has `MInt` and `MFloat` (`compiler/src/Compiler/IR/Mono.elm:177-189`), used about
170 and 125 times across the compiler. The natural change is to parameterize them
(`MInt IntFormat`, `MFloat FloatFormat`), with `Int` and `Float` as the 64-bit formats so existing
matches keep their meaning. The `Constraint` on `MVar` gains `CInt` and `CFloat` beside `CNumber`,
closed by Prune as in 02, "Defaulting".

## SSA and ABI

Each format has its real MLIR type in SSA and at the ABI: `i8`, `i16`, `i32`, `i64`, `f32`, `f64`.
Signedness lives in the operations, not the type: `arith.divsi` vs `arith.divui`, `arith.cmpi slt`
vs `ult`, `arith.extsi` vs `arith.extui`. Wrapping arithmetic is what `arith` does natively at each
width.

**The Char trap.** `i32` is already Char's SSA type, and REP_BOUNDARY_002 chooses a heap slot's
kind from the SSA operand type (`i64 → Int`, `f64 → Float`, `i32 → Char`). An `Int32` stored to
the heap at `i32` would be tagged as a Char. The heap-boundary widening below avoids it; the
invariant's wording needs updating to say the kind comes from the widened type.

## Heap: widen into the existing slots

Unboxed heap slots carry a 2-bit kind: 00 boxed, 01 Int, 10 Float, 11 Char (REP_HEAP_002,
HEAP_019, CGEN_026). The encoding is full. But:

- **The GC only tests kind `== 0`** (pointer or not): `runtime/src/allocator/HeapChildWalk.hpp`,
  `NurseryChildWalk.hpp`, `NurserySpace.cpp`, `NurseryParallel.cpp`.
- The other kind values are read by structural equality, compare and hashing
  (`elm-kernel-cpp/src/core/Utils.cpp`, `runtime/src/allocator/ValueHash.cpp`), and by
  Debug/Dynamic/Json.Auto (`TypeGraph.cpp`, `JsonMapping.cpp`), which also have the compiler's
  type table.

So narrow formats need no new kinds:

| Format | Stored as | Kind | Why it is correct |
|---|---|---|---|
| `Int8` `Int16` `Int32` | sign-extended to 64 bits | 01 Int | signed order and equality preserved |
| `Word8` `Word16` `Word32` | zero-extended to 64 bits | 01 Int | fits in the positive `i64` range |
| `Float32` | widened to f64 | 10 Float | exact; order, equality and NaN preserved |
| `Word64` (deferred) | as is | **new** | unsigned compare differs from signed |

Debug printing must use the type table, not the kind, to print an `Int8` or a `Float32`
(`0.1 : Float32` must not print as `0.10000000149011612`). Hashing must hash the widened value so
equal values hash equally across representations.

A projection out of the heap truncates (`arith.trunci`, `arith.truncf`) back to the SSA type. The
same applies to closure captures (REP_CLOSURE_001, CGEN_049) and list heads (CGEN_027).

## Narrow types save memory only in arrays

Heap slots are 64 bits each, so a record of `Int8`s is no smaller than a record of `Int`s. The
memory win from narrow formats is in packed arrays, and today JsArray elements are all boxed
(`plans/jsarray-allboxed-and-array-intrinsics.md`). Until typed, unboxed arrays exist
(`Array Int8` as a byte buffer, `Array Float32` as an `f32` buffer), narrow formats buy semantics
(wrapping widths, binary interop, later SIMD), not density.

## Kernels

- **Basics arithmetic** is MLIR intrinsics (`compiler/src/Compiler/GenerateMlir/Intrinsics.elm`),
  so it is width-generic by choosing the `arith` op and type.
- **Most C++ kernels** (`String.fromInt`, `String.fromFloat`, …) can take the widened value: the
  call site extends to `i64` or `f64` and calls the existing kernel. Only kernels whose result
  depends on the width need per-format variants (`Bitwise.shiftRightZfBy`, float printing for
  `Float32`, range-checked parsing).
- **`Float32` arithmetic.** `+ - * /` and `sqrt` computed in f64 and rounded back to f32 give the
  correctly rounded f32 result (f64 has more than 2×24+2 significand bits), so a widened kernel is
  exact for these. Transcendental functions should call the f32 libm variants for speed; they are
  not correctly rounded in either case.
- **Kernel annotations** (`compiler/src/Compiler/Type/KernelIntrinsics.elm`) and the kernel license
  audit need rows for every new kernel, as for any kernel.

## JavaScript backend

eco's JavaScript is generated from the untyped `Opt` graph, before monomorphization
(`compiler/src/Compiler/GenerateJs/Expression.elm` imports `Compiler.IR.Optimized`), so it keeps
Elm's JS behaviour (`design_docs/float-semantics.md`). It cannot see that `a + b` is an `Int8`
addition, so it cannot wrap. Options:

1. **Typed JS generation** for eco/core programs, from TypedOptimized or Mono: correct, and the
   larger piece of work.
2. **Kernel calls for narrow operations** chosen at type-check time: the type checker already
   knows the concrete type at most sites, but not inside polymorphic functions, which Elm's JS
   compiles once.
3. **Native only.** eco/core's narrow formats are native-only at first, like `eco/experimental`'s
   `Dynamic`.

On JS, `Int32` is cheap (`| 0`), `Int8`/`Int16` need a sign-extend per operation
(`<< 24 >> 24`), `Float32` needs `Math.fround`, and 64-bit `Int` with true wrapping needs BigInt,
which is slow. Option 3 first, option 1 if eco/core gains JS users.

## JVM backend

The JVM backend lowers from the eco MLIR (`design_docs/jvm-backend/`), so it sees the SSA widths.
Java has `byte`, `short`, `int`, `long`, `float` and `double`, all signed; unsigned formats use the
signed type of the same width with `Integer.compareUnsigned`, `Integer.divideUnsigned` and
`Byte.toUnsignedInt`. Runtime state stays "a `long` plus a kind" by the same widening as the heap.
