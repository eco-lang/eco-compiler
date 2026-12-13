# RB: the boxing census and the groundwork for type-specialised kernels, containers and state

Research for the JVM phase after phase 3 (research4). Scope: the areas the closure redesign does
**not** own: kernel-built records, constructors and tuples (2, 3), JsArray (4), runtime state
(5), higher-order typed kernel variants (6), and the census and gates the phase will be judged by.
Closure application (area 1) is counted here, because every census must see it, but designed by the
closure research. All numbers are one run on 2026-12-12/13 on the close-out toolchain
(`/tmp/jvm3/closeout/tools/{eco-jvmc,eco-runtime.jar}`, JDK 27.0.1.1).

Method, scripts and raw results: `RB-method/` (section 7 lists them). Nothing in the tree was changed.

**Summary.**

- Native reached "no program boxes a primitive" with four kinds of mechanism: (i) the compiler picks a
  typed kernel variant from the call's own types; (ii) templates and intrinsics replace the kernel call
  altogether (`eco.array.*`, `eco.string.foldl`, span intrinsics, `eco.hash`, byte-decoder fusion);
  (iii) every runtime-to-closure boundary carries a kind (`callClosureK`, `DirectCall`,
  `eco_apply_closure_eval` with a layout), and every runtime container that may hold a primitive is a
  word plus a kind; (iv) an assert that makes any box fatal, with a census to find the ones left.
- On the JVM, phase 3 removed the boxes at typed sites: the three micro-benchmarks now make 62, 121
  and 1 box per run. What is left is concentrated: **closure application is 55% of all boxes**
  (argument boxing, entry stubs, captures), **kernels boxing in Java are 40%** (half of them one
  site, `bytes/Reads.result`), and the boxes caused by the JVM profile switching off native's
  templates and intrinsics (`String.foldl` accumulator, `FNV.hash`) are 2.4%.
- 2 of the 31 `-- BOXES: 0` tests that ran pass on the JVM today (33 tests carry the directive).

## 1. How native reached zero (REP_BOX_001, REP_BOX_002)

### 1.1 The rule

REP_BOX_001: a primitive is boxed only where the callee's own ABI demands a boxed value, never
because an interface in between speaks only `HPointer`. REP_BOX_002 (plans/primitive-boxing-zero.md,
done 2026-12-08): no program creates an `ElmInt`, `ElmFloat` or `ElmChar` at all, and with
`ECO_FORBID_PRIMITIVE_BOXES` at 1 (`runtime/src/allocator/BoxPolicy.hpp:27`, on since 2026-12-08)
every boxing helper aborts with a FATAL naming the type and the stack. Measured at the end: self-build
0 (from 76,568), E2E corpus 0 (from 311,554; plans/primitive-boxing-zero.md §10).

### 1.2 The mechanisms

| # | Mechanism | Where | JVM analogue |
|---|---|---|---|
| N1 | **Typed kernel variants chosen in code generation from the call's own types.** `kernelInstanceSymbol` picks `_Int`/`_Float`/`_Char` by argument (`push`, `unsafeSet`, `succeed`, `MVar.put`, `Json.addEntry`, `Stream.write`, `Platform.leaf`, `FNV.hashed`...), by result (`Crash.crash`, `Debug.todo`, `Dynamic.unsafeValue`: `selectsByResult`), and by the element of what they build (`JsArray.map/initialize/indexedMap/initializeFromList`, `List.map2..5`: `resultElementSuffix`, `listElementSuffix`). `callInstanceArgTypes` refines a boxed type-variable parameter to the call's primitive argument type. | `compiler/src/Compiler/GenerateMlir/KernelAbi.elm:1-60` (doc), `:300-430` (`kernelInstanceSymbol`), `:497-540` (`callInstanceResultType`) | **Direct.** The compiler already emits the same suffixed calls under the JVM profile, and the Java kernels already have 124 typed variants (4d). But many only take the argument raw and then box it themselves, because what they store into is `Object`: 38 box explicitly (`JsArray.push/singleton/unsafeSet_X`, `Json.addEntry/succeed/decodeNull_X`, `Stream.write/enqueue/custom_X`, `Dynamic.from_typed_X`, `Debug.toString_typed_X`...) and others by autoboxing (`Scheduler.succeed_Int`, `MVar.put_Int`, `Platform.leaf_Int`). |
| N2 | **Templates and intrinsics instead of kernel calls.** `eco.array.{map,indexed_map,initialize,foldl,foldr}` with `callee`, `elem_kind`, `result_kind` (`arrayTemplates`); `ArrayGet/Set/Length/Push/Slice/...` span intrinsics (`IR/Kernel/Intrinsics.elm:928-1010`, gated by `spanIntrinsics`, `GenerateMlir/Expr.elm:1374-1450`); `eco.string.foldl/foldr/any/all/map/filter` with a typed accumulator (`result_kind = 1`); `eco.hash` (`hashIntrinsic`); byte-decoder fusion (`bytesFusion.decode`). | native default config | **Switched off by the JVM profile** (`test/jvm/eco-jvm-profile.json`; reasons in `design_docs/jvm-backend/profile.md:40-73`). The JVM has the mechanism for lists already: an `eco.list.*` template naming its `callee` is expanded inline with typed calls (JVM_LIST_002). The same expansion for `eco.array.*` and `eco.string.*` templates is the direct analogue; `eco.hash` is already lowered by the JVM (`EcoToJvmScalar.cpp:240-265`) and was turned off "for safety" only. |
| N3 | **Kind-aware calls from the runtime into closures.** `KSlot` (word + kind) and `callClosureK` (`runtime/src/platform/ClosureCall.hpp:32,56`) pass each argument in its kind and return the result in the closure's result kind; `DirectCall` (`elm-kernel-cpp/src/DirectCall.hpp:35`) caches a closure's slot kinds and result kind for per-element kernels and carries a fold accumulator raw; `eco_apply_closure_eval` (`RuntimeExports.cpp`) takes a kind layout and a desired result kind. The closure header carries a kind per parameter and the result kind (closures-and-calls.md:20-50), so the *runtime* converts at the boundary, never the caller. | runtime | **Needs a different shape.** A JVM `Closure` holds one `MethodHandle` of type `(Object[])Object`; there are no kinds on it. The analogue is typed entry points per kind signature (the closure research's subject). Until then every kernel that calls a closure boxes (4d). |
| N4 | **Closure slot kinds and result kinds.** Every closure has the kinds of its Elm type (REP_CLOSURE_003); `TypedKernelValues` (`compiler/src/Compiler/PreMono/TypedKernelValues.elm:1-40`) rewrites a polymorphic kernel used as a value into a lambda around a saturated call so the closure gets those kinds; `TypedDebugValues` does the same for `Debug.toString`/`Debug.log` values. | compiler | Direct for the compiler passes (they run before the backend, the JVM gets the same lambdas); the kinds themselves need the closure redesign. |
| N5 | **Runtime state is a word plus a kind.** Task payloads (kind in `header.unboxed`, HEAP_089 style), `Hash.Hashed` wrappers (HEAP_089), Dynamic payloads (HEAP_092), MVar contents, Task-binding and timer captures, stream queues, port payloads and command slots, the model (HEAP_045) and messages (PLAT_MSG_001: `msgKind_`, `sendToApp(router, KSlot)`, `composeTaggers`). | runtime, kernels | **Needs a different shape**: a Java field is either `long` or `Object`. Options in 4c. |
| N6 | **Canonical kinds for list cells and arrays** (HEAP_046): a cell or array holding an Int, Float or Char holds it raw in its kind wherever built; a kernel storing a value it received boxed takes the kind from the value's tag (`alloc::consConverted`, `arrayPushConverted`; JsArrayExports.cpp:126-150, 1019); an empty array is `allocArray(0)` (JsArrayExports.cpp:463) whose first push binds the kind; `appendN` takes the kind from whichever operand has elements (:610). | runtime | Cells: done (ConsJ/D/C, JVM_SHAPE_001/002 pick the class by the value's runtime class, the exact analogue of "kind from the tag"). Arrays: not done (JVM_REP_005: `Object[]`, all boxed). 4a. |
| N7 | **Hashed values and Dynamic payloads** hold primitives raw: `FNV.hashed_Int` etc., `Dynamic.from_typed_Int`, `unsafeValue_Int` (plans/primitive-boxing-elimination.md steps 6e, 6f). | kernels | The JVM has the variants (`Hashed`, `Dynamic.from_typed_Int`), but `Hashed.value` and `Dynamic.make`'s payload are `Object` (`eco/Hashed.java:34`, `eco/Dynamic.java:63`): they box. |
| N8 | **What a truly erased type variable does.** An unconstrained variable is `!eco.value` in every model and boxes whatever passes (value-representation.md, "Erased `a`"), but MONO_028 (a boxed Int only ever has static type Int) and MONO_029 (every view of a value is layout-equal, erased only if every view is erased) mean no Int ever flows through one: if any view knew it was an Int, the variable would not be erased. So erased variables cost zero boxes in practice. | monomorphizer | **Same on the JVM, verified:** in the eco MLIR of all 1,850 corpus programs under the JVM profile there are exactly **381** primitive `eco.box` ops and **343** primitive `eco.unbox` ops, and **every one** is a kernel argument or result (`String.foldl/foldr` accumulator, `JsArray.foldl/foldr` accumulator, `FNV.hash`, `FNV.value`, `JsArray.unsafeGet_Int`'s element; 2.2). None is at a join, a return or a direct call. Everything else is added by the JVM lowering. |
| N9 | **The assert and the census.** `ECO_ASSERT_NO_PRIMITIVE_BOX` in `alloc::allocInt/Float/Char`, `eco_alloc_*` and `SnapshotStore::box` (`RuntimeExports.cpp:1743-1761, 2042-2082`); compiled boxes always call the runtime (no inline primitive box, plans/primitive-boxing-zero.md §5); `eco_primitive_box_forbidden` (`RuntimeExports.cpp:1542`) prints the stack and aborts; unit-test binaries set `eco_primitive_boxes_permitted`. Census: `ECO_BOX_CENSUS_OUT=<file>` turns on `eco_box_census_note` (`RuntimeExports.cpp:1555`, counters + 10-frame backtraces), `eco_box_census_totals` (:1501); `scripts/box-census.py` symbolizes and groups by producer/site/file; `scripts/box-census-selfbuild.sh` runs the self-build. | runtime, scripts | 5. |
| N10 | **The `-- BOXES: n` directive** (`test/CheckPatterns.hpp:750-758, 947-962`): at most n boxes in the JIT child, read from the child's own counters (`ElmE2ETestBase.hpp:1524-1630`); `-- XFAIL-BOXES: <reason>` marks a BOXES-only failure as expected; a test with BOXES may not set the census variables with `-- ENV:`. AOT and JS parse and ignore it, and so does the JVM runner (`test/scripts/jvm-e2e/directives.js:404, 452`; `test/jvm/jvm_corpus.py:73`). | tests | 5. |

The 33 tests carrying `-- BOXES:` all say `0` (list and JVM result: `RB-method/results/boxes-directive-tests.tsv`):
elm/{EraseWrapperModelTest, TaskSucceedAsArgTest, KernelCallOverAppliedTest}, elm-core/TaskOnErrorCascadeTest,
elm-html/{HtmlLazyTest, LazyThunkTest}, eco-elm/{BoxesDirectiveZeroTest, BoxesDirectiveSortByTest,
SortByPrimitiveKeysTest, MsgIntSubMapTest, MsgCharCmdMapTest, ProgramIntMsgTest, WorkerIntModelTest,
MsgErasedWrapperTaskTest, MsgIntPortSubTest, PortLeafRawFloatCharTest, PortLeafRawIntTest},
eco-elm-json/JsonEncodeIntListNoBoxTest, eco-elm-bytes/AllocGroupNoInlineSpanCastTest,
eco-kernel/{MVarIntRoundTripTest, IfPrimitiveJoinTest, CrashPrimitiveBranchTest, MVarNewPutTakeRoundtripTest},
eco-mlir/{KernelValueCanonicalTest, DebugRawPrimitiveTest, ErasedWrapperTaskTest},
eco-system/{HashedRawPrimitiveTest, DomLayoutTest, StreamIntNoBoxTest, DomGoldenTest, MsgFloatTimeSubMapTest,
SystemEmptyLoopIntMsgTest, DynamicRawPrimitiveTest}. No test carries `XFAIL-BOXES` any more
(`BoxesDirectiveSortByTest` had it until step 1).

## 2. JVM census, static

### 2.1 What was counted and how

Script: `RB-method/census_static.py` (classification rules in its docstring, reproduced here).
Inputs: the SSA-form `jvm` dialect (`eco-jvmc X.mlir --emit=jvm-mlir`) of

- **M1**: `/tmp/jvm3/p08/m1t.mlir` (the compiler under the JVM profile, 274 classes, 86,916 methods;
  the last M1 of phase 3). Its eco text for the `_call_kind` split is research3's
  `/tmp/jvm3/ra/compiler.ecoc.mlir` (an earlier compiler build: 22,312 of 42,236 apply sites matched
  function by function, the rest are `?`). A fresh eco M1 could not be made: the 10 GB JS compile was
  OOM-killed beside the native `full` build.
- **corpus**: every program of `build/test-jvm/corpus/jvm` with status `ok`: **1,850 programs**, all
  suites (largest: WideCtor1100Test, WideRecord1100Test, CompilerIssue2281LongLineListTest, HashTypedTest).
  `_call_kind` matched for 58,154 of 58,166 apply sites.

Counted ops in generated code: `Rt.boxInt/boxFloat/boxChar`, `Long.valueOf`, `Double.valueOf`,
`ElmChar.of` (box) and `Rt.unboxInt/Float/Char`, `Long.longValue`, `Double.doubleValue`, `ElmChar.code`
(unbox). `Rt.boxBool` is not a box (two constants).

A box is classified by where its value goes (following an `aastore` to the consumer of the array, and
a `checkcast`), an unbox by where its operand comes from:

| Code | Cause | Rule |
|---|---|---|
| S1 / S2 | shape-class generic accessor | inside a generated `eco/program/shapes/*` class: `get(i)` boxes (S1), `create(Object[])` unboxes (S2); per slot of a class, not per site |
| E1 / E2 | closure entry stub | `~entry` method: result boxed (E1), argument unboxed from `Object[]` (E2) |
| A1 / A2 | closure application site | operand of `Closure.apply1..4/apply` (A1), its result unboxed (A2); split by the eco `papExtend`'s `_call_kind` |
| P1 | closure creation | stored into the `Object[]` given to `Closure.create`, or `patchSelf` |
| T2 | list-template capture | aaload from `Closure.applied` (the inline typed list templates reading a capture) |
| K1 / K2 | kernel parameter / result `Object` | operand / result of an `eco/kernel/**` call |
| L1 / L2 | closure-path list template | `ListOps.foldl/foldr` (no `callee`) accumulator |
| D1 | `eco.dbg` | operand of `Rt.dbg*` |
| W1 / W2 | wide layouts | `Rt.record/custom(Object[])` of a layout over 125 slots; aaload from a function's `Object[]` parameter (over 255 parameter slots, JVM_CGEN_004) |
| R1, J1, C1, F1, G1 / M2, J2, C2, F2 | return, join, direct call, heap slot, global / param, join, call result, field | an `!eco.value` return, block argument, direct-call operand, field or global holding a primitive |

### 2.2 Counts

Totals: M1 **9,052** boxes and **6,647** unboxes; corpus **32,267** boxes and **21,615** unboxes
(`RB-method/results/{m1,corpus}-static.tsv`, top functions per cause in `*-patterns.tsv`).

| Cause | M1 box | M1 unbox | corpus box | corpus unbox | Top source patterns |
|---|---:|---:|---:|---:|---|
| A apply site, `singleton_fast` | 1,070 | 54 | 11,652 | 727 | `List.foldrHelper` (9,080 corpus: the unrolled `foldr` applies `fn` to Int heads), `Maybe.map4`, the compiler's `Terminal_Main_lambda_*` (Bytes decoders) |
| A apply site, `segmentation_unknown` | 1,615 | 23 | 3,220 | 262 | wide closures (`WideClosureArity2047Test`), `andMap` decoders |
| A apply site, `direct_known_segmentation` | 171 | 8 | 762 | 242 | |
| A apply site, `generic_apply` / no `_call_kind` | 28 | 0 | 296 | 1 | |
| A apply site, unmatched (`?`, M1 only) | 4,052 | 289 | 0 | 0 | |
| E closure entry stub | 563 | 5,668 | 2,514 | 12,069 | `Basics.add`, `identity`, accessors, `composeR`; entry args: `Tuple.pair`, `Basics.add`, `Bytes` reads, `String.fromInt` |
| P closure capture | 940 | (T2) 74 | 2,190 | (T2) 536 | `SeqDict.collisionInsert`, stress harness loops, Bytes decoder `listStep`, parser `word1` |
| K kernel `Object` parameter/result | 106 | 28 | 381 | 341 | `String.foldl` acc (136), `FNV.hash` (128), `JsArray.foldl/foldr` acc (113), `JsArray.unsafeGet_Int` result (78 unbox), `FNV.value` (17 unbox) |
| L closure-path list template | 3 | 3 | 14 | 14 | `List.foldl/foldr` without a callee |
| D `eco.dbg` | 0 | | 1,385 | | `Debug.log` of a primitive |
| W wide layouts | 0 | 0 | 4,560 | 2,249 | the four Wide*Test programs |
| S shape-class accessors (per slot) | 504 | 500 | 5,293 | 5,172 | `CustomJ` (733 programs), `RecordJ5O`, `CustomJO` |
| R/J/C/F/G (joins, returns, direct calls, fields) | **0** | **0** | **0** | **2** (F2) | none: see N8 |

Answers to the brief's questions:

- **`eco.box` in the eco MLIR itself** (joins/returns of `!eco.value` from erased variables): **none**
  outside kernel calls, in either input. The 381 primitive `eco.box` in the corpus are exactly the
  K1 boxes, the 343 `eco.unbox` exactly K2 plus 2 F2. Natively the same calls do not exist, because
  the native profile turns them into templates: `StringRopeFoldlSliceTest` compiled with the default
  config has `"eco.string.foldl"(...) <{callee = @..._lambda_1, result_kind = 1}> : (!eco.value, i64,
  !eco.value) -> i64` and `ArrayCallbackKindsTest` 22 `eco.array.foldl`, 12 `eco.array.foldr`, 12
  `eco.array.map`, 6 `eco.array.initialize`, and zero primitive `eco.box` (checked:
  `/tmp/jvm4/rb/native/elm-core/*.txt`).
- **Kernels whose `!eco.value` parameter receives a box**: `String.foldl`/`foldr` (accumulator;
  native: `eco.string.foldl` template under `spanIntrinsics`), `JsArray.foldl`/`foldr` (accumulator;
  native: `eco.array.foldl` under `arrayTemplates`), `FNV.hash` (native: `eco.hash` under
  `hashIntrinsic`). Result unboxes: `JsArray.unsafeGet_Int` (native: `ArrayGet` span intrinsic),
  `FNV.value` (native: `hashIntrinsic`). So **no typed variant is missing**: each is a native
  template or intrinsic that the JVM profile disables (profile.md:40-73).
- **`filter_map`**: no box in either input (the JVM `eco.list.filter_map` path passes `Object`s that
  are already boxed values; the list templates with a callee unbox captures, T2).
- **`sort_with` and closure-valued callbacks**: their boxes are not in generated code but in
  `ListOps` (runtime), so only the dynamic census sees them (L1 is the fold accumulator only).
- **papCreate capturing a primitive**: P1, 940 (M1) / 2,190 (corpus) sites.

## 3. JVM census, dynamic

### 3.1 Tool

`RB-method/agent/BoxCensusAgent.java`, a Java agent (`-javaagent:box-census-agent.jar=OUT_PREFIX`)
built on the JDK's ClassFile API. It rewrites, in every class under `eco/` (program, runtime and
kernels) as it loads, each call of `Long.valueOf(J)`, `Double.valueOf(D)`, `ElmChar.of(I)` and
`Rt.boxInt/boxFloat/boxChar` into a counting call with a site id, and counts per site the calls of
the boxed-path entry points (`Closure.apply*`, `Closure.create`, `Shapes.record/custom/tuple2/tuple3/
cons(Object,Object)`, `Rt.record/custom`, the generic `get(I)` accessor, `ListOps.*`). The cause of a
box in generated code is decided at rewrite time by simulating the operand stack after it until the
box is consumed (the static rules of 2.1, applied to stack-form bytecode); a box inside the runtime or
a kernel is named by its method (`KJ <Kernel.method>`, `RJ <Class.method>`). Every 64th box at a site
records the three frames above it. It dumps `OUT.sites.tsv` and `OUT.stacks.tsv` from an `EcoMain`
exit hook (programs end with `Runtime.halt`, which skips shutdown hooks). Program output is unchanged
(the compiler's output MLIR was byte-identical with and without the agent).

"Boxes" are box operations, the analogue of native's count. "Allocating" excludes `Long`'s
[-128, 127] cache and `ElmChar`'s [0, 256) table; bytes are 16 per allocating box. `KJ` boxes made
inside kernels are split into **Elm values** (they become, or are read as, Elm values) and
**Java-internal** ones (`Long` keys of `HashMap<Long, …>` handle tables in `eco/kernel/io/**`,
`StreamTable`, `MVar`'s id table): the latter are not Elm boxes at all, but they allocate.

### 3.2 Results

**(i) The JVM-hosted compiler** (jar rebuilt from M1 with the close-out `eco-jvmc`) compiling
eco-system/HashTypedTest: 7.3 s plain, 9.5 s with the agent.
**15,340,106 boxes**, 6,822,047 allocating (109 MB); Int 15.1 M, Float 114 K, Char 109 K.

| Cause | Boxes | Allocating | Share | Top sites |
|---|---:|---:|---:|---|
| A1 apply argument | 8,105,648 | 4,440,763 | 52.8% | `Compiler.IR.Mono.normRankList` 1.80 M (applies a closure to an Int; the target, `_tail_mono_inline_52433`, returns an Int boxed: the 1.80 M of E1 below); the Bytes decoder lambdas `Terminal_Main_lambda_48073$cap` 0.86 M, `_48071` 0.49 M, `_45732` 0.42 M... (`Utils.Bytes.Decode` threading the Int offset through `andThen` closures) |
| E1 entry result | 3,023,476 | 78,619 | 19.7% | `_tail_mono_inline_52433~entry` 1.80 M, `lambda_26423~entry` 0.55 M, `InlineSimplify.countUsages~entry` 0.24 M |
| KJ in kernels (Elm values) | 3,263,765 | 1,899,689 | 21.3% | **`bytes/Reads.result` 2,193,278** (every `Bytes.Decode` read returns `Shapes.tuple2(long offset, long value)`, autoboxing both), `JsArray.initializeImpl` 401 K (`Long.valueOf(offset + i)` per element), `Reads.f64` 200 K, `String.indexes` 172 K, `Reads.string` 92 K, `String.all` 72 K, `JsArray.indexedMapImpl` 45 K, `JsArray.unsafeSet_Int` 39 K, `String.uncons` 26 K, `FileSystem.complete` 19 K |
| P1 capture | 858,223 | 316,675 | 5.6% | `Utils.Bytes.Decode.uintVMore` 247 K, `lambda_20773` 205 K |
| K1 kernel argument | 84,145 | 81,671 | 0.5% | `FNV.hash` |
| RJ in the runtime | 4,848 | 4,630 | 0.0% | `ConsJ.head()` (generic walkers) |

Events: `shape.get` 30.5 M (`ValueHash$Hasher.slot` 18.8 M, `Structural.pushSlot` 8.8 M,
`ValueHash$Hasher.dict` 1.4 M, `Structural.pushLeftSpine` 0.4 M, `bytes.Encoder.write` 0.7 M; none
boxes: these read boxed slots or use the typed getters), `Closure.apply*` 47.7 M,
`Closure.create` 10.7 M, `Shapes.cons(Object,Object)` 6.0 M, `Shapes.tuple2(Object,Object)` 1.3 M.
For scale: phase 3's profile of the same compile is 4,904 MB of allocation (phase3-report.md §5); the
boxes are 109 MB of it (2.2%), the closure argument and slot arrays 1,235 MB.

**(ii) The micro-benchmarks** (research3 `RA-method/bench`, compiled under the profile):

| Benchmark | Boxes | Allocating | Causes | Boxed-path events |
|---|---:|---:|---|---|
| BenchRecordFold | 62 | 2 | 60 A1, 2 `Tuple2JJ.get` | `Shapes.cons` 61,000,000 (`ListBuilder.buildO` building a list of records: not a box) |
| BenchListInt | 121 | 1 | 120 P1, 1 D1 | `Closure.create` 122 |
| BenchDictInt | 1 | 1 | 1 D1 | |

Phase 3 already took the hot loops of all three to zero boxes per element.

**(iii) E2E programs**: every program of 17 suites run once under the agent
(`RB-method/run-dyn-corpus.sh`; stress tests with `{"maxSize":100,"numLoops":100,...}` flags, as the
stress runner's defaults): **1,804 programs, 436,425,925 boxes**, 380 M allocating (6.09 GB); Int
391.4 M, Float 0.15 M, Char 44.9 M. 266 programs make no box; median 6, 90th percentile 804.
Two stress programs (EcoSystemWebSocket, EcoSystemSocket: Bytes decoding of 16 MB of socket data)
make 250 M of them; without those two:

| Cause | Boxes | Share | Programs | Top producers |
|---|---:|---:|---:|---|
| KJ kernels, Elm values | 80,697,463 | 43.2% | 745 | `Reads.result` (84.1 M over all, 234 programs), `String.foldr` 19.7 M (Char to the closure; mostly cached ASCII), `JsonValue.makeInt` 19.4 M (`Custom(0xFFF0, Long)`), `String.foldl` 12.1 M, `Decoders.runDecoder` 7.1 M (decoded Ints carried as `Object`), `String.all/any/map/filter` 4.4 M, `String.toInt` 1.1 M (`Just Int`), `Json.addEntry_Int` 0.9 M, `String.indexes` 0.7 M, `Parser.isSubChar` 0.6 M, `JsArray.initializeImpl` 0.26 M, `Stream.write_Int` 0.21 M, `Regex.createMatch` 0.10 M |
| A1 apply argument | 35,992,969 | 19.3% | 607 | `Bytes.Decode.loopHelp` (42.0 M over all), `CharCaseFullRangeTest.mixCodePoint` 5.6 M, `JsArrayEditTest` 2.6 M, `Maybe.map4` 0.7 M |
| E1 entry result | 17,930,511 | 9.6% | 416 | `CharCaseFullRangeTest` lambdas 14.9 M (String.foldl callbacks returning Int), `Html.Dom.lowerChar~entry` 0.86 M, `ArrayBoxedGcTest` 0.3 M, `identity~entry` 0.2 M |
| P1 capture | 16,475,573 | 8.8% | 354 | `BytesLoopFusionGcStressTest` 8 M, `mixCodePoint` 5.6 M, `StringTemplateGcTest.churn` 0.8 M |
| KJ kernels, Java-internal | 15,118,526 | 8.1% | 326 | `StreamTable.find/schedule/parkResume/takePending/...` (`HashMap<Long, …>` lookups), `SocketTables`, `WsTables`, `MVar`'s id map |
| K1 kernel argument | 10,259,040 | 5.5% | 60 | `String.foldl` accumulator 7.1 M, `FNV.hash` 3.2 M, `JsArray.foldl` 10 K |
| S1 shape-class `get(i)` | 8,826,110 | 4.7% | 167 | `CustomJ.get` 7.7 M (`Decoders.payload` reading a Json number), `CustomJ2O2`, `CustomJO`, `RecordJO` |
| RJ runtime | 1,435,401 | 0.8% | 548 | `ConsJ.head()` 1.25 M, `ConsC.head()`, `Tuple3JJJ.get`, `Tuple2OJ.get` (generic walkers: Printer, Json `addEntry`) |
| D1 `Debug.log` | 1,474 | 0.0% | 685 | |
| W1, X1, L1 | 6,910 | 0.0% | | |

Ten diverse programs (whole runs):

| Program (kind) | Boxes | Allocating | Top causes |
|---|---:|---:|---|
| elm-conformance/CharCaseFullRangeTest (String fold, Char) | 43,001,892 | 42,130,921 | E1 15.0 M, `String.foldl` 9.3 M, K1 `String.foldl` acc 6.8 M |
| eco-elm-json/RootStackJsonLargeKeyValueTest (Json) | 17,200,001 | 17,199,489 | `JsonValue.makeInt` 8.6 M, S1 `CustomJ.get` 4.3 M, `Decoders.runDecoder` 4.3 M |
| elm-json/DecodeLargeArrayTest (Json array) | 2,113,550 | 2,101,882 | `JsonValue.makeInt` 1.26 M, `runDecoder` 0.32 M, `CustomJ.get` 0.32 M |
| elm-conformance/ArrayBoxedGcTest (Array) | 719,271 | 715,752 | E1 0.31 M, `JsArray.initializeImpl` 0.2 M, `indexedMapImpl` 0.1 M |
| stress-elm/ArrayBuilderStress (Array) | 20,206 | 6,300 | E1, `initializeImpl`, `indexedMapImpl` |
| stress-elm/EcoSystemStreamReadUntilClosed (Task, stream) | 5,703,706 | 3,175,486 | `StreamTable.find` 2.7 M, `StreamTable.schedule` 1.2 M (Java-internal), A1 0.8 M |
| elm-core/TaskOnErrorCascadeTest (Task) | 20 | 0 | `Scheduler.succeed_Int` 11, P1 5 |
| eco-elm/MsgIntPortSubTest (port) | 2 | 0 | `Platform.leaf_Int` 1, `Tuple2JO.get` 1 |
| elm-conformance/StringSliceReverseSpanTest (String fold) | 2,131,845 | 250,965 | `String.foldl` 2.13 M (Chars to the callback) |
| elm-conformance/RegexMatchFormsTest (Regex) | 150,203 | 149,845 | `Regex.createMatch` 0.1 M (`Match` record's two Ints), `String.indexes` 0.05 M |
| stress-elm/BytesRoundtripNestedList (Bytes) | 172,635 | 95,417 | A1 90 K, `Reads.result` 55 K, P1 27 K |
| stress-elm/EcoSystemSocket (Bytes over a socket) | 123,652,432 | 121,718,036 | A1 50.8 M, P1 33.6 M, `Reads.result` 33.6 M |
| eco-kernel/MVarIntRoundTripTest (MVar) | 42 | 7 | `MVar` id map 8, D1 6, A1 5 |

Raw: `RB-method/results/dyn-e2e-{bycause,bysite,perprogram}.tsv`, `dyn-compiler-*.tsv`,
`dyn-bench-*.tsv`. **This is the baseline the phase will be judged against.**

### 3.3 What the two censuses say together

1. **Closure application (A1, E1, P1 and their unboxes) is 55% of the E2E boxes and 78% of the
   compiler's.** It belongs to the closure redesign. Two producers dominate everywhere: Int offsets
   threaded through `Bytes.Decode` `andThen` closures (`loopHelp`, the compiler's cache reader), and
   Char/Int callbacks of `String.foldl`-style kernels.
2. **One kernel site, `bytes/Reads.result`, is 19% of all E2E boxes and 14% of the compiler's**, and
   it needs no design: `Shapes.tuple2(newOffset, value)` with two `long`s autoboxes both and the
   family factory then unboxes them into a `Tuple2JJ`. A typed `Shapes.tuple2(long, long)` overload
   removes all of it.
3. **The JVM profile's switched-off templates cost 5.5%** (K1) plus their consequences in E1 and A1
   (the callbacks of `String.foldl`, `JsArray.initialize` cannot be typed while the kernel calls them
   through `Closure.apply`). Native removed exactly these with templates.
4. **Json numbers, decoded values and Java-internal tables are 20%**, all of them in kernel code that
   holds a `long` and puts it in an `Object`.
5. Task payloads, MVar contents, port values and messages are a handful per program (a box per
   effect), and the model and messages never showed up in any measured program.

## 4. Facts for the type-specialised design

### 4a. JsArray

**Kernels and suffixes** (`jvm/kernel/src/eco/kernel/elm/JsArray.java`, 406 lines, 41 public methods;
the compiler's rules: `GenerateMlir/KernelAbi.elm:321-370`, `resultElementSuffix` :432-470):

| Kernel | Variants | What the suffix fixes |
|---|---|---|
| `empty` | none | |
| `singleton` | `_Int`, `_Float`, `_Char` | the element (argument) |
| `length` | none (returns `long`) | |
| `push` | `_Int/_Float/_Char` | the element (argument 0) |
| `unsafeSet` | `_Int/_Float/_Char` | the element (argument 1); the index is always raw (`i64`, KERN_006) |
| `unsafeGet` | `_Int` | **the index only** (argument 0 is Int); the element comes back `Object` whatever its type |
| `slice`, `appendN` | `_Int` | the Int parameters only |
| `initialize` | `_Int`, `_Int_Int/_Float/_Char` | first `_Int`: size/offset raw; second: the element of the array built (from the result type) |
| `initializeFromList` | `_Int`, `_Int_X` | first: max raw; second: the element of the array in the result tuple |
| `indexedMap` | `_Int`, `_Int_X` | first: offset raw; second: the element of the array built |
| `map` | `_Int/_Float/_Char` | the element of the array built (the callback's result kind) |
| `foldl`, `foldr` | none | (accumulator and element both type variables) |
| `unsafeInsert`, `removeIndex` | none (index raw) | eco/system's SeqDict/Kv trie nodes |

Native (`elm-kernel-cpp/src/core/JsArrayExports.cpp`): variants store in the named kind; unsuffixed
roots take the kind from the value (HEAP_046, :1019), `empty` allocates a fresh `allocArray(0)`
(:463) with no bound kind, the first push binds it (:126-150), `appendN` takes the kind from the
operand that has elements (:610-625). Under the native profile almost none of this is called from
hot code: `ArrayGet/Set/Length/Push/Slice/AppendN/Singleton` are span intrinsics and
`map/indexedMap/initialize/foldl/foldr` are `eco.array.*` templates (2.2).

**elm/core Array** (`elm/core/1.0.5/src/Array.elm`): `Array_elm_builtin length startShift tree tail`
(slot kinds `[1, 1, 0, 0]` in the eco MLIR: two raw Ints, two boxed JsArrays); `type Node a =
SubTree (Tree a) | Leaf (JsArray a)` (:127-129), `Tree a = JsArray (Node a)`. So the tree is
always an array of boxed `Node`s, and only the leaves and the tail hold elements of type `a`.
`get` is `JsArray.unsafeGet` on a leaf or the tail (:269-285), `set` `unsafeSet` (:309-337), `push`
`JsArray.push` on the tail (:346), `foldl/foldr/map/indexedMap` the kernels over leaves and tail
(:475-564), `initialize` `JsArray.initialize` (:184, 203).

**Every other Java user of JsArray-as-`Object[]`** (`instanceof Object[]` / `(Object[])` casts and
JsArray readers; count per file): `elm/JsArray.java` 84 `Object[]` mentions; `elm/json/JsonValue.java`
23 (a Json array is `Custom(0xFFF2, [Object[] of Values])`, :188, :210); `elm/List.java` 19
(`fromArray`/`toArray`, :85); `platform/PortJson.java` 13 (Array trees decoded/encoded for ports,
:456-499); `elm/json/Decoders.java` 13 (`decodeArray`); `elm/json/ElmArrays.java` 11 (builds an
`Array_elm_builtin` from a Java list: leaves, subtrees, tail, :41-66); `eco/ValueHash.java` 10
(hashing arrays and tree nodes, :440-538); `eco/dynamic/JsonMapping.java` 8; `eco/dynamic/AutoDecode.java`
8; `runtime/Printer.java` 6 (:827, :846); `platform/Flags.java` 6; `elm/json/PortBridge.java` 6 (:69-70);
`elm/json/JsonBuild.java` 6; `eco/SeqDictTrie.java` 6 (KERN_009 trie slots, :27-60); `eco/dynamic/Walker.java`
6 (:365-385); `elm/json/JsonWriter.java` 5; `elm/json/JsonParser.java` 5; `runtime/Structural.java` 4
(equality, :232); `elm/html/JsonRead.java` 4 (:126); `elm/Bytes.java` 4; `elm/Time.java` 4;
`elm/String.java` 3; `elm/Regex.java` 3; `eco/dynamic/TypeGraph.java`. Json arrays and SeqDict slots
only ever hold boxed values, so they stay `Object[]` in any design; the element-kind question arises
only for elm/core `Array`'s leaves and tail and eco/system's `Array`-backed structures.

**The `Object[]` confusion risk is real and handled by hand today**: `Shapes.custom(tag, Object...)`
spreads a lone `Object[]` argument as the field list, so `ElmArrays.java:41, 51` and
`JsonValue.java:188` write `new Object[] {leaf}` explicitly, and `JsArray.java:120` relies on
`tuple2` not being varargs. A `long[]`/`double[]`/`int[]` cannot be confused this way (it is not an
`Object[]`), an `Object[]` JsArray still can.

**Representation options.**

| Option | Kinds told apart by | Cost | Notes |
|---|---|---|---|
| A. raw `long[]`, `double[]`, `int[]` (Char), `Object[]` | `instanceof long[]` (one class check) | none beyond the array | Every `Object[]` reader above gains three arms or a helper; the varargs risk stays for `Object[]` |
| B. wrappers `JsArrayJ/D/C/O` with a final field | `instanceof JsArrayJ` | +16 bytes and one indirection per array | removes the varargs risk; the printer, equality and hash recognise arrays by class, not by "is an `Object[]`" |
| C. A for J/D/C, B (`JsArrayO`) for boxed | | +16 bytes only for boxed arrays | |

The empty array: native has no kind until the first push; the JVM keeps one shared zero-length
`Object[]` (JVM_REP_005) and every reader treats any zero-length array as empty, whatever its class;
`push_Int` on it returns `new long[]{v}`. That needs no compiler change.

How the element kind is known at each operation: (1) a typed suffix the compiler already emits
(`singleton/push/unsafeSet_X`, `map_X`, `initialize/indexedMap/initializeFromList_Int_X`) builds that
class; (2) an operation on an existing array (`slice`, `appendN`, `length`, `foldl/foldr`,
`unsafeInsert`, `removeIndex`) keeps the input's class (`appendN` the non-empty operand's, as native);
(3) an unsuffixed `push/unsafeSet/singleton` (element type erased or boxed) takes the class from the
value's runtime class (JVM_SHAPE_002 makes this sound: a `Long` is only ever an Int). Missing on the
compiler side: **result-typed `unsafeGet`** (`unsafeGet_Int_Int` returning `long`, etc., selected
like `map`'s `resultElementSuffix`), and either fold variants with a typed accumulator or, better,
`arrayTemplates` on under the JVM profile with an inline expansion in the lowering (the list-template
machinery of JVM_LIST_002). Arrays of arrays (tree nodes) are always `Object[]`.

Dynamic weight today: `JsArray.initializeImpl`/`indexedMapImpl`/`unsafeSet_Int`/`push_Int` boxes
0.5 M in the compiler and 0.45 M in E2E, plus the E1/A1 boxes of their callbacks; the larger cost is
bytes (`JsArray.push` 8.3% and `setImpl` 2.6% of the compiler's allocation, phase3-report.md §11).

### 4b. Kernel-built records, constructors and tuples

shapes-f7/ classified the construction sites (185 table rows over three files). By what the kernel
holds when it builds:

| Group | Rows | Examples | Design |
|---|---:|---|---|
| **Primitives in hand** (a Java `long`/`double`/`int` autoboxed into the factory) | 58 of 185 | `Reads.java:65` `tuple2(offset, value)` (2.2 M / 84 M boxes), `Parser.java:107,162,200,226` (`tuple3`/`tuple2` of Ints), `JsonValue.java:175,183` (`Custom(0xFFF0, Long)`, 19.4 M), `String.java:376,446` (`Just Int`, `Just Float`), `Str.java:85`/`String.java:339` (`indexes` cells), `Regex.java:135` (`Match` record `{index, number}` Ints), `HttpKernel.java:257,280,282,283` (Metadata, Sending/Receiving), `Time.java:47,61`, `TimeManager.java:100` (`Posix`), `Bytes.java:115-160` (encoder ctors), `SocketTables`, `Dynamic`, `AutoDecode` | a typed factory: zero boxes |
| Values copied from other shapes (`c.get(i)`) or received boxed from generic walkers (`List.fromObjects`, `ListOps` pass-through, Json/Dynamic decoders), or holding only boxed values (Strings, lists, customs) | most of the other 127 | `HttpManager.java:105`, `List.java:50`, `ListOps.java:26`, `Walker`, `PortJson` | pass-through: no new box if the walker copies by kind (`getLong`) instead of `get` |
| Values out of closures (`Closure.apply` results) | a few of them | `Json.java:226`, `List.mapN`, `ListOps.map` | depends on the closure ABI |

The kernel-built records natively and their layouts (record fields: raw first, then boxed, by name):
Http `Metadata` `{statusCode : Int | headers, statusText, url}` = `R:JOOO`; Http `Progress`
`Sending {sent, size}` = `R:JJ` inside `C:O`, `Receiving {received : Int | size : Maybe Int}` =
`R:JO` inside `C:O`; Regex `Match` `{index, number | match, submatches}` = `R:JJOO`. Common
constructors: `Just x`/`Ok x`/`Err x` = `C:J`/`C:D`/`C:C`/`C:O` (tag 0 or 1; `Nothing` is `Empty`);
tuples from `uncons` (`T2:CO` for `(Char, String)`), `initializeFromList` (`T2:OO`), Bytes reads
(`T2:JJ`, `T2:JD`, `T2:JO`), Parser (`T3:JJJ`, `T2:JJ`); `Posix` = `C:J`; `Zone` = `C:JO`;
`Order` is a `NullCons`.

**Can a kernel name a per-program class?** Not statically: `eco/program/shapes/CustomJ` exists only
if the program uses that layout, and is registered by `Main.<clinit>` (JVM_SHAPE_003). Options:

1. **Typed tuple and cell factories now.** Tuples and cells are already fixed runtime families
   (`eco/runtime/shape/Tuple2JJ`, `ConsJ`, …; `Families.java`). Adding `Shapes.tuple2(long, long)`,
   `tuple2(long, Object)`, … (16 + 64 overloads, or a handful the kernels use) and calling them is
   allocation-free and needs no design. `Shapes.cons(long, Object)` exists already (`Shapes.java:155`).
2. **Fixed runtime families for small custom and record layouts.** In the corpus 113 distinct
   layouts are generated; the **47 of at most three slots account for 69% of program uses** (4,538 of
   6,574 class instances; `CustomO` 940 programs, `CustomJ` 733, `RecordO3` 608, `CustomJO` 303, …).
   Moving all layouts of ≤ 3 slots into the runtime (4 + 16 + 64 classes each for `Custom` and
   `Record`, as for tuples) lets a kernel write `new CustomJ(tag, v)` with no box and no lookup. It does
   not break the "program registers its shapes" rule in substance: registration exists so the factory
   can find a program's class for a layout, and a runtime family needs none (tuples are already
   handled this way). It changes JVM_SHAPE_003's wording (generated classes only above three slots)
   and the class names generated code references; equality, printing and hashing are by kind, not
   class (JVM_SHAPE_004), so nothing else moves.
3. **Exactly-typed `MethodHandle`s per layout**, looked up once by layout key and cached in a static
   final of the calling kernel (`static final MethodHandle MK_CJ = Shapes.typedFactory("C:J")`,
   `(int, long)Object`). Allocation-free after JIT inlining, but only if the handle is constant at the
   call site (a `static final` resolved after registration: kernels load after `Main.<clinit>`, which
   holds today); if the layout is not registered the handle must fall back to a `GenericCustom`
   builder, which then boxes. More moving parts than option 2.

Recommendation: 1 at once (it removes 19% of all boxes), 2 for customs and records; 3 not needed.
Layouts above three slots built by kernels (`Metadata` `R:JOOO`, `Match` `R:JJOO`) stay with the
boxed factory, at one box per field per object, or get a fixed class each if the census shows them.

### 4c. Runtime state

| State | Java holder today | Box on a hot path? (census 3) | Kind-carrying option | Verdict |
|---|---|---|---|---|
| Task payload | `platform/Task.java:32` `final Object value`; `Scheduler.succeed_Int` (`elm/Scheduler.java:24`) boxes | 378 in the compiler run, ≤ 11 per E2E program | `TaskJ/TaskD/TaskC` subclasses with a `long`/`double`/`int` field, or a `long raw` + `byte kind` pair in `Task` | one box per effect: negligible; do it only with the closure redesign, which must deliver the payload to a typed continuation anyway |
| MVar contents | `eco/MVar.java:44-46` `Slot.value : Object`; id table `HashMap<Long, Slot>` (:52) | the id `Long`s (8 per MVar test) more than the values | `long raw` + `kind` in `Slot`; a `LongMap` for ids | small |
| Model | `platform/Effects.java:54` `static Object model` | none measured | field pair `(long raw, int kind)` beside it | only matters for `Program () Int msg`; cheap to do |
| Messages, taggers | `Effects.deliverToApp(Object)` :378, `sendToApp` :385, `applyTaggers` :359, `Ports.java:67` `Pending(Object value)` | ≤ 2 per message (`Platform.leaf_Int` 1, `Tuple2JO.get` 1 in MsgIntPortSubTest) | `PLAT_MSG_001` analogue: `msgKind` from `update`'s entry; needs typed closure calls | after the closure redesign |
| Process mailbox | `platform/ElmProcess.java:31` `ArrayDeque<Object>` | self-messages are customs | none needed | |
| `Hash.Hashed` | `eco/Hashed.java:34` `final Object value` | `FNV.hashed_Int` boxes | `HashedJ/D/C` subclasses | small |
| Dynamic payload | `eco/Dynamic.java:63` `make(long typeId, Object payload)` | `Dynamic.make` 8 per test | typed `make_Int(long, long)` into a `C:JJ`-like class | small |
| Json number | `elm/json/JsonValue.java:175,183` `Shapes.custom(K_INT, Long.valueOf(v))` | **19.4 M** (`makeInt`) + **8.8 M** reading it back (`CustomJ.get` from `Decoders.payload`) | `new CustomJ(0xFFF0, v)` (4b option 2) and `getLong(0)` in the decoders | **large: do it** |
| Decoded values | `elm/json/Decoders.java` `runDecoder` returns `Object` | **7.1 M** | the decoder interpreter carries `(long, kind)` for primitive results, as native's does ("the decoder interpreter carries every decoded value with its kind", value-representation.md) | **do it** |
| `Posix` | `elm/time/TimeManager.java:100` `Shapes.custom(0, currentTimeMillis())` | per tick | `new CustomJ(0, ms)` | trivial with 4b |
| Bytes decoder results | `elm/bytes/Reads.java:65` `Shapes.tuple2(long, long)` | **84 M** | typed tuple factory (4b option 1) | **do it first** |
| Java-internal id tables | 43 `Map<Long, …>` declarations in 20 files (`io/stream/StreamTable.java:120-156,332`, `io/net/SocketTables`, `io/ws/WsTables`, `io/HandleTable`, `eco/MVar.java:52`, …) | **15.1 M** (8% of E2E boxes; 2.7 M in one stream test) | a primitive-keyed open-addressing `LongMap<V>` in `eco.kernel.io` | mechanical; not Elm boxes, but they allocate and would trip a strict census |

The line native draws ("word + kind" everywhere) is not worth copying field by field: the per-effect
holders measure at tens of boxes per program. The holders that matter are the ones a loop goes
through: Bytes reads, Json numbers and decoded values, and id lookups.

### 4d. Higher-order kernels and their callbacks

Every kernel that calls an Elm closure (64 `Closure.apply*` sites in 29 kernel files; the main ones
below), with its typed variants and the callback's kinds (`a`/`b` = the program's kinds at the call;
`O` boxed; the element kind of an array is its runtime class under 4a):

| Kernel | Variants | Callback signature in kinds |
|---|---|---|
| `JsArray.map` | `_Int/_Float/_Char` (result element) | `a -> X` (X from the suffix; `a` the source array's kind) |
| `JsArray.indexedMap` | `_Int`, `_Int_X` | `J -> a -> X` |
| `JsArray.initialize` | `_Int`, `_Int_X` | `J -> X` |
| `JsArray.foldl/foldr` | none | `a -> b -> b` (`b` the accumulator; native: `eco.array.foldl` with `result_kind`) |
| `List.map2..map5` | `_Int/_Float/_Char` (result element) | `a -> b (-> c …) -> X` |
| `List.sortBy` | none | `a -> comparable` (key kind J/D/C/O) |
| `List.sortWith` | none | `a -> a -> Order(O)` |
| `ListOps.map/indexedMap/filter/foldl/foldr/any/all/mapN` (templates without a callee) | none | `a -> X`, `J -> a -> X`, `a -> Bool(O)`, `a -> b -> b` |
| `String.map` | none | `C -> C` |
| `String.filter/any/all` | none | `C -> Bool(O)` |
| `String.foldl/foldr` | none | `C -> b -> b` (native: `eco.string.foldl` with `result_kind`) |
| `Parser.isSubChar` | none | `C -> Bool(O)` |
| `Json.addEntry` | `_Int/_Float/_Char` (the entry) | `X -> Value(O)` |
| `Json` decoders (`runDecoder`: `map`, `map2..8`, `andThen`) | none | `a.. -> b`, kinds of the decoded fields |
| `Bytes.decode` (decoder closures) | none | `Bytes(O) -> J -> (J, a)` |
| `Regex.replace` | none | `Match(O) -> String(O)` |
| `Stream.custom` (step), `Stream.write/enqueue` | `_Int/_Float/_Char` (state / value) | `s -> …` with `s` X |
| `Scheduler.andThen/onError`, `Task` bindings | `succeed_X`, `fail_X` | `a -> Task(O)` (`a` the task's payload kind) |
| `Time.now` (`millisToPosix`), `Time.every` taggers | none | `J -> Posix(O)`, `Posix(O) -> msg` |
| Platform taggers (`Cmd.map`, `Sub.map`, ports) | `Platform.leaf_X` | `a -> msg` (`msg` the app's kind: PLAT_MSG_001) |
| `VirtualDom.lazyThunk` | none | `() -> Node(O)` |

These define the functional-interface shapes kernels need: one-argument `J->J`, `J->D`, `J->O`,
`O->J`, `C->C`, `C->O`, `C->J->J` (fold with Int accumulator), `O->O->O`, `J->O->X`. The closure
research decides how a `Closure` exposes them; the kernels then call the typed entry for the kinds
they hold, and the `_X` suffixes tell the kernel which result kind to ask for.

### 4e. Generic accessors (`get(i)`) still on hot paths

Calls of the boxing `get(I)` accessor, by caller (events; a call boxes only when the slot is
primitive):

| Caller | E2E calls | Compiler calls | Boxes it causes |
|---|---:|---:|---|
| `json/JsonBuild.finishObject`, `finishArray` | 17.7 M, 10.6 M | | reads `O` slots of builder cells: none |
| `json/Decoders.payload` | 16.0 M | | **`CustomJ.get` on Json numbers: 7.7 M boxes** (use `getLong`) |
| `eco/ValueHash$Hasher.slot`, `.dict`, `.entriesIn` | 0.6 M, 0.6 M | 18.8 M, 1.4 M | none (typed fast paths for raw slots) |
| `runtime/Structural.pushSlot`, `pushLeftSpine`, `dictPairs` | 1.9 M | 8.8 M, 0.4 M, 0.4 M | none |
| `runtime/Printer.customHeap`, `typedRecord`, `builtinContainer` | 3.4 M, 0.4 M, 0.4 M | | a box only for a primitive slot printed through `get` (2 in DebugRawPrimitiveTest) |
| `elm/html/HtmlWriter.field` | 1.1 M | | |
| `bytes/Encoder.write` | 0.55 M | 0.7 M | reads the encoder constructors' fields; no `S1` box was attributed to it |
| `Effects.gatherEffects`, `Decoders.arg`, `JsonValue.elements`, `WsKernels.open` | 0.3–0.4 M each | | |
| `ConsJ/ConsC.head()` (generic head) | | | 1.25 M / 0.12 M boxes (`Json.addEntry`, `List` walkers, Printer) |

## 5. Verification design

### 5.1 A census switch: `-Deco.box.census=<file>`

- **Where to count.** Make every Elm box go through four runtime helpers: `Rt.boxInt/boxFloat/
  boxChar` for generated code (already so), and a kernel-facing `eco.runtime.Box.ofInt/ofFloat/ofChar`
  for Java code; forbid `Long.valueOf`, `Double.valueOf`, `ElmChar.of` and autoboxing to `Object` in
  `eco.kernel.*`/`eco.runtime.*` outside `Box` and an allow-list of Java-internal uses (a static
  check over the compiled classes with the ClassFile API, the way `check-jvm-shape-access.sh` checks
  field access: any `invokestatic Long.valueOf(J)` outside the list is an error). The shape classes'
  generated `get(i)` call `Long.valueOf` directly today; they should call `Rt.boxInt` so the switch sees them.
- **Counting.** `Rt.boxInt` etc. read one `static final boolean CENSUS = Boolean.getBoolean(
  "eco.box.census") || System.getProperty("eco.box.census") != null` (a constant after class init: the
  JIT removes the branch when off) and call `BoxCensus.note(kind)`, which increments a counter and,
  every N-th box, records a `StackWalker` sample (the agent's method). `EcoMain.terminate` writes
  `<file>` (TSV `int float char stack`) from its exit hooks, before `Runtime.halt`.
- **Until that lands**, `RB-method/agent/` is the census: it needs no tree change and counts the same
  sites plus every raw `Long.valueOf`.
- **`-- BOXES: n` on the JVM.** The runner (`test/scripts/jvm-e2e/directives.js:452`) keeps the parsed
  limit instead of discarding it, runs a BOXES test with `-Deco.box.census=<run>/<T>.boxes.tsv`, and
  fails it when the total exceeds n, printing the top stack, as `ElmE2ETestBase.hpp:1547-1590` does;
  `XFAIL-BOXES` the same; a JVM-only expectation (`-- XFAIL-BOXES-JVM:`) lets the 28 tests that fail
  today be marked until their cause is fixed. Today (`RB-method/results/boxes-directive-tests.tsv`):
  31 of the 33 ran (the two elm-html tests were not run); **2 pass** (BoxesDirectiveZeroTest, AllocGroupNoInlineSpanCastTest);
  the others make 1 to 40,017 boxes (JsonEncodeIntListNoBoxTest: `JsonValue.makeInt`,
  `Json.addEntry_Int`, `CustomJ.get`; StreamIntNoBoxTest 19,282: stream id tables; DomGoldenTest 822:
  String callbacks; most of the rest 1 to 40: `Scheduler.succeed_Int`, `Platform.leaf_X`, `Tuple2xx.get`,
  `Debug.log`, MVar ids). WorkerIntModelTest exited 134 under my runner (it needs its flags).

### 5.2 A hard mode: `-Deco.box.forbid=true`

The analogue of `ECO_FORBID_PRIMITIVE_BOXES`: `Rt.box*` and `Box.of*` throw an `Error` naming the kind
and the stack (exit as `EcoMain`'s internal error, so a test sees it), except at allow-listed causes.
What is legitimately unavoidable on the JVM:

| Cause | Why it stays | Natively |
|---|---|---|
| An erased type variable | an Int never flows through one (N8), so it costs nothing; keep it allowed for safety | same (allowed by REP_BOX_001, never reached) |
| `Debug.toString` / `Debug.log`'s printer view, port and flags codecs, `Dynamic`'s boxed root, `FNV.value`'s boxed root, host API (`PortHost`) | a documented boxed contract (REP_BOX_001 (2)) | same list |
| Layouts wider than 125 slots, functions with more than 255 parameter slots (W1/W2) | the JVM's own limits (JVM_SHAPE_003, JVM_CGEN_004) | no counterpart |
| The generic `get(i)` | a walker without types; must be replaced by `kind(i)` + typed getter, not allowed | `FORBID_LAYOUT_001` |

Mechanism: a thread-local "permit" depth that the allow-listed entry points raise (`Box.permit(() ->
…)` around the printer's boxed view, the port codecs, the wide paths); a box with depth 0 is the
error. Run the corpus and the compiler once with it on before making it the default, as native did
(§8 of plans/primitive-boxing-zero.md).

### 5.3 A static gate

`census_static.py` as a check: **zero `Rt.box*`/`Long.valueOf`/`Double.valueOf`/`ElmChar.of` in
generated code except codes W1/W2 and S1 (until the `get(i)` boxes are gone) and D1 (until typed
`Rt.dbg` overloads exist)**, counted over M1 and the corpus, with the per-cause counts printed. Today
it would report the 2.2 numbers; each work item below has a target cause that must go to zero. Combined
with a class-file scan of the runtime and kernel jars for raw boxing calls (5.1), this covers both
sides.

## 6. Proposed work split (areas 2–6)

Ordered by boxes removed per unit of work, using 3.2 (E2E totals over all 1,804 programs; compiler run
in brackets).

| # | Item | Removes (E2E / compiler) | Size | Depends on closures? | Risks |
|---|---|---:|---|---|---|
| 1 | **Typed tuple and cell factories in kernels**: `Shapes.tuple2/3` overloads for the fixed families; `Reads.result/f64/string`, `Parser` tuples, `String.indexes` (`cons(long, …)`), `initializeFromList` | 84.3 M + 0.8 M (19.5%) / 2.65 M (17%) | 1 runtime file, ~6 kernel files, ~15 sites | no | none: families exist |
| 2 | **Fixed runtime families for ≤ 3-slot customs and records** (`CustomJ`, `CustomO`, …; 4b option 2) and typed kernel construction: `JsonValue.makeInt/makeFloat`, `String.toInt/toFloat`, `Posix`, `Time` zones, Bytes encoder ctors, Http progress | 19.4 M + 1.1 M + small (4.7%) / small | lowering (`EcoToJvmShapes.cpp` names), runtime families (generated like the tuple families by `gen_shapes.py`), JVM_SHAPE_003 amended; ~12 kernel files, ~40 sites | no | class-name churn in fixtures and `check-jvm-shape-access.sh` |
| 3 | **Kind-carrying Json decoding and reading**: `Decoders` carries `(long, kind)` results; `payload` reads `getLong(0)`; `Json.addEntry_Int` and `ConsJ.head()` walkers read typed | 7.1 M + 7.7 M + 0.9 M + 1.3 M (3.9%) | `elm/json/Decoders.java`, `Json.java`, `JsonBuild.java`, `PortJson.java` | the `map`/`andThen` callbacks: yes | the decoder interpreter's shape |
| 4 | **Primitive-keyed id tables** (`LongMap`) in `eco.kernel.io` and `MVar` | 15.1 M (3.5%) | 43 declarations, 20 files | no | none functional; churn in the system kernels |
| 5 | **Re-enable native templates under the JVM profile**: `hashIntrinsic` (lowering exists), `arrayTemplates` and the string folds of `spanIntrinsics` (a profile switch of their own) with inline typed expansions in the lowering, like JVM_LIST_002 | K1 10.3 M (2.4%) and the E1/A1 boxes of those callbacks (CharCaseFullRangeTest alone 15 M E1) / 0.08 M | compiler config + profile, `EcoToJvmList.cpp`-style expansion for `eco.array.*`, `eco.string.foldl/foldr/any/all/map/filter`; profile.md §4 | no: a template with a `callee` calls the target directly | the string ops need the JVM's string representation (UTF-16 `String`) to walk code points like `String.java` does |
| 6 | **JsArray typed storage** (4a, option A or C) plus result-typed `unsafeGet` variants | 0.45 M boxes, ~11% of the compiler's bytes | `JsArray.java` (41 methods), ~20 reader files (4a list), `KernelAbi.elm` (`unsafeGet` result suffix), `ElmArrays.java` | the per-element callbacks: yes (until item 5's array templates) | every `Object[]` reader; printer/equality/hash parity (E2E is the oracle) |
| 7 | **String/Char callback kernels** (`String.foldl/foldr/map/filter/any/all`, `Parser.isSubChar`) without templates | 36.6 M (8.4%, 90% cached ASCII, so few bytes) | `String.java`, `Parser.java` | **yes**: typed closure entries `C->C`, `C->O`, `C->b->b` | |
| 8 | **Typed `Rt.dbg` overloads** (`dbg2(long, …)`, `dbgUntyped(long)`) | D1: 1,385 static sites, ~1,500 dynamic | `EcoToJvmHeap.cpp:440-470`, `Rt.java:400-430` | no | none |
| 9 | **State holders**: `Task` payload kinds, `Hashed`, `Dynamic`, model, messages (PLAT_MSG_001 analogue) | ≤ 100 per program | `platform/Task.java`, `Scheduler.java`, `Effects.java`, `Hashed.java`, `Dynamic.java` | messages and continuations: yes | lowest value; do last, with the closure work |
| 10 | **Census switch, hard mode, BOXES enforcement, static gate** (5) | (verification) | `Rt.java`, a `Box` class, `EcoMain`, `directives.js`/runner, a class-file check script, `census_static.py` as a gate | no | allow-list discipline |

Closure application (A1, E1, P1: 55% of E2E boxes, 78% of the compiler's) is the closure redesign's;
its biggest producers are Bytes decoders (`Bytes.Decode.loopHelp`, the compiler's cache reader) and
`String.foldl`-style callbacks, so item 5 (templates with a direct `callee`) also removes part of it
before the redesign lands. Suggested order: 10 (tool first, as natively) → 1 → 8 → 4 → 2 → 3 → 5 →
6 → (closure redesign) → 7 → 9. Items 1, 2, 4 and 8 are independent of each other and of the closure
work.

## 7. Method and reproduction (`RB-method/`)

| File | What |
|---|---|
| `census_static.py` | the static classifier (2.1); `run-static.sh CORPUS M1_JVM[:M1_ECO] OUT` runs it over a corpus and M1 |
| `agent/BoxCensusAgent.java`, `build-agent.sh` | the dynamic census agent (3.1); needs JDK 24+ (`java.lang.classfile`) |
| `run-dyn-corpus.sh CORPUS OUT SUITE…` | lowers and runs each program under the agent (60 s limit; `FLAGS_FILE` for stress flags) |
| `run-dyn-compiler.sh JAR RUNTIME AGENT DIR` | the JVM-hosted compiler on HashTypedTest, plain and under the agent, outputs compared |
| `run-dyn-bench.sh DIR` | research3's three benchmarks under the agent |
| `census_dyn_report.py [--by cause\|group\|site] [--stacks] PREFIX\|DIR…` | sums `*.sites.tsv` |
| `results/` | `{m1,corpus}-static.tsv`, `{m1,corpus}-patterns.tsv`, `dyn-compiler-*`, `dyn-bench-*`, `dyn-e2e-{bycause,bysite,perprogram}.tsv`, `boxes-directive-tests.tsv` |

Scratch (not kept): `/tmp/jvm4/rb/` (corpus copy and its `*.jvm.mlir`, the agent build, the private
JDK, the per-program runs). Caveats: the M1 apply split is 53% matched (2.1); stress tests ran with
the stress runner's default sizes; programs that need a port host or a server ran without one (the
census then covers what they did before failing); `elm-http`, `elm-html` and `elm-time` were not run.
