# JsArray on the JVM: arrays by kind

Phase 4 decision G10 (`plans/jvm-phase4-00-master.md`), implemented by sub-plan 06
(`plans/jvm-phase4-06-jsarray.md`). Research: `research4/RB-boxing.md` §4a. Native reference:
`elm-kernel-cpp/src/core/JsArrayExports.cpp`, `JsArray.cpp`, HEAP_046.

## 1. Representation

A JsArray value is a raw Java array, its element kind told apart by its class:

| Class | Elements | Kind (`Shapes.KIND_*`) |
|---|---|---|
| `long[]` | Int | 1 |
| `double[]` | Float | 2 |
| `int[]` | Char, as code points | 3 |
| `Object[]` | everything else: Bool (`Boolean`), String, Empty, records, constructors, closures, nested arrays (elm/core `Array`'s tree nodes), Json values | 0 |

**Canonical, as natively (HEAP_046).** An array whose elements are Ints is always a `long[]`,
whoever built it; an `Object[]` JsArray never holds a `Long`, `Double`, `ElmChar` or `null`. A
`Long`/`Double`/`ElmChar` only ever stands for an Int/Float/Char (F7), so the class of a value
decides its kind soundly, as `Shapes.kindOf` does for shape slots.

**The empty array.** One shared zero-length `Object[]` (`JsArrays.empty()`, = `JsArray.empty`).
Every producer returns it for an array with no elements (`initialize 0`, `slice 3 1`,
`removeIndex` of the last element, `map` of empty, ...), so an array born empty has no kind until
its first element; native `empty` is likewise `allocArray(0)` with no bound kind
(JsArrayExports.cpp:463) and the first push binds it (:126-150). The kind of an array is decided:

1. by a typed variant the compiler already selects: `singleton/push/unsafeSet_Int|_Float|_Char`,
   `map_X`, `initialize_Int_X`, `indexedMap_Int_X`, `initializeFromList_Int_X` build that class;
2. by the value for an unsuffixed form: `singleton`, `push`, `unsafeInsert` onto the empty array take
   the value's class (a `Long` gives `long[]`, as native `arrayKindOf`, :1019); `map`, `initialize`,
   `indexedMap`, `initializeFromList` without an element suffix take the first result's class
   (`JsArrays.Builder`);
3. by the input for an operation on arrays: `slice`, `unsafeSet`, `push` onto a non-empty array,
   `unsafeInsert`, `removeIndex` keep the class; `appendN` takes the class of the operand that
   contributes elements (:610-625).

A value of another class than a non-empty array's (impossible in a well-typed program; natively a
canonical-kind defect) turns the result into a boxed `Object[]` rather than failing.

**Readers** treat any zero-length array of any class as the empty array: equality (lengths first;
two zero-length arrays are equal), printing (`Array.fromList []`) and hashing (`kArray` and no
element) see no elements, so a zero-length array from elsewhere (an elm/json form's `NO_ELEMENTS`)
equals `JsArray.empty`.

**Arrays of arrays** (elm/core `Array`'s `tree`: a JsArray of `SubTree`/`Leaf` constructors; eco/system
`SeqDict`/`Kv` trie slots) are `Object[]`. In `Array_elm_builtin length startShift tree tail` (the fixed
class `CustomJ2O2`, shapes.md) only the leaves and the tail hold elements of type `a`; they are
`long[]` for an `Array Int`.

## 2. The helper: `eco.runtime.JsArrays`

Named `JsArrays`, not `Arrays`, so files that use `java.util.Arrays` need no qualified names, and distinct
from `eco.kernel.elm.json.ElmArrays` (which builds elm/core `Array` trees). Only `JsArrays` and the kernel
`eco.kernel.elm.JsArray` test or cast a value to an array class; every walker goes through it:

| Use | API |
|---|---|
| kind and size | `isArray(Object)`, `kind(Object)` (-1 for a non-array), `length(Object)` |
| generic (boxed) view, cold walkers | `get(Object, int)`, `toBoxedArray(Object)` |
| known-boxed elements (tree nodes, trie slots, Json forms) | `objects(Object)`: the `Object[]`, any zero-length array as the shared empty; a primitive array throws |
| typed reads, no box | `getLong/getDouble/getChar(Object arr, long index)` (bounds as `unsafeGet`: the whole 64-bit index), `longs/doubles/chars(Object)` (raw views for loops) |
| equality | `primitiveElementsEqual(x, y)` (Floats by IEEE `==`, as `Structural.equal` compares boxes) |
| producers (all return `Object`) | `empty()`, `ofLongs/ofDoubles/ofChars/ofObjects` (adopt), `fromBoxed(Object[]…)` (canonical class by element), `Builder` (`add`, `addLong/addDouble/addChar`, `build`), `newLike`, `fits`, `store` |
| check | `CHECK` (`-Deco.arrays.check=true`), `checked(Object)`, `verify(Object)` |

**Check mode.** With `-Deco.arrays.check=true` every array a producer returns (the kernel's
`checked` calls, `Builder.build`, `of*`) is verified canonical: one of the four classes; zero-length
only as the shared empty array; an `Object[]` with no `null`, `Long`, `Double` or `ElmChar`. A
violation throws `IllegalStateException("eco.arrays.check: ...")`. Off by default (a
`static final boolean`, folded by the JIT).

## 3. Confusion with internal `Object[]`s

Shape field arrays (`GenericRecord`/`GenericCustom`), closure argument and capture arrays, varargs
and kernels' private work arrays are `Object[]` too. The audit (sub-plan 06): none is ever an Elm
value. Generated code touches no JsArray (every array operation is a kernel call; the arrays it
builds are fresh `Rt.record/custom` field arrays, `Closure.apply` argument arrays, `ListOps.mapN`'s
list array and `dbg` operands). The varargs trap (`Shapes.custom(int, Object...)` spreading a lone
statically-typed `Object[]`) needs a JsArray held at static type `Object[]`; outside `JsArrays` and
the kernel none is: producers return `Object`, and a cast of a value to an array class elsewhere is
refused by the guard. A `long[]`/`double[]`/`int[]` cannot be spread at all.

**Guard:** `test/scripts/check-jvm-array-access.sh` compiles the runtime and kernels and fails on any
`checkcast`/`instanceof` of `[J`, `[D`, `[I` or `[Ljava/lang/Object;` outside `JsArrays` and the
kernel, except in an allow-listed method (genuinely internal arrays: `ArrayDeque<Object[]>` work
stacks, clones of argument arrays, I/O counters; each with its reason in the script).

## 4. Raw arrays, not wrappers

Wrappers (final `ArrJ/ArrD/ArrC/ArrO` holding the array) would make the kind test a class test that
no internal `Object[]` can pass. Measured (`/tmp/jvm4/p06/bench/WrapBench.java`, JDK 27, a 2^20-Int
elm/core-shaped tree, random `get`; `push` onto a 16-element leaf), four rounds after warm-up:
`get` raw 23.2–28.1 ns, wrapped 26.6–28.6 ns (about +6%); `push` raw 11.0–13.5 ns, wrapped
12.6–12.9 ns (about +1.5 ns) and +16 bytes per array. The risk the wrappers remove was not found:
every `instanceof Object[]` and `(Object[])` of an Elm value (24 instructions in 8 classes, plus
`Walker.arrayElements`) now goes through `JsArrays`, the guard keeps it so, and no API takes a JsArray where a field array is
expected. So raw arrays (G10's default).

## 5. What still boxes, and who removes it

Both items below are done (phase4-report.md §4: `KJ elm.JsArray` 476,836 → 134 boxes on the E2E tier, then
0 at the final run; `RJ JsArrays` 32,570 → 0): sub-plan 07's twins `unsafeGet_Int$JO_J/D/C` read with the typed
readers, and sub-plan 04 moved every per-kind call method to typed entries. The section is kept as the
record of the design.

- `unsafeGet`/`unsafeGet_Int` return `Object` by their declared signature, so an element of a
  primitive array is boxed on read (cause K2). Sub-plan 07's kernel twins use the typed readers
  `JsArrays.getLong/getDouble/getChar(Object arr, long index)`.
- Callbacks of `initialize`, `map`, `indexedMap`, `foldl`, `foldr` take boxed arguments (the
  closure's `call1`/`call2`): a primitive element or index is boxed per call. Each call is one small
  private method per element kind in `JsArray.java` (`callIndex`, `callElemJ/D/C/O`,
  `callIndexedJ/D/C/O`, `foldStepJ/D/C/O`), so sub-plan 04 switches them to typed entries locally.
