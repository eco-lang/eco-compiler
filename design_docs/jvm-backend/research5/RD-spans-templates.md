# RD: span intrinsics, array and string templates, uncons fusion and structural equality on the JVM

Research and measurement only (2026-12-13). Nothing in the tree was changed apart from this report
and its method directory `design_docs/jvm-backend/research5/RD-method/`:

| file | what it is |
|---|---|
| `elm/RdArrayTest.elm`, `elm/RdStringTest.elm`, `elm/RdEqTest.elm` | the three probe programs |
| `cfg/{off,span,arr,both}.json` | copies of `test/jvm/eco-jvm-profile.json` with `spanIntrinsics`/`arrayTemplates` set off/off, on/off, off/on, on/on |
| `compile.sh` | the compile step of `test/scripts/jvm-compile-corpus.sh` (`compile_one`), run in a scratch shadow project with a private ECO_HOME |
| `results/opdiff-off-vs-*.txt` | generic-op census differences (count with the switch off, count with it on) |
| `results/eco-jvmc-failures.txt` | eco-jvmc's messages for every variant |
| `results/kcalls-{jvmprof,native}.txt` | kernel-call counts in the compiler's own MLIR (`/tmp/jvm4/why/mlir/`) |
| `jfr_callers.py` | attributes JFR execution samples (`/tmp/jvm4/why/runs/jvm3/esfull.txt`, the cold self-compile) to a target frame, its first program caller and the frames it calls |
| `javap_sizes.py` | bytecode size per method from `javap -c -p` |
| `bench/rd/{FoldBench,EqBench,UnconsBench}.java`, `results/*bench.txt` | the micro-benchmarks of §7 and their output |

Compile: `RD-method/compile.sh <cfg> <Test>` (node + the Stage-1 JS compiler, as the corpus script).
Lower: `eco-jvmc out/<cfg>/<Test>.mlir -o x.jar --kernel-twins=/work/build/jvm/eco-runtime.jar`
(a copy of the tree's eco-jvmc). Benchmarks: `javac --release 27 -Xlint:all -Werror -cp
build/jvm/eco-runtime.jar`, `java -Xms2g -Xmx2g` on JDK 27.

---

## 0. Summary

- **`arrayTemplates` is independent of `spanIntrinsics`.** Turned on alone it adds only the five
  `eco.array.*` callback ops (and `eco.project.closure`, which the JVM already lowers); nothing else
  in the program changes (`results/opdiff-off-vs-arr-RdArrayTest.txt`). Lowering those five ops the
  way phase 3 lowers `eco.list.*` is self-contained C++ work in `runtime/src/codegen/jvm` plus a few
  Java helpers.
- **`spanIntrinsics` mixes three things**: (a) the span sequences of JsArray's get/set/length/
  singleton/push/slice/appendN, (b) the span sequences of String's slice/reverse/affix/case/toInt/cons/`++`
  and elm/parser's five span intrinsics, which are written for native's String forms (UTF-8 vs
  UTF-16 width, ropes, `rest_view`, `small_u8` builders), and (c) the String/Parser callback template
  ops (`eco.string.foldl…filter`, `eco.parser.is_sub_char`). (c) is what this brief wants on the JVM; (a)
  and (b) are not worth lowering (see §4). The compiler needs a separate switch for (c), and should
  emit a plain `eco.string.append` for String `++` when (b) is off.
- **Call-site loops win by about 7-10x on a polluted kernel call site** (Int fold, trivial callback):
  1.46 → 0.28 ns per element over 32-element leaves, 1.23 → 0.12 ns over a flat array. With a
  monomorphic kernel site the difference is only 1.2-1.4x. In the polluted case C2 logs
  `Closure::call_JJ_J … failed to inline: virtual call`.
- **(S) The lexer:** after phase 5's O(1) slices, `uncons (dropLeft i s)` costs 8.4 ns per character
  (view + rest view + Tuple2 + Just). Uncons fusion brings it to 4.2 ns, and fusing dropLeft into the
  read brings it to 2.4-2.9 ns. Today it costs 2,047 ns (ASCII) and 5,379 ns (UTF-16) per character
  for a 30 KB source. The pass cannot run as it is in eco-jvmc, because it emits native span ops;
  §5 gives a JVM rewrite.
- **(E)** `eco.value.eq` → `Rt.valueEq` → `Structural.equal` (106 B), which allocates an
  `ArrayDeque` on every non-identical call and calls `shallowEqual` (939 B, never inlined). A
  170-byte fast path measured 2.2-5.4x faster on short Strings, small Customs and Records in a fresh
  JVM, but was slower on Records when one JVM ran all cases (§7.2). The hot sites are `Kv.getHelp`
  key compares (71% of the equality samples). The compiler knows the Mono type at every
  `eco.value.eq` but does not emit it.

---

## 1. `spanIntrinsics`

### 1.1 What the switch changes in the compiler

- `Compiler.Config.EcoConfig.spanIntrinsics`: documented at `compiler/src/Compiler/Config.elm:95-107`,
  defaulting to True at `Config.elm:766`; file key at `:830`/`:920`; SPAN_020.
- `Compiler.GenerateMlir.Expr.gateIntrinsic` (`Expr.elm:1374`) returns `Nothing` (an ordinary kernel
  call) for every operation `spanIntrinsic` (`Expr.elm:1431-1491`) names:
  - `ArrayGet`/`ArraySet`/`ArrayLength`/`ArraySingleton`/`ArrayPush`/`ArraySlice`/`ArrayAppendN`;
  - `StringSlice` (so also left/right/dropLeft/dropRight), `StringReverse`, `StringAffix`
    (startsWith/endsWith), `StringCase` (toUpper/toLower), `StringToInt`, `StringCons`, and
    **`AppendString`** (`++` on two Strings);
  - `ParserIsAsciiCode`, `ParserChompBase10`, `ParserConsumeBase`, `ParserConsumeBase16`,
    `ParserIsSubString`.
- `generateArrayTemplate` (`Expr.elm:8696`) emits the String template ops only under the switch
  (`Expr.elm:8768`) and `eco.parser.is_sub_char` (`Expr.elm:8822`). The ops are `eco.string.foldl`,
  `foldr`, `any`, `all`, `map` and `filter`. `EcoStringOps.td:257` still calls this switch
  `stringTemplates`, a name `Config.elm` no longer has; that comment is stale.
- `String.length` (`eco.span.length string`) is governed by `stringLengthOp`, not by this switch,
  and the JVM lowers it (`EcoToJvmHeap.cpp:447-458`).

The span sequences are written by `Compiler.GenerateMlir.ArraySpan` (`get :36`, `length :55`,
`singleton :67`, `set :93`, `push :125`, `slice :167`, `appendN :222`), `StringSpan` (`sub :67`,
`reverse :219`, `affix :237`, `stringCase :384`, `toInt :498`, `cons :674`, `append :798`) and
`ParserSpan`. They are dispatched from `GenerateMlir/Intrinsics.elm:546-606`.

### 1.2 Ops emitted when on (probe programs, `results/opdiff-off-vs-span-*.txt`)

RdArrayTest has 41 `eco.span.length array` ops and RdStringTest 15 (13 of them added by the
switch), so the two programs share no single count; each count below says which program it is from.

| op | signature (pretty form) | source functions |
|---|---|---|
| `eco.span.cursor` | `%obj published : !eco.value -> !eco.span.cursor<F, E>`, F∈{array,string}, E∈{boxed,int,float,char} or {u8,u16} | every sequence |
| `eco.span.length` | `array %a published : !eco.value -> i64` (41 in RdArrayTest) | JsArray.length, push, set, slice, appendN |
| `eco.span.load` | `%a, %cur, %i published : cursor<array,E> -> elem` | JsArray.unsafeGet (Array.get, getHelp) |
| `eco.span.alloc` | `%n : i32 -> !eco.value, cursor<array,E>`; String: `{eco.small_u8[, eco.hash_slot]} : i32 -> !eco.value, cursor<string,u8>` | push, set, slice, appendN, singleton; String cons/`++`/case/short slice |
| `eco.span.copy` | `%src, %srcCur, %dst, %dstCur, %n : cursor, cursor, i64` (results: both cursors) | push/set/appendN; String `++` |
| `eco.span.store` / `eco.span.write` | `%a, %cur, %i, %v` / `%v, %buf, %cur` | set / push, singleton, cons |
| `eco.span.advance` | `%cur, %n : cursor, i64` | slice, appendN, String slice |
| `eco.span.extract` | `%obj, %cur, %n : i64 -> !eco.value, cursor` (copy of a range) | JsArray slice; String slice ≤128 units |
| `eco.span.view` | the same signature, but shares the buffer | String slice over 128 units |
| `eco.span.finish` | `%buf, %cur` | every builder |
| `eco.span.read` | `%obj, %cur : i64, cursor<string,u8\|u16>` (one unit) | affix, toInt, case |
| `eco.string.shape` | `%s : !eco.value -> i32` (0 Empty, 1 UTF-8, 2 UTF-16 flat, 3 rope) | 13 in RdStringTest |
| `eco.string.width` | `%s -> i1` (u16?) | every String sequence |
| `eco.string.utf8_enabled` | `-> i1` | cons, `++`, case |
| `eco.string.rest_view` | `%s, %off, %len : !eco.value` | slice of a flat UTF-16 String |
| `eco.string.reverse` | `%s : !eco.value` | String.reverse |
| `eco.string.append` | `%a, %b : !eco.value` | `++` (the sequence's fallback) |
| `eco.string.{foldl,foldr,any,all,map,filter}`, `eco.parser.is_sub_char` | §1.3 | String callbacks |

What native does with them (SPAN_001-SPAN_013): `SpanToLLVM` lowers cursors to `{i64 pos, i64 end}`
for arrays (SPAN_004) and `{ptr, ptr}` for Strings (SPAN_009). Loads and stores go through the
forwarding check or a resolved base (SPAN_007). `alloc`/`finish` are builders
(`eco_array_builder_alloc`/`_finish`, SPAN_002/003). `extract` copies and `view` shares (SPAN_010).
The String forms are decoded inline from `eco.string.shape`/`width` (SPAN_009).

### 1.3 The String/Parser template ops (`EcoStringOps.td:255-296`)

`"eco.string.foldl"(%closure, %acc, %str, captures...) <{callee = @f, result_kind = k}> : (...) -> accTy`.
`foldr` has the same form; `any`/`all`/`map`/`filter` take `(%closure, %str, captures...)` and
return `!eco.value`; `eco.parser.is_sub_char` takes `(%closure, %offset : i64, %str, captures...)` and
returns `i64`. `callee` is optional (SPAN_006). A Char reaches the callee as i32.
EcoSpanTemplate (`Passes/EcoSpanTemplate.cpp:311-905`) walks the rope's leaves with a u8 or u16 body,
reads code points with `read_char`, and builds map/filter results in the unit scratch (SPAN_012).

### 1.4 Before and after (RdStringTest `countA`, RdArrayTest `Array.getHelp`)

Switch off (what the JVM gets today):

```mlir
%0 = "eco.papCreate"() <{arity = 2, function = @RdStringTest_lambda_20, num_captured = 0, _result_kind = 1}>
%1 = eco.box %c0_i64 : i64 -> !eco.value
%2 = "eco.call"(%0, %1, %arg0) <{callee = @Elm_Kernel_String_foldl}> : (!eco.value, !eco.value, !eco.value) -> !eco.value
%3 = eco.unbox %2 : !eco.value -> i64
...
%11 = "eco.call"(%9, %arg5) <{callee = @Elm_Kernel_JsArray_unsafeGet_Int}> : (i64, !eco.value) -> !eco.value
```

Switch on:

```mlir
%1 = "eco.string.foldl"(%0, %c0_i64, %arg0) <{callee = @RdStringTest_lambda_20, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
...
%11 = eco.span.cursor %arg5 published : !eco.value -> !eco.span.cursor<array, boxed>
%12 = eco.span.load %arg5, %11, %9 published : !eco.span.cursor<array, boxed> -> !eco.value
```

`String.dropLeft` grows from one `Elm_Kernel_String_slice` call into about 60 lines of
normalisation, width tests, `extract`/`rest_view`/`view`, and u8 builders (RdStringTest
`@String_dropLeft_$_15`, `out/span/RdStringTest.ecoc.mlir:747-…`).

### 1.5 Census in the compiler itself (`/tmp/jvm4/why/mlir`, JVM profile against native default)

| kernel call (JVM profile) | sites | native default |
|---|---|---|
| `Elm_Kernel_Utils_append` | **4,330** | 1 (became `eco.string.append` inside the `++` sequence: 4,330) |
| `JsArray_foldl` / `foldr` / `map` / `indexedMap_Int` / `initialize_Int(_Int)` | 541 / 54 / 45 / 22 / 82 | 3 / 0 / 0 / 0 / 0 (became template ops) |
| `JsArray_unsafeSet` / `unsafeGet_Int` / `singleton` / `length` / `push` / `slice_Int` / `appendN_Int` | 507 / 344 / 250 / 245 / 157 / 34 / 27 | 0 (span sequences) |
| `String_slice` / `startsWith` / `cons` / `toInt` | 88 / 67 / 53 / 11 | 0 / 67 / 53 / 11 (fallbacks inside sequences) |
| `String_all` / `map` / `foldl` / `filter` / `foldr` | 6 / 4 / 4 / 3 / 2 | 0 (all with a callee) |

---

## 2. `arrayTemplates`

### 2.1 Compiler side

`Config.elm:90-93`, default True at `:765`. In `generateArrayTemplate` (`Expr.elm:8748-8766`), a
saturated call of the JsArray kernel `map`, `indexedMap`, `initialize`, `foldl` or `foldr` becomes
one op. Everything else in `Array` stays a kernel call unless `spanIntrinsics` is on. There is no
template for `initializeFromList`, `unsafeGet`/`unsafeSet`, `push`, `slice` or `appendN`: those
take no callback.

Array functions and their callbacks in elm/core:

| Array function | JsArray calls | template |
|---|---|---|
| `Array.foldl`/`foldr` | `JsArray.foldl/foldr helper` over tree nodes, then `func` over each leaf and the tail | **leaf/tail level: yes, with callee** (`func` stamped per specialization); tree level: the self-recursive `helper` closure, **no callee** |
| `Array.map`/`indexedMap` | `JsArray.map`/`indexedMap` per leaf, through a recursive helper | leaf: with callee; tree level: no callee |
| `Array.initialize`/`repeat` | `JsArray.initialize` per leaf | yes |
| `Array.toList`, `toIndexedList`, `append`, `filter`, `fromList` | through foldr/foldl/initializeFromList | foldr/foldl: yes; initializeFromList: no op |
| `Array.get`/`set`/`push`/`length`/`slice` | `unsafeGet`/`unsafeSet`/`push`/`length`/`slice`/`appendN` | span sequences only (`spanIntrinsics`) |

### 2.2 The op (`runtime/src/codegen/EcoArrayOps.td:13-50`)

```
"eco.array.foldl"(%closure, %acc, %array, %cap0, %cap1) <{callee = @RdArrayTest_lambda_5$cap, elem_kind = 0, result_kind = 0}>
    : (!eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value
"eco.array.map"(%closure, %array, %cap0 : i64) <{callee = @RdArrayTest_lambda_47$cap, elem_kind = 1, result_kind = 1}> : (...) -> !eco.value
"eco.array.indexed_map"(%closure, %offset : i64, %array, caps...) <{callee, elem_kind, result_kind}>
"eco.array.initialize"(%closure, %size : i64, %offset : i64, caps...) <{callee, elem_kind, result_kind}>
"eco.array.foldr"(%closure, %acc : i64, %array) <{callee = @RdArrayTest_lambda_51, elem_kind = 1, result_kind = 1}> : (!eco.value, i64, !eco.value) -> i64
```

- The operands are the closure first, then the kernel operands, then `captures` (variadic,
  projected out of the closure once with `eco.project.closure <{index, is_unboxed}>` just before the
  op).
- `callee` is an optional FlatSymbolRef: AbiCloning's `callbackStamp` (SPAN_006), a lambda, its
  `$cap` clone or a specialization, which takes `captures ++ args`.
- `elem_kind` and `result_kind` are slot kinds: 0 boxed, 1 Int, 2 Float, 3 Char.
- A fold's accumulator and result carry the callback's type, so they may be raw `i64`, `f64` or `i32`.

`Expr.elm:8854-8862`: no template is emitted when a container's type has a type variable (the
polymorphic-forwarder hazard).

### 2.3 How native expands it

`Passes/EcoSpanTemplate.cpp:103-271` (`TemplateExpander`). `mapLike` (`:203`), `initialize`
(`:230`) and `fold` (`:250`) produce an `scf.for` over `[0, n)`. The loop reads with `eco.span.load`
(resolved base, SPAN_007) and writes with `eco.span.store` into an `eco.span.alloc` builder that
`eco.span.finish` closes. The callee is called directly (`call`, `:156-176`: `eco.call @callee
(captures…, args…)`); without a callee, `eco.papExtend` with `_call_kind = "segmentation_unknown"`
is used. foldr walks last to first; the others go first to last (SPAN_014). The pass runs after
EcoListTemplate and before SpanToLLVM (`EcoPipeline.cpp:135-170`).

### 2.4 Compiler census

In the native default config there are about 555 array templates with a callee and 190 without
(the count of each op name, less one for the name as a string literal in the compiler):
- with a callee: foldl 386, initialize 80, foldr 40, map 31, indexed_map 18;
- without: foldl 160, foldr 14, map 14, indexed_map 4, initialize 2.

The callee-less ones are mostly the tree-level self-recursive `helper` closures. RdArrayTest has
10 of them, for example `"eco.array.foldl"(%arg1, %arg3, %3) <{elem_kind = 0, result_kind = 1}>`
inside `@RdArrayTest_lambda_56$cap`, whose callback is the lambda's own closure.

---

## 3. The phase-3 list-template recipe (the pattern to copy)

Source: `runtime/src/codegen/jvm/EcoToJvmList.cpp`; JVM_LIST_001/002; phase3-report.md §6.

1. **Dispatch.** `EcoToJvmFunction.cpp:296` calls `lowerListOp` (`EcoToJvmList.cpp:99`). For every
   template except filter_map it tries `lowerListDirect` first (`:108-116`).
2. **Shape table.** `directShape` (`:79-95`) gives each op its number of kernel operands between
   the closure and the captures, and the callee's argument count: map/filter/any/all/filter_map
   {1,1}, indexed_map {1,2}, foldl/foldr {2,2}, mapN {k,k}.
3. **Callee test.** `directCallee` (`:194-205`) requires:
   - a `callee` attribute that the symbol map knows;
   - not `wide` (more than 255 parameter slots), not a CAF;
   - exactly one result;
   - `params.size() == captures + nargs`.

   `lowerListDirect` also needs `in_kinds` and `result_kind` (`:271-275`).
4. **Loop.** Locals hold the cursor, the accumulator and a typed `eco.runtime.ListBuilder`. The loop
   is `instanceof Cons`, the body, then `checkcast Cons; getfield tail` (`:298-309`). Heads are read
   at their kind (`pushHead`, `:228-238`: `checkcast Cons<x>; getfield head`, with a boxed element
   through `Cons.head()`).
5. **Direct call.** `callDirect` (`:247-261`) pushes the captures (each converted to the callee's
   parameter kind by `convertTop`, `:215-226`, which boxes or unboxes), then the arguments, then
   emits **`invokestatic owner.method desc`** of the callee's static method. There is no Closure, no
   `Object[]` and no boxing when the kinds agree.
6. **Results.** A list result uses `ListBuilder.add{J,D,C,O}` and then `build{J,D,C,O}()`. foldr
   collects the heads in a ListBuilder and calls the callee from last to first (`:431-465`).
   any/all exit early (`:395-415`).
7. **Closure elision.** `readsClosure` (`EcoToJvmCall.cpp:144-148`) asks `directCallbackUse`
   (`EcoToJvmList.cpp:207-213`), so a closure whose only reader is the direct template's operand 0
   is never built. `eco.project.closure` of such a closure reads the traced capture operand
   (`lowerProjectClosure`, `EcoToJvmCall.cpp:554-626`).
8. **Fallback.** With no callee, or a wide, CAF or multi-result callee, the op becomes one call to
   `eco.runtime.ListOps.<op>(closure, list)`. ListOps applies the closure through the typed entry of
   the kinds it holds (JVM_CLOSURE_007, `call_JJ_J` etc.); folds with a primitive accumulator use
   `foldl{J,D,C}` (`EcoToJvmList.cpp:117-151`).
9. **Tests.** `test/jvm/lowering/lists-direct.mlir` must print what `lists.mlir` prints; the E2E
   tests `ListMapTemplate*` pin the call order.

**The recipe for a new family.**
- Add a `directShape` row per op.
- Add `lowerXDirect`: read the elements at `elem_kind`, `callDirect` the callee, build results at
  `result_kind`.
- Add the op names to `directCallbackUse` so the closure is elided.
- Keep the exact kernel call as the fallback: the switch-off MLIR shows which kernel and typed twin
  that is.
- Reproduce the native expansion's order and short-circuits.
- Add an MLIR fixture pair (direct against fallback, same output) and an E2E order test.

---

## 4. What eco-jvmc does with the switch-on MLIR

The tree's `eco-jvmc` (copied to scratch) lowers all three probe programs compiled `off` (exit 0).
It reports only the **first** failing op per function (`results/eco-jvmc-failures.txt`), so the
complete list below comes from the op census.

| variant | eco-jvmc | ops that fail (complete list from the census) |
|---|---|---|
| `arr` (arrayTemplates only) | exit 1, `unsupported op 'eco.array.foldl' … (JVM profile: arrayTemplates=false)` | `eco.array.map`, `indexed_map`, `initialize`, `foldl`, `foldr`; nothing else is new (`eco.project.closure` is already lowered) |
| `span` | exit 1: `eco.span.length of a family other than string is not supported on the JVM`, `unsupported op 'eco.span.cursor'`, `'eco.string.width'`, `'eco.string.foldl'` … `(string templates (no switch known))` | `eco.span.{cursor, length(array), load, store, alloc, finish, copy, advance, extract, view, read, write}`, `eco.string.{shape, width, utf8_enabled, rest_view, reverse}`, `eco.string.{foldl,foldr,any,all,map,filter}`, `eco.parser.is_sub_char`; attributes `published`, `eco.small_u8`, `eco.hash_slot` |
| `both` | union of the two | union |

Already lowered, and newly reachable with the switches: `eco.string.append` (`Rt.stringAppend`),
`eco.span.length string`, and `eco.project.closure`.

### 4.1 Proposed lowerings

**A. Array callback ops: inline loop at the call site** (copy of §3). For `elem_kind`
k ∈ {1,2,3,0}, the element array is `long[]`/`double[]`/`int[]`/`Object[]` (phase 4 G10,
`JsArrays.java:8-36`).

| op | lowering with a direct callee | fallback (no callee, wide, CAF, multi-result) |
|---|---|---|
| `eco.array.foldl` | `long[] a = JsArrays.longsOf(arr); for i in 0..n: acc = invokestatic callee(caps…, a[i], acc)` | today's kernel call: `JsArray.foldl` or its twin `foldl$OJO_J`/`$ODO_D`/`$OCO_C` by the accumulator's kind |
| `eco.array.foldr` | the same with i from n-1 down to 0 | `JsArray.foldr…` |
| `eco.array.map` | `n = a.length; out = new <result class>[n]; out[i] = callee(caps…, a[i]); JsArrays.of{Longs,Doubles,Chars,Objects}(out)` | `JsArray.map[_Int…]` (as with the switch off) |
| `eco.array.indexed_map` | as map with `callee(caps…, offset + i, a[i])` | `JsArray.indexedMap_Int…` |
| `eco.array.initialize` | `n = max(size, 0); out[i] = callee(caps…, offset + i)` | `JsArray.initialize_Int…` |

- **Empty arrays:** a zero-length array of any class is the shared `Object[]` (`JsArrays.java:24-30`),
  so `checkcast long[]` must never run on it. The proposed new helpers
  `JsArrays.longsOf/doublesOf/charsOf/objectsOf(Object)` return the array, the empty array of that
  class for a zero-length one, and throw for a non-empty array of another class. The existing
  `JsArrays.longs` (`:210`) silently answers empty, which would hide a kind mismatch.
- **Results:** use `of*` (`:231-252`), which canonicalises an empty result and runs the
  `-Deco.arrays.check` check.
- **Order:** map, indexed_map and initialize go first to last, foldr last to first (SPAN_008/014;
  `ArrayCallbackOrderTest`).
- **Closure elision:** extend `directCallbackUse` to the five ops.
- **Bytecode size:** each expansion is about 40-70 bytes. 555 sites in the compiler add roughly
  30 KB of bytecode spread over many methods, as the list templates did (phase3-report.md §3: about
  60-120 bytes each).

**B. String callback ops: inline loop at the call site**, once the compiler emits them without the
span sequences (§8, piece C1).
- The loop: `s = Str.in(str); for (i = 0; i < s.length();) { cp = s.codePointAt(i);
  i += Character.charCount(cp); … invokestatic callee(caps…, cp[, acc]) … }`. This matches native's
  code-point rule, where a valid pair is one Char and a lone surrogate is its own (SPAN_009 against
  `String.codePointAt`).
- foldr walks backwards with `codePointBefore`.
- any/all exit at the first True/False (SPAN_013: forward).
- map/filter append to a `StringBuilder` with `appendCodePoint` and finish with `Str.out(sb)`, so an
  empty result is `Empty.INSTANCE`.
- `eco.parser.is_sub_char`: one predicate call, no loop. Use a helper `Parser.charAt(str, off)`
  giving the code point or -1, then `invokestatic callee(caps…, cp)`, then a helper for the
  -1/-2/offset+width result (ParserExports.cpp:188-232; `jvm/kernel/src/eco/kernel/elm/Parser.java:42-48`).
- Fallback: the kernel call the switch-off MLIR shows (`String.foldl`, `foldl$OJO_J`, …).
- Phase 5 changes the String representation, so the loop's two calls (`length`, `codePointAt`) must
  use whatever accessor the phase-5 string class exports. That accessor should be a small final
  method, so C2 inlines it.

**C. Array span sequences (spanIntrinsics, JsArray part): not proposed.**
- Today these are typed kernel twins of a few bytes each (`unsafeGet_Int$JO_J` 6 B →
  `JsArrays.getLong` 33 B; `length` 6 B → `JsArrays.length` about 100 B; `unsafeSet_Int` 60 B;
  `push_Int` 55 B; javap). All are below the 325-byte limit and are static calls that C2 inlines.
- If a lowering were wanted, it would be: cursor = the array plus a packed `long` (pos, end); `load`
  = `checkcast <class>; Xaload` after a length test; `alloc`/`finish` = new typed array /
  `JsArrays.of*`; `copy` = `System.arraycopy`; `extract` = `Arrays.copyOfRange`; `advance` = add. That
  needs multi-valued cursor locals in the converter.
- Expected gain: under a cache miss per access. The perf report's `JsArrays.length` 2.1% leaf is
  attributed to first touches of cold arrays (self-compile-performance.md:100,359), which a typed
  load does not remove.

**D. String span sequences and the Parser span intrinsics: not proposed.**
- They encode native's String forms: UTF-8 against UTF-16 width, ropes, `rest_view`, `small_u8`
  builders with hash slots, and `eco.string.flat`.
- The JVM (Java String today, phase 5's own class tomorrow) has none of these. Lowering them would
  mean inventing JVM meanings for `shape`/`width`, which then become dead branches.
- The JVM kernels (`String.slice`, `startsWith`, `toUpper`, …) are direct static calls.
- **Exception: `++` on two Strings.** With the switch off it falls back to the polymorphic
  `Elm_Kernel_Utils_append` (4,330 sites in the compiler). With a compiler change (§8 C2) it would be
  `eco.string.append` → `Rt.stringAppend` (30 B), which the JVM already lowers.

**E. HotSpot inlining.** The performance report's PrintInlining (§2 of that report): of the closure
calls inside kernel/runtime loops, 1 of 32 inlined. My FoldBench (`results/foldbench.txt`) confirms
the mechanism. After eight Int and three boxed closure classes have gone through `JsArray.foldl`,
C2 prints `eco.runtime.Closure::call_JJ_J (37 bytes) failed to inline: virtual call` (11 times) and
`Closure::call2 … virtual call` (6). A call-site loop with `invokestatic` of the target is always
`inline` (`FoldBench::add (4 bytes) inline`).

---

## 5. String folds, the lexer, and task (S)

### 5.1 Static use of String functions in `compiler/src`

Occurrences of each qualified name (`String.<fn>`) across the 311 source files:

| function | uses |
|---|---|
| `fromInt` | 847 |
| `join` | 158 |
| `length` | 87 |
| `startsWith` | 67 |
| `dropLeft` | 47 |
| `concat` | 42 |
| `split` | 39 |
| `fromChar`, `cons` | 37 each |
| `slice` | 35 |
| `replace`, `isEmpty` | 33 each |
| `fromList` | 31 |
| `repeat` | 30 |
| `trim` | 22 |
| `toList` | 21 |
| `left` | 17 |
| `words`, `toInt` | 16 each |
| `toLower`, `reverse`, `lines` | 13 each |
| `uncons`, `toUpper`, `endsWith` | 12 each |
| `contains` | 9 |
| `all` | 8 |
| `indexes` | 7 |
| `map` | 5 |
| `foldl` | 4 |
| `filter` | 3 |
| `foldr`, `any`, `dropRight` | 2 each |
| `right` | 0 |

`Compiler.Lexer.Primitives.unsafeIndex` (`Primitives.elm:690-697`) has 114 references.

### 5.2 Dynamic picture (JFR, cold self-compile, 22,278 samples)

- **String kernels on the stack: 64.3%.** `String.uncons` is the outermost String kernel frame in
  9,538 samples and `String.slice` in 4,738.
  - Their first program callers: `unsafeIndex` 65.6%, `String_dropLeft_$_292` 33.0%,
    `Compiler_Parse_Number_charAtPos` 0.9%, `String.join` 0.3%.
  - Leaf frames: `String.substring` 6,333, `Families.custom` 4,210, `StringUTF16.compress` 2,943.
- **String callback kernels (foldl/foldr/any/all/map/filter): 0.01%** (2 samples, `String.toList` →
  `foldr`). For the compiler the String templates are negligible; they matter for user programs
  (string hashing, character classification).
- **JsArray callback kernels: 5.95% inclusive** (1,325 samples), almost all in `foldO` (1,156,
  boxed accumulator, `call2`). The frames the kernel calls into are `fn.Terminal_Main_lambda_*.call2`
  (the Array tree helpers and leaf callbacks), and the time is mostly in the callee bodies (leaf
  frames: `ValueHash`, `JsArrays.length`, `Structural.equal`, `Array_getHelp`).

Which String functions have or could have templates:
- foldl, foldr, any, all, map, filter and `Parser.isSubChar` have them.
- `String.toList` (= `foldr (::) []`, stamped `List_cons` callee) is covered.
- `fromList`, `join`, `split`, `words`, `lines`, `indexes` take no callback: they are kernel loops
  that need no template.
- The hot one is not a callback kernel at all; it is `uncons ∘ dropLeft` (§5.3).

### 5.3 Task (S): `EcoUnconsFusion`

**Where.** `runtime/src/codegen/Passes/EcoUnconsFusion.cpp`. It is registered in
`buildEcoToEcoPipeline` (`EcoPipeline.cpp:98`), Stage 1: after RCElimination, PAPSimplify and
CompareCaseRewrite, before UndefinedFunction. It is controlled by `ECO_UNCONS_FUSION`.

**What it matches (`matchSite`, `:99-136`).** A call to `Elm_Kernel_String_uncons(%s)` whose every
use is one of:
- an `eco.get_tag` used only by `arith.cmpi eq|ne` against an i32 0;
- an `eco.project.custom [0]` used only by `eco.project.tuple2 [0] : i32` (the Char) or
  `[1] : !eco.value` (the rest).

Anything else (the Maybe escapes, or is matched by `eco.case`) leaves the site alone.

**What it emits (`rewrite`, `:159-260`).**
- `c : i32` = if `eco.string.shape` is 1 or 2 (flat): `eco.span.cursor<string,u16|u8>` +
  `eco.span.read_char`, chosen by `eco.string.width`; else `eco.call
  @eco_string_uncons_char(%s)` (declared `is_kernel`, `eco.gc_leaf`), which gives -1 for empty.
- Tag tests become `c >= 0` or `c < 0`.
- If the rest is used: `eco.span.length string` and `eco.string.rest_view %s, used, len - used` for
  a flat String with units left, else `eco.call @eco_string_uncons_rest(%s)`.
- The call, the tag ops and the projections are erased. The Maybe, the Tuple2 and, when the rest is
  not used, the rest String are never built.

**Could it run in eco-jvmc?** Mechanically yes:
- `EcoJvmDriver.cpp:229-234` and `:331-334` build a PassManager that runs only
  `createEcoToJvmPass`. eco-jvmc runs **no** eco-level passes today (no RCElimination, no
  PAPSimplify, no CompareCaseRewrite).
- The pass needs only the Eco, arith and scf dialects, which eco-jvmc loads (`:150-155`), and could
  be added to `_eco_jvm_lowering_srcs` in `jvm/CMakeLists.txt`.

As written, though, it emits ops eco-jvmc rejects: `eco.string.shape`, `eco.string.width`,
`eco.span.cursor<string,…>`, `eco.span.read_char`, `eco.string.rest_view`, and calls to
`eco_string_uncons_char`/`_rest`, which match no kernel binding rule (`JvmSymbols.cpp:64-80`: only
`Elm_Kernel_`, `Eco_Kernel_`, `Eco_System_registerManager_`).

**Proposed JVM form.**
- Factor `matchSite` into a shared header and add a JVM rewrite that emits only two calls:
  `eco.call @Elm_Kernel_String_unconsChar(%s) : i32` (-1 for empty) and, if the rest is used,
  `@Elm_Kernel_String_unconsRest(%s)`. These bind automatically to
  `eco.kernel.elm.String.unconsChar(Object)I` / `unconsRest(Object)Object` and need declarations
  with `is_kernel`.
- Run it in eco-jvmc before `convert-eco-to-jvm`.
- **Plus dropLeft fusion**, which native does not do: in the compiler, `unsafeIndex` calls
  `@String_dropLeft_$_292` and then the uncons kernel (`jvmprof.txt:55496-55511`; dropLeft is a
  separate function at `:3746-3757`, not inlined). The JVM pass can recognise
  `uncons(call @String_dropLeft_$_N(i, s))`, where the callee is elm/core's dropLeft specialization
  (verify the body shape: `i < 1 ? s : slice(i, length s, s)`), and emit
  `Elm_Kernel_String_charAtOrNone(i, s) : i32` = `i' = max(i, 0); i' < len ? codePointAt(i') : -1`.
  This is the same answer as uncons of the slice, because Java `codePointAt` looks only forward,
  and a lone low surrogate at `i'` is its own Char in both.
- The rest, if used, = `slice(i' + width, len, s)`.
- `Compiler.Parse.Number.charAtPos` (`Number.elm:578-583`) uses `Maybe.map Tuple.first |>
  Maybe.withDefault`. It matches only if those are inlined into tag tests and projections; it was
  0.9% of samples.

**What fusion adds on top of phase-5 slice views** (UnconsBench, `results/unconsbench.txt`, ns per
character over a 30 KB source; one megamorphic interface call per read in every row):

| | ASCII | UTF-16 source |
|---|---|---|
| (a) today: `String.slice` + `String.uncons` kernels | 2,047 | 5,379 |
| (b) O(1) views, no fusion: view (dropLeft) + rest view + Tuple2 + Just | 8.45 | 8.40 |
| (c) views + uncons fusion: only the dropLeft view | 4.16 | 4.34 |
| (d) dropLeft + uncons fused: `codePointAt(i)` | 2.90 | 2.43 |

- Views remove about 99.6% of today's cost. Uncons fusion halves what is left: it saves 3 of the
  4 allocations per character (rest view, Tuple2, Just) and the `Rt.getTag` test.
- dropLeft fusion removes the last allocation. C2's escape analysis might do the same once
  `String_dropLeft` is inlined, but only if the view does not escape.
- The perf report's 198 s at about 2 µs per read suggests roughly 1e8 reads per cold self-compile.
  At that count, (b) costs about 0.85 s, (c) 0.42 s and (d) about 0.3 s.

---

## 6. Task (E): structural equality and compare

### 6.1 How they appear in the MLIR

Chosen by `utilsIntrinsic` (`compiler/src/Compiler/IR/Kernel/Intrinsics.elm:518-600`):

| Elm | MLIR | JVM lowering today | callee size |
|---|---|---|---|
| `==` Int/Float/Char/Bool | `eco.int.eq`, `eco.float.eq`, `eco.char.eq`, `eco.bool.*` | inline bytecode (EcoToJvmScalar.cpp) | none |
| `==` String | `eco.string.eq %a, %b` (StringEq, no flag) | `invokestatic Rt.stringEq` (`EcoToJvmHeap.cpp:478`) | 20 B (+`str` 17 B, `String.equals`) |
| `==` any other boxed type, equal Mono types, no type variable or function | `eco.value.eq %a, %b : !eco.value` (`Ops.td:2000-2030`: no type attribute; `valueEq` flag) | `invokestatic Rt.valueEq` (`EcoToJvmHeap.cpp:472`) → `Structural.equal` | 14 B → **106 B, allocates an `ArrayDeque` (+ its `Object[17]`) on every non-identical call** (`Structural.java:109`) → `shallowEqual` **939 B**, `pushSlot` 151 B |
| `/=` | the same + `eco.bool.not` | the same | |
| `compare`/`<` String | `eco.string.cmp_order`, `eco.string.cmp3` + `eco.int.lt` | `Rt.stringCmpOrder` (16 B), `Rt.stringCmp3` (13 B) | |
| `compare`/`<` on tuples or lists of Int/Float/Char/String | CompositeCompare: inline sequence (SPAN_019 E1: `eco.project.tuple2`, `arith.cmpi`, `scf.if`, `eco.string.cmp3`, `eco.int.cmp_order`) | inline | |
| `compare` on other comparables, a type variable | `Elm_Kernel_Utils_compare` → `Rt.compare` → `Structural.cmp` (593 B) | | |
| `==` with a type variable | `Elm_Kernel_Utils_equal` kernel | `Utils.equal` → `Structural.equal` | |

Natively `eco.value.eq` expands into an inline identity test, a constant-bit test, and then a gc-leaf
kernel call (`EcoBackend.cpp:2681`, `expandValueEqFastPath`).

### 6.2 Compiler census and hot sites

In the compiler's MLIR (JVM profile; native in parentheses):

| op | sites |
|---|---|
| `eco.value.eq` | 1,284 (1,278) |
| `eco.string.eq` | 642 |
| `eco.string.cmp_order` | 290 |
| `eco.string.cmp3` | 278 |
| `eco.int.eq` | 1,505 |
| `eco.int.ne` | 215 |
| `eco.int.cmp_order` | 155 |
| `eco.char.eq` | 287 |

No `Elm_Kernel_Utils_equal`, `_compare` or `_cmp3` call remains: every equality and comparison is
typed at the site.

- **`Structural.cmp` has 0 samples** in the cold self-compile. The perf report's "cmp 592 B hot"
  comes from the method-size list, not from samples.
- **`Structural.*` on the stack: 4.14%** (923 samples, 793 as leaf).
  - Outermost frames: `equal` 345, `pushSlot` 283, `shallowEqual` 236, `pushLeftSpine` 47 (Dict
    equality).
  - First program callers: `Kv_getHelp_$_*` **71%** (`$_38421` 24.7%, `$_25128` 24.5%, `$_38924`
    11.7%, and others), `TypeTable.findStamped` 8.0%, `Solver.Translate.sameCanTypeIgnoringArrows`
    2.3%, `Engine.sameGlobalAncestors` 1.7%, `DecisionTree.extract` 1.6%, `Unify.unifyStructure` 1.6%.
- `Kv.getHelp` (`system-kernel-cpp/src/Kv.elm:172-189`) compares `h == hash && k == key`. That is
  one `eco.value.eq %17, %arg7` per probe whose stored hash matches (`jvmprof.txt:298329`), so
  nearly every call compares two **equal but distinct** structured keys (custom or tuple types:
  `custom:0:1:v` and `value` in the specs' `logical_param_types`). The cost is the deep walk plus the
  per-call ArrayDeque.

### 6.3 Where the type is statically known

- At every `eco.value.eq` the compiler knows the exact Mono type (`utilsIntrinsic` matches on
  `( a, x ), ( b, y )` with `x == y`). The MLIR loses it: the op has no attribute, and both
  operands are `!eco.value`.
- The JVM peephole sees only `Object, Object`. It knows the type only where an operand was just
  constructed (`eco.construct.*` with `layout`/`slot_kinds`), which is rare at equality sites.
- The JVM already reads `eco.type_table` for Debug output (`JvmTypeTable.cpp`, `eco.dbg`'s
  `arg_type_ids`). So a compiler change that adds `type_id = <TypeRegistry id>` to `eco.value.eq`
  (natively ignored, hash-neutral at the default as SPAN_020 does) would let eco-jvmc choose by type:
  - an **enum** (every constructor nullary: constants and `NullCons`): `if_acmpeq` + tag compare;
  - a **record or single-constructor type with a layout**: a generated per-type static
    `eq$T(Object,Object)` that compares fields with `getfield` at their kinds, nested boxed fields
    through their own `eq$T'` or `Structural.equal`;
  - **custom types**: tag first (`Custom.tag`), then the constructor's layout;
  - **`Maybe String`/`List Int`** etc.: compose.
  - Dict, Json, Bytes, Array, `Never`/functions, and recursion deeper than a bound: delegate to
    `Structural.equal`, which keeps exact semantics (Empty against `""`, NaN, Dict pair order,
    registered equalities).
- Without the compiler change, a runtime-only split still pays (§7.2).

### 6.4 Proposed runtime split

`Structural.equal(a, b)`:
- a tiny always-inlined entry (below 35 B): `a == b || equalNotSame(a, b)`;
- `equalNotSame` (about 170 B, below 325): String/String, Long/Long, then same-tag Customs and
  Records walked recursively up to depth 4 with typed slots read raw. Dict (tag 0xFFFF), the
  registered ranges (≥ 0xFFF0), mixed slot kinds and deeper nesting go to
  `equalSlow` = today's work-list walker.

The ArrayDeque is then allocated only on the slow path. `Structural.cmp` can get the same split,
but no compiler sample needs it.

---

## 7. Measurements (JDK 27, this container; `RD-method/bench`, `results/`)

### 7.1 JsArray.foldl: kernel loop against a call-site loop (Int elements, callback `acc + x`)

ns per element, median of 15 runs (minimum in parentheses), 1M elements.

| | kernel `JsArray.foldl$OJO_J` → `Closure.call_JJ_J` | call-site loop, `invokestatic` target | speed-up |
|---|---|---|---|
| polluted site (8 Int + 3 boxed closure classes through the kernel first), 32-element leaves (elm Array) | 1.457 (1.413) | 0.281 (0.249) | 5.2x |
| polluted, one flat `long[]` | 1.233 (1.158) | 0.115 (0.105) | 10.7x |
| monomorphic, leaves | 0.226 (0.215) | 0.193 (0.181) | 1.17x |
| monomorphic, flat | 0.138 (0.133) | 0.097 (0.094) | 1.42x |
| boxed accumulator (`foldl` → `foldO` → `call2`, `Object[]` of shared Strings), polluted | 2.406 (2.232) | 3.014 (2.931) | 0.8x |
| boxed, monomorphic | 0.829 (0.771) | 1.072 (1.025) | 0.77x |

- The polluted Int numbers are the realistic case: every fold in a program shares the kernel's call
  site, and C2 reports `failed to inline: virtual call` there.
- The boxed-accumulator rows did not show the expected gain. The callback body
  (`String.length` compare, a data-dependent branch) dominates, and the direct variant compiled
  slower. I could not pin the cause in the time available. Treat them as **inconclusive**, not as a
  regression.
- For the compiler's real callbacks (the bodies are most of the 5.95%), the saving is the call
  overhead per element, about 1.2 ns, plus whatever inlining the body enables. That is an estimate,
  not a measurement on the compiler.

### 7.2 `Structural.equal` against a split fast path (`EqBench`)

ns per comparison, median of 11 runs (minimum). All answers were checked equal to
`Structural.equal`.

| case | `Structural.equal` | fast path | speed-up | typed (`Rt.stringEq`) |
|---|---|---|---|---|
| two equal 11-char Strings (distinct objects), fresh JVM | 8.53 | 3.80 | 2.2x | 3.82 |
| `Ident "foo"` = `Ident "foo"` (1-slot Custom), fresh JVM | 13.85 | 3.55 | 3.9x | |
| 3-slot Custom with a String, an Int and a nested Custom, fresh JVM | 44.35 | 11.67 | 3.8x | |
| `{row = 1, col = 2}` (RecordJJ), fresh JVM | 8.13 | 1.69 | 4.8x | |
| tags differ, fresh JVM | 8.31 | 1.52 | 5.5x | |
| the same five, one JVM (shared, polluted profiles) | 10.85 / 15.89 / 47.05 / 11.14 / 11.97 | 3.71 / 6.23 / 28.56 / **33.09** / 4.56 | 2.9 / 2.6 / 1.6 / **0.34** / 2.6x | 3.68 |

- Fast-path sizes (javap): `equalFast` 170 B, `customs` 69 B, `slots` 190 B, `nested` 106 B, all
  below 325.
- The shared-profile Record row is a **regression** (33 ns against 11). The generic `slots` loop
  turns megamorphic over `Shape.kind`/`getLong` once Customs and Records share it. This is the
  argument for per-type generated `eq$T` methods (§6.3) or for separate Record and Custom loops,
  rather than one generic fast walker.
- A typed String site is already as fast as the fast path.

### 7.3 `uncons ∘ dropLeft` (`UnconsBench`)

See §5.3. (a) uses the real `eco.kernel.elm.String.slice`/`uncons`; (b)-(d) use a stand-in view
class.

---

## 8. Proposed work breakdown

Independent pieces, with file ownership. Native behaviour must not change: every compiler switch
must be hash-neutral at the default (the SPAN_020 pattern).

| # | piece | files | depends on |
|---|---|---|---|
| **A1** | JVM lowering of `eco.array.{map,indexed_map,initialize,foldl,foldr}`: direct inline loop (§4.1 A) and kernel-call fallback | new `runtime/src/codegen/jvm/EcoToJvmArray.cpp`; one dispatch line in `EcoToJvmFunction.cpp` (`:290-296`) and `EcoToJvmFunction.h`; extend `directCallbackUse`/`directShape` in `EcoToJvmList.cpp` (or move them to a shared helper); `jvm/CMakeLists.txt` source list; remove the `arrayTemplates` hint in `profileHintFor` (`EcoToJvmFunction.cpp:176-179`) | none |
| A2 | Java helpers `JsArrays.longsOf/doublesOf/charsOf/objectsOf` (empty-canonical, throw on a kind mismatch) | `jvm/runtime/src/eco/runtime/JsArrays.java` | none |
| A3 | Fixtures: `test/jvm/lowering/arrays-direct.mlir` and `arrays.mlir` (direct and fallback print the same), `test/jvm/dialect/array-direct.mlir`; E2E: `ArrayCallbackOrderTest`, `ArrayTemplateTiersTest`, `ArrayBoxedGcTest`, `TemplateCallbackFunctionValueTest` are already in the JVM manifest | `test/jvm/…` | A1 |
| A4 | Turn on `arrayTemplates` in the JVM profile; rebuild the corpus and compiler; gate on the JVM E2E tier and M1 | `test/jvm/eco-jvm-profile.json` (+ invariant JVM_PROFILE_001 text, profile.md) | A1-A3 |
| **C1** | Compiler: a new switch (`stringTemplates`, file key, hash token only when off) gating the String/Parser template ops separately from `spanIntrinsics` (`Expr.elm:8768`, `:8822`) | `compiler/src/Compiler/Config.elm`, `compiler/src/Compiler/GenerateMlir/Expr.elm`; invariants SPAN_013/SPAN_020 text; `EcoStringOps.td:257` comment | none |
| C2 | Compiler: with `spanIntrinsics` off, admit `AppendString` and emit a bare `eco.string.append` instead of `StringSpan.append` (`GenerateMlir/Intrinsics.elm:605-606`, `Expr.elm:1473`). 4,330 sites in the compiler go from the polymorphic `Utils.append` to `Rt.stringAppend` | the same two Elm files | none |
| **B1** | JVM lowering of `eco.string.{foldl,foldr,any,all,map,filter}` and `eco.parser.is_sub_char` (§4.1 B), with a kernel-call fallback | new `runtime/src/codegen/jvm/EcoToJvmString.cpp` (+ dispatch); helpers in `jvm/kernel/src/eco/kernel/elm/Parser.java` (`charAt`, result) | C1; coordinate with phase 5's String class |
| B2 | Fixtures and E2E: `StringCallbackTemplatesTest`, `StringTemplateTiersTest`, `StringTemplateGcTest`, `StringRopeLeavesTest`, `ParserSpanKernelsTest` (in the manifest) | `test/jvm/…` | B1 |
| **S1** | JVM uncons fusion: share `matchSite` from `Passes/EcoUnconsFusion.cpp` (header), a JVM rewrite emitting `Elm_Kernel_String_unconsChar`/`unconsRest`, and the dropLeft-call fusion → `charAtOrNone`; run in eco-jvmc before `convert-eco-to-jvm` | `runtime/src/codegen/Passes/EcoUnconsFusion.cpp` (refactor only; native output byte-identical), new `runtime/src/codegen/jvm/JvmUnconsFusion.cpp`, `EcoJvmDriver.cpp` (both pipelines, `:229-234` and `:331-334`), `jvm/CMakeLists.txt` | none |
| S2 | Java kernels `String.unconsChar(Object)I`, `unconsRest(Object)Object`, `charAtOrNone(long,Object)I` (port of `eco_string_uncons_char`/`_rest`, RuntimeExports.cpp) | `jvm/kernel/src/eco/kernel/elm/String.java` (or the phase-5 string owner) | phase-5 string representation |
| **E1** | Runtime split of `Structural.equal` (§6.4); keep `shallowEqual` as the slow path; separate Record and Custom loops | `jvm/runtime/src/eco/runtime/Structural.java`; `jvm/test/runtime/` self-test comparing against the slow path on a generated corpus | none |
| E2 | Compiler: `type_id` attribute on `eco.value.eq` (and `Elm_Kernel_Utils_equal` sites where typed), registered in the type table | `compiler/src/Compiler/GenerateMlir/Intrinsics.elm`/`Expr.elm`, `Ops.td` (an optional attribute; native ignores it) | none |
| E3 | eco-jvmc: per-type generated `eq$T` static methods selected by `type_id`, with fallback to `Structural.equal` | new `runtime/src/codegen/jvm/EcoToJvmEquality.cpp`, `EcoToJvmHeap.cpp:472` | E2 |
| (opt) | Compiler: stamp the self-recursive Array tree `helper` as the callee of its own `JsArray.foldl` (about 190 callee-less array templates in the compiler; helps native too) | `compiler/src/Compiler/MonoOpt/AbiCloning.elm` | none |

Order of value for the compiler self-compile:
1. S1/S2 with phase-5 views: the lexer's about 198 s → under 1 s; fusion itself is worth about 0.5 s
   on top of views.
2. E1: a share of the 4.1% (about 10 s), about half realistic.
3. A1-A4: bounded by the 5.95% inclusive under JsArray callback kernels; the call overhead is a
   fraction of that, likely 1-3 s.
4. C2: small.
5. B1: negligible for the compiler; it matters for user programs.

### Risks

- **Empty-array canonicity.** A typed `checkcast` on the shared empty `Object[]` throws. Every
  inline loop must test the length first, or use the A2 helpers.
- **`elem_kind`/`result_kind` trust.** Native trusts them, and so would the JVM. A mismatch, if one
  ever exists, becomes a `ClassCastException` on the JVM instead of silent corruption natively.
  Run the E2E tier with `-Deco.arrays.check=true` once.
- **Callback order.** Copy SPAN_014: folds in order; map, indexed_map, initialize, any and all
  first to last. String `any`/`all` walk forward although elm/core walks from the end. The
  `ListMapTemplate*`, `ArrayCallbackOrderTest` and `StringCallbackTemplatesTest` E2E tests pin this.
- **Method size.** About 555 array expansions at 40-70 B each in the compiler. Watch the 64 KB
  method limit and the 325-byte hot-inline limit of the callers (phase 3 added 60-120 B per list
  template without trouble).
- **Phase-5 strings.** B1 and S2 must use the new String accessor API. A String template loop that
  calls a non-inlined accessor per code point would lose most of the gain.
- **dropLeft recognition** keys on elm/core's specialization name and body shape. Verify the shape,
  not just the name, and fall back to plain uncons fusion.
- **Equality semantics.** Empty equals `""`, Floats in slots compare with IEEE `==` (not identity),
  Dict is compared by its in-order pairs, Json/Bytes through their registered or `StructuralValue`
  equality, and closures are unequal. A fast path must route every one of these to the slow walker;
  test against `Structural.equal` on random values.
- **Profile pollution in fast paths.** EqBench's Record row shows that a generic "fast" walker can be
  slower than today's once its call sites turn megamorphic. Prefer typed, per-site code (E2/E3) over
  more generic runtime code.
- **Switch hygiene (C1/C2).** Each new compiler switch must leave the default configuration's
  settings hash and bytecode byte-identical (the SPAN_020/021 evidence procedure: compile a
  span-heavy sample before and after and compare).

### Side observation (not measured)

elm/core's `Array.shiftStep = ceiling (logBase 2 (toFloat 32))` is recomputed on every iteration
of `Array_getHelp`/`setHelp`, in both native and JVM MLIR (`eco.float.log` ×2,
`eco.float.ceiling`; `out/off/RdArrayTest.ecoc.mlir` `@Array_getHelp_$_50`). LLVM folds it
natively. Whether C2 folds `Math.log` of a constant was not checked. `Array_getHelp` is 2.4% of
cold samples, so a constant fold in eco-jvmc (or a compiler CAF fold) may be cheap and worth a look.
