# JVM backend corpus census (G1 and G2)

Sub-plan: `plans/jvm-backend-02-profile-and-corpus.md`. Profile, configuration mechanism and the
`spanIntrinsics` compiler switch: `profile.md`. Reproduce with `test/scripts/jvm-compile-corpus.sh`
(about 25 minutes with 8 jobs: setup, the 1,112 candidates under the profile, the same under the
default config, the 30-program sample under 27 one-switch variants, analysis).

**Toolchain:** the compiler (`build/compiler/build-xhr/bin/guida.js`, target `guida`) and `ecoc`
(target `ecoc`) were rebuilt from the current sources on 2026-12-12, the compiler with the
`spanIntrinsics` switch. Every count below comes from `mlir-opt --allow-unregistered-dialect
--mlir-print-op-generic` text of the compiler's bytecode, and **every G1 and G2 program parses and
verifies with the current-source `ecoc --emit=mlir`** (status `ok`; 0 verification failures among
the 1,100 candidates that compile). No op in G1 or G2 is missing from the current dialect.

Generated data, beside this file in `census/`:

| File | Contents |
|---|---|
| `G1-ops.tsv` | per op: occurrences, programs, every attribute name seen (with count), multi-result count, whether the current dialect defines it |
| `G1-op-shapes.tsv` | per op: every distinct `(operand types) -> (result types)` with its count (603 shapes) |
| `G1-func-attrs.tsv` | `func.func` discardable attributes |
| `G1-kernels.tsv` | kernel symbols: programs, declared signatures (with count), declaration attributes |
| `G1-stats.json` | sizes, nesting, `@main`, CAFs, globals, string lengths, multi-result functions |
| `G2-*` | the same for the 78 G2 programs |
| `workers-all-*` | the same for all 113 compiled workers (G2 plus workers with ports or in unregistered suites) |
| `manifest-summary.tsv`, `manifest-out-reasons.tsv` | gate counts per suite; exclusion reasons |
| `default-vs-profile.tsv` | op and attribute counts, default config vs profile, over the 1,100 programs that compile |
| `sample-variants.tsv`, `sample-variant-deltas.tsv` | the 30-program sample under each one-switch variant |

## 1. Manifest (`test/jvm/manifest.tsv`)

Columns `suite, test, gate, reason, noncore_kernels`; 2,170 rows, every test in
`R2-test-classification.tsv`. Compiled: R2's 1,095 core-only tests plus the 17 R2 could only
classify by imports (1,112). Gate rules, from the fresh MLIR:

- **G1**: compiled and verified; every `is_kernel` symbol is elm/core (`Elm_Kernel_{Basics,Bitwise,
  Char,Debug,JsArray,List,Platform,Process,Scheduler,String,Utils}_*`) or
  `Elm_Kernel_VirtualDom_text`, which is declared; `Elm_Kernel_Platform_worker` is not; the suite is
  registered in the `test` binary; the test has an output check (`CHECK`,
  `CHECK-NOT/NEXT/SAME/DAG/LABEL`) or no check directive at all, and no `JS-ONLY`.
- **G2**: the same, but a `Platform.worker` (declares `Elm_Kernel_Platform_worker`) that registers
  **no port** (`Elm_Kernel_Platform_register{Incoming,Outgoing}Port`).
- **out**: everything else, with the reason.

| Suite | G1 | G2 | out | total |
|---|---|---|---|---|
| elm | 633 | 6 | 20 | 659 |
| eco-elm | 165 | 5 | 8 | 178 |
| elm-core | 104 | 5 | 0 | 109 |
| eco-mlir | 22 | 15 | 16 | 53 |
| eco-elm-bytes | 15 | 0 | 20 | 35 |
| eco-divergence | 14 | 7 | 28 | 49 |
| eco-elm-core | 8 | 0 | 0 | 8 |
| elm-conformance | 0 | 35 | 34 | 69 |
| eco-elm-conformance | 0 | 3 | 0 | 3 |
| eco-system | 0 | 2 | 296 | 298 |
| all other suites | 0 | 0 | 689 | 689 |
| **total** | **961** | **78** | **1,131** | **2,170** |

Exclusions (`manifest-out-reasons.tsv`):

| Reason | Tests |
|---|---|
| not compiled: R2 class uses packages beyond elm/core (bytes, json, parser, regex, time, url, http, html, eco/system, eco/kernel) | 625 + 110 stress-elm + 30 elm-bugs + 1 conformance = 766 |
| `COMPILE-ERROR` test | 230 + 55 elm-bugs + 7 elm-bug-fixes = 292 |
| worker that registers ports (G2 excludes ports) | 25 + 4 elm-bugs = 29 |
| core-only but suite not registered in `test` (elm-bugs 25, stress-elm 5, elm-bug-fixes 2) | 32 |
| compile failure (all 12 in elm-bugs: 5 type mismatches, 1 cyclic value, 1 naming error, 2 `Map.!` crashes, 2 "compiler bug" crashes, and `File`, a helper module whose name collides with elm/file) | 12 |

Against the Nov-30 numbers (960 G1, 0 G2): G1 gains `elm/MutualLetRecIntAfterSiblingCaptureTest`
(it verified under neither the old compiler nor the old `ecoc`; now it does). The 4 tests that
failed with port/flags type errors under the old compiler (eco-elm `PortLeafRawFloatCharTest`,
eco-divergence `PortCharEchoTest`, `PortDictSetEchoTest`, `FlagsNativeTypesTest`) now compile; all
are workers. **G2 went from 0 to 78** because workers no longer reference any Json kernel: the
current compiler registers the flags by type id (`@main {eco.flags_type = N}` and
`Elm_Kernel_Platform_registerFlagsType`) instead of a generated Json decoder, and port values
cross natively. Every compiled worker's kernels are elm/core.

No candidate was excluded for its directives. 957 of the 961 G1 tests have output checks; 4 have no
check directive at all (`eco-elm/ElmPipeProbe`, `elm/EntryAuxWithMain`, `elm/LetSeparatedStagingTest`,
`elm/NonEntryMainAux`): they stay in G1 and pass when they compile, lower and run (exit 0), as on the
native runner. (A test with only non-output checks, `CHECK-MLIR` and the like, is out.) 30 also carry
`CHECK-MLIR`/`CHECK-MLIR-NOT`/`BOXES`/`TEXT-MLIR` lines, which the JVM runner ignores.

## 2. Supported-op set for G1

**117 distinct ops over 961 programs** (`G1-ops.tsv`). Attribute names are every name seen on the
op, inherent or discardable.

**Change from the Nov-30 G1 set** (116 ops):

- **Gone (9):** `eco.array.{get,set,length,push,slice,singleton,append_n}` (removed from the dialect;
  now `Elm_Kernel_JsArray_*` calls), `eco.string.length` (now `eco.span.length`),
  `eco.string.append` (now `Elm_Kernel_Utils_append` calls, 128 programs, because String `++` is a
  span intrinsic gated by `spanIntrinsics`).
- **New (10):**

| Op | Occ. | Programs | Attributes | Shapes | From |
|---|---|---|---|---|---|
| `eco.span.length` | 717 | 71 | `family` (always `1 : i32` = string), `published` (unit) | `(!eco.value) -> i64` | `String.length` (`stringLengthOp`); on the JVM `String.length()` |
| `eco.string.eq` | 70 | 32 | none | `(!eco.value, !eco.value) -> i1` | `==`/`/=` on Strings (ungated, plain) |
| `scf.if` | 152 | 21 | none | `(i1) -> i64` 130, `(i1) -> i32` 22 | inline code, e.g. ASCII `Char.toUpper/toLower` (`eco-divergence/CharSimpleCaseTest`) |
| `arith.cmpf` | 282 | 2 | `predicate` (2 `ogt`, 4 `olt`, 7 `ord`, 14 `uno`), `fastmath` | `(f64, f64) -> i1` | Float ordering with NaN (`eco-divergence/FloatIeeeSemanticsTest`) |
| `arith.select` | 119 | 25 | none | `(i1, i64, i64) -> i64` 97, `(i1, i32, i32) -> i32` 22 | |
| `arith.extui` | 672 | 21 | none | `(i1) -> i64` | |
| `arith.subi` | 374 | 28 | `overflowFlags` | `(i64, i64) -> i64` 336, `(i32, i32) -> i32` 38 | |
| `arith.andi` | 288 | 18 | none | `(i1, i1) -> i1` | |
| `arith.ori` | 94 | 2 | none | `(i1, i1) -> i1` | |
| `arith.addi` | 6 | 2 | `overflowFlags` | `(i32, i32) -> i32` | |

**No `eco.span.*` op other than String `eco.span.length`, no `eco.string.{shape,width,
utf8_enabled,rest_view,reverse,append,foldl,foldr,any,all,map,filter}`, no `eco.array.*`** remains.
**The `eco.list.*` templates are present** (the profile keeps `list.chunks` on since 2026-12-12,
`profile.md` §2.1): `map` 356, `foldl` 937, `foldr` 461, `reverse` 407, `length` 120, `filter` 41,
`indexed_map` 30, `sort_with` 28, `filter_map` 18 (+ 36 `unwrap_yield`), `map2..5` 18/4/2/2,
`concat` 17, `drop` 11, `take` 9, `any` 6, `all` 2, `append` 70 (with `kind`), and `eco.project.closure`
873 (a closure's capture read before a template that calls its `callee`); no chunk-node op
(`eco.list.node_kind/cons_head/cons_tail/chunk/make_chunk`). The `eco.string.*` ops that
remain are `eq` (above), `cmp3` 96 (`-> i64`), `cmp_order` 29 (`-> !eco.value`, an `Order`),
`from_int` 805 (`i64 ->`), `from_float` 14 (`f64 ->`).

**Control flow and functions**

| Op | Occ. | Programs | Attributes | Shapes |
|---|---|---|---|---|
| `func.func` | 13,531 | 961 | `sym_name`, `sym_visibility` (always `private`), `function_type`, `eco.logical_param_types`, `eco.logical_result_types`, `eco.caf_memo`, `eco.shadow_roots`, `eco.flags_type`, `is_kernel` | never more than one result |
| `eco.return` | 13,531 | 961 | none | `!eco.value` 11,753, `i64` 1,547, `f64` 173, `i32` 58 |
| `eco.call` | 12,707 | 961 | `callee`, `eco.cse_safe` | 90 shapes; always exactly one result |
| `eco.case` | 8,067 | 579 | `case_kind` (`bool` 7,870, `ctor` 105, `int` 42, `str` 35, `chr` 15), `tags`, `string_patterns` (35) | scrutinee `i1`/`!eco.value`/`i64`/`i32`; results: 1 (6,276), 3 (69), 4 (534), 5 (1,160), 6 (8), 7 (20) |
| `eco.yield` | 16,439 | 579 | none | terminator of every `eco.case` region |
| `scf.while` / `scf.condition` | 1,850 | 396 | none | 37 loop-carried shapes over `!eco.value/i64/f64/i32/i1` |
| `scf.yield` | 2,154 | 402 | none | terminates `scf.while` bodies and `scf.if` regions |
| `scf.if` | 152 | 21 | none | see above |
| `eco.dbg` | 3,044 | 961 | `arg_type_ids` | `(!eco.value, !eco.value)` 1,953; `(!eco.value, i64)` 963; `(!eco.value, f64)` 103; `(!eco.value, i32)` 25 |
| `eco.type_table` | 961 | 961 | `types`, `fields`, `ctors`, `func_args`, `strings`, `type_meta` | module-level |
| `eco.global` | 238 | 127 | `sym_name` (`__eco_caf$<F>`) | module-level |

No `cf.*`, `eco.joinpoint`, `eco.jump`, `eco.crash`, `eco.expect`, `eco.load_global`,
`eco.store_global`, `eco.make.*`, `eco.to_heap`/`from_heap`, `eco.project.closure`, allocation or
RC op appears.

**Constants, boxing, heap objects**

| Op | Occ. | Programs | Attributes | Shapes |
|---|---|---|---|---|
| `arith.constant` | 40,622 | 911 | `value` | `i64` 21,724; `i1` 7,711; `i32` 6,504; `f64` 4,683 |
| `eco.constant` | 10,406 | 961 | `kind`, **always 2 (Empty)**; True/False are `arith.constant true/false : i1` + `eco.box` | `() -> !eco.value` |
| `eco.constant.null_cons` | 1,051 | 56 | `tag` | `() -> !eco.value` |
| `eco.string_literal` | 7,320 | 961 | `value` | `() -> !eco.value`; longest 47 UTF-16 units |
| `eco.box` | 2,240 | 263 | none | from `i1` 2,193, `i64` 26, `f64` 21 |
| `eco.unbox` | 762 | 145 | none | to `i1` 692, `i64` 33, `f64` 27, `i32` 10 |
| `eco.construct.custom` | 4,700 | 306 | `tag`, `size`, `constructor`, `slot_kinds` | 28 shapes |
| `eco.construct.record` | 456 | 178 | `field_count`, `slot_kinds` | 38 shapes |
| `eco.construct.tuple2` | 1,309 | 210 | `unboxed_bitmap` | 13 shapes |
| `eco.construct.tuple3` | 157 | 44 | `unboxed_bitmap` | 16 shapes |
| `eco.construct.list` | 5,906 | 414 | `head_kind` (0 2,216; 1 2,923; 2 486; 3 281), `head_unboxed` | `(!eco.value/i64/f64/i32, !eco.value) -> !eco.value` |
| `eco.project.custom` / `record` | 11,176 / 4,758 | 274 / 166 | `field_index` | `(!eco.value) -> !eco.value/i64/f64/i32` |
| `eco.project.tuple2` / `tuple3` | 3,186 / 224 | 232 / 33 | `field` | same |
| `eco.project.list_head` / `list_tail` | 3,477 / 3,497 | 357 / 354 | none | head: same; tail: `-> !eco.value` |
| `eco.get_tag` | 5,892 | 441 | none | `(!eco.value) -> i32` |

**Closures**

| Op | Occ. | Programs | Attributes |
|---|---|---|---|
| `eco.papCreate` | 3,239 | 479 | `function`, `arity`, `num_captured`, `slot_kinds`, `_fast_evaluator`, `_result_kind` (1/2/3), `self_capture_indices` (108) |
| `eco.papExtend` | 6,610 | 363 | `remaining_arity`, `slot_kinds`, `_call_kind` (`singleton_fast` 5,084, `segmentation_unknown` 877, `direct_known_segmentation` 619, `generic_apply` 27), `_capture_abi`, `_fast_evaluator`, `_pap_prefix`, `_result_kind`, `_stage_hint` |
| `eco.papCreateGroup` | 9 | 7 | `functions`, `arities`, `capture_counts`, `num_captured`, `slot_kinds`, `fast_evaluators`, `cross_edges`, `_result_kinds`; 2 or more results |

No `papCreate` names a kernel symbol directly any more (Nov-30 had one, `Debug.todo`).

**Scalar ops** (no attributes; Int `i64`, Float `f64`, Char `i32`, Bool `i1`; comparisons return
`i1`; `cmp_order` returns `!eco.value`, an `Order`):

- `eco.int.`: `add` 10,276, `sub` 795, `mul` 1,112, `div` 44, `modby` 1,175, `remainderby` 32,
  `negate` 256, `abs` 4, `pow` 10, `and` 152, `or` 4, `xor` 4, `complement` 2, `shl` 67, `shr` 39,
  `shru` 244, `eq` 1,503, `ne` 6, `lt` 224, `le` 307, `gt` 698, `ge` 113, `cmp_order` 149,
  `toFloat` 1,934 (`i64 -> f64`).
- `eco.float.`: `add` 1,229, `sub` 1,144, `mul` 585, `div` 758, `negate` 129, `abs` 3, `pow` 6,
  `sqrt` 6, `log` 1,128, `sin`/`cos`/`tan`/`asin`/`acos`/`atan`/`atan2` 2 each, `min` 18, `max` 24,
  `eq` 13, `ne` 7, `lt` 14, `le` 6, `gt` 17, `ge` 10, `cmp_order` 25, `isNaN` 7, `isInfinite` 6
  (`f64 -> i1`), `round` 588, `floor` 88, `ceiling` 569, `truncate` 14 (`f64 -> i64`).
- `eco.char.`: `toInt` 565 (`i32 -> i64`), `fromInt` 1,194 (`i64 -> i32`), `eq` 13, `ne` 6, `lt` 8,
  `le` 1, `gt` 3, `ge` 3, `cmp_order` 15.
- `eco.bool.`: `not` 80, `and` 1, `xor` 63.
- `eco.value.eq` 309 (`(!eco.value, !eco.value) -> i1`).

**Non-eco ops:** `arith.constant`, `arith.cmpi` (6,662: `(i32, i32)` 6,028 with predicates `eq`
5,910, `ugt` 81 (8), `ult` 37 (6); `(i64, i64)` 634 with `ne` 227, `slt` 155 (2), `sgt` 155 (4),
`eq` 97), `arith.cmpf`, `arith.xori` (1,753, `i1`), `arith.andi`, `arith.ori`, `arith.select`,
`arith.extui`, `arith.subi`, `arith.addi`, `scf.while`, `scf.condition`, `scf.yield`, `scf.if`,
`func.func`, `builtin.module`. (MLIR `cmpi` predicates: 0 eq, 1 ne, 2 slt, 4 sgt, 6 ult, 8 ugt;
`cmpf`: 2 ogt, 4 olt, 7 ord, 14 uno.)

**Function attributes** (`G1-func-attrs.tsv`): `is_kernel` (1,816 declarations),
`eco.logical_param_types` / `eco.logical_result_types` (11,126), `eco.shadow_roots` (961, one per
program, on the `<Module>_main_$_0` thunk), `eco.caf_memo` (238), and **new: `eco.flags_type`**
(961, on `@main`: an `i64` type id of the flags, 4294967295 = no flags). Absent under the profile:
`eco.gc_leaf`, `eco.flags_schema` (gone from the current compiler); `eco.list_chunks` (961, on `@main`)
is present and ignored by the JVM lowering. Kernel
declarations have a dummy body (`eco.constant Empty; eco.return`).

## 3. Shapes

- **No value-word op** (`tag_word`, `untag`, `word_tag`, `is_word`, `constant.spare`,
  `hashed.view`, `hashed.value`): 0 in G1, G2 and all 113 workers.
- **No multi-result `func.func`** and no SSA aggregate type anywhere.
- **`@main`**: `func.func private @main() -> !eco.value attributes {eco.flags_type = N : i64}`, body
  `eco.call @<Module>_main_$_0()` then `eco.return` (961/961). Workers call
  `@__eco_register_ports()` first.
- **CAFs**: `"eco.global"() {sym_name = "__eco_caf$F"}` + `func.func private @F() -> !eco.value
  attributes {eco.caf_memo}`; 238 in G1, all returning `!eco.value`, every global with its
  function.
- **`eco.dbg`**: the value operand is passed unboxed when it is an Int/Float/Char (§2 shapes);
  `arg_type_ids` holds plain type ids (no kind bits; the native lowering adds bits 31:30 from the
  operand type).
- **Sizes**: functions per program max 929 (median 5). Largest functions, in ops: 7,369
  (`eco-divergence/WideClosureArity2047Test`, `WideClosureArity2047Test_big_$_1`), 6,719 (same test,
  `step7`), 4,842 (`elm/WideRecord1100Test` and `eco-divergence/WideCtor1100Test`, `make`), 4,303
  (`eco-elm/CovInlineManyInlinableCallsInOneFunctionTest`). These are the 64 KB method-limit risks.
- **Deepest region nesting**: 8 (`elm/DeepNestStressTest` main), then 7 (`List_takeFast` in several
  programs).
- **String literals**: longest 47 UTF-16 units; **none over 20,000**.

`eco.type_table`, verbatim (`elm/CaseSingleCtorBoolTest`, `ecoc --emit=mlir`):

```mlir
eco.type_table <types = [[0, 0, 4], [1, 0, 3], [2, 4, 0, 1]], fields = [[1, 1]], ctors = [[0, 0, 0, 1]], func_args = [], strings = ["ForceMultiline", "field0", "CaseSingleCtorBoolTest.ForceMultiline"], type_meta = [[-1, 0, 0], [-1, 0, 0], [2, 0, 0]]>
```

Type 0 is primitive String (kind 0, prim 4), type 1 primitive Bool (prim 3), type 2 a custom type
(kind 4, first ctor 0, 1 ctor). `type_meta` has one entry per type: `[name_index, builtin, flags,
item...]`; type 2's name is string 2, `"CaseSingleCtorBoolTest.ForceMultiline"`, builtin 0, flags 0.
A record's entry carries its slot indices in field-name order, e.g. `[-1, 0, 0, 0, 1]` in
`elm/WrapperUnionFieldTest`. Entry lengths seen over the whole corpus: 3 (8,964), 4 (1,520),
5 (245), 6 (238), 7 (11), 8 (17), 9 (6), 11 (2); `builtin` values seen 0-4 (Maybe 1, Dict 2,
Set 3, Array 4). Every table has all six attributes.

**`design_docs/jvm-backend/type-table-format.md` matches this**: six array attributes, every
`types/fields/ctors/type_meta` element an array of integers (including `-1`), `func_args`
integers, `strings` strings. One correction to that document: it says an `eco.dbg` id carries the
slot kind in bits 31:30. In the MLIR it does not; the kind is the SSA type of the value operand
(`i64`/`f64`/`i32`), and only the native lowering packs it into the id. A JVM lowering that boxes
the raw operand and passes `arg_type_ids` unchanged gives the printer plain type ids.

## 4. Default config vs profile (1,100 programs; `default-vs-profile.tsv`)

| | Default | Profile |
|---|---|---|
| `eco.tag_word` / `untag` / `word_tag` | 171 / 104 / 56 | 0 |
| `eco.is_word` / `eco.constant.spare` | 740 / 162 | 0 |
| multi-result `func.func` | 47 (27 programs) | 0 |
| `eco.to_heap` / `from_heap` / `make.*` / aggregate-typed ops | 2 / 1 / 193 / 566 | 0 |
| `eco.list.*` templates / `eco.array.*` templates | 3,407 / 666 | 3,407 / 0 |
| `eco.span.*` (all) | 14,681 | 773 (`length` on Strings only) |
| `eco.string.{shape,utf8_enabled,width,rest_view,reverse,append,foldl,foldr,any,all,map,filter}` | 5,706 | 0 |
| `eco.project.closure` | 1,491 | 1,161 |
| attributes `eco.list_chunks` / `eco.gc_leaf` | 1,100 / 6 | 1,100 / 0 |
| kernel declarations | 2,119 | 2,706 |

Per-switch attribution is in `profile.md` §2.

## 5. Kernel symbols

G1: **86 symbols, each declared with exactly one signature** across all G1 programs (and across
G1, G2 and all workers together). Compared with the Nov-30 G1 list (75):

- **New (17):** `Debug_toString_typed_Int (i64, i64)`, `_Float (f64, i64)`, `_Char (i32, i64)`
  (`Debug.toString` of a raw primitive); `Debug_todo_Int (!eco.value) -> i64`, `Debug_todo_Float
  (!eco.value) -> f64`; and the JsArray kernels that used to be `eco.array.*` ops:
  `JsArray_length`, `JsArray_singleton`, `JsArray_push`, `_push_Int/Float/Char`, `JsArray_unsafeSet`,
  `_unsafeSet_Int/Float/Char`, `JsArray_slice_Int`, `JsArray_appendN_Int` (signatures below).
- **Gone (6):** `Debug_log`, `Utils_compare`, `Utils_lt`, `Utils_le`, `Utils_gt`, `Utils_ge`
  (no longer declared by any G1 program; the comparisons are emitted inline).
- `Utils_append` (128 programs) carries String `++`.

| Symbol | Declared signature | G1 programs |
|---|---|---|
| `Elm_Kernel_Char_toLocaleLower` | `(i32) -> i32` | 1 |
| `Elm_Kernel_Char_toLocaleUpper` | `(i32) -> i32` | 1 |
| `Elm_Kernel_Char_toLower` | `(i32) -> i32` | 2 |
| `Elm_Kernel_Char_toUpper` | `(i32) -> i32` | 6 |
| `Elm_Kernel_Debug_toString_typed` | `(!eco.value, i64) -> !eco.value` | 9 |
| `Elm_Kernel_Debug_toString_typed_Char` | `(i32, i64) -> !eco.value` | 2 |
| `Elm_Kernel_Debug_toString_typed_Float` | `(f64, i64) -> !eco.value` | 4 |
| `Elm_Kernel_Debug_toString_typed_Int` | `(i64, i64) -> !eco.value` | 5 |
| `Elm_Kernel_Debug_todo` | `(!eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_Debug_todo_Float` | `(!eco.value) -> f64` | 1 |
| `Elm_Kernel_Debug_todo_Int` | `(!eco.value) -> i64` | 1 |
| `Elm_Kernel_JsArray_appendN_Int` | `(i64, !eco.value, !eco.value) -> !eco.value` | 6 |
| `Elm_Kernel_JsArray_empty` | `() -> !eco.value` | 51 |
| `Elm_Kernel_JsArray_foldl` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 16 |
| `Elm_Kernel_JsArray_foldr` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 41 |
| `Elm_Kernel_JsArray_indexedMap_Int` | `(!eco.value, i64, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_JsArray_indexedMap_Int_Float` | `(!eco.value, i64, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_JsArray_indexedMap_Int_Int` | `(!eco.value, i64, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_JsArray_initializeFromList_Int` | `(i64, !eco.value) -> !eco.value` | 51 |
| `Elm_Kernel_JsArray_initializeFromList_Int_Char` | `(i64, !eco.value) -> !eco.value` | 13 |
| `Elm_Kernel_JsArray_initializeFromList_Int_Float` | `(i64, !eco.value) -> !eco.value` | 18 |
| `Elm_Kernel_JsArray_initializeFromList_Int_Int` | `(i64, !eco.value) -> !eco.value` | 15 |
| `Elm_Kernel_JsArray_initialize_Int` | `(i64, i64, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_JsArray_initialize_Int_Char` | `(i64, i64, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_JsArray_initialize_Int_Float` | `(i64, i64, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_JsArray_initialize_Int_Int` | `(i64, i64, !eco.value) -> !eco.value` | 7 |
| `Elm_Kernel_JsArray_length` | `(!eco.value) -> i64` | 51 |
| `Elm_Kernel_JsArray_map` | `(!eco.value, !eco.value) -> !eco.value` | 8 |
| `Elm_Kernel_JsArray_map_Char` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_JsArray_map_Float` | `(!eco.value, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_JsArray_map_Int` | `(!eco.value, !eco.value) -> !eco.value` | 5 |
| `Elm_Kernel_JsArray_push` | `(!eco.value, !eco.value) -> !eco.value` | 9 |
| `Elm_Kernel_JsArray_push_Char` | `(i32, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_JsArray_push_Float` | `(f64, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_JsArray_push_Int` | `(i64, !eco.value) -> !eco.value` | 4 |
| `Elm_Kernel_JsArray_singleton` | `(!eco.value) -> !eco.value` | 9 |
| `Elm_Kernel_JsArray_slice_Int` | `(i64, i64, !eco.value) -> !eco.value` | 6 |
| `Elm_Kernel_JsArray_unsafeGet_Int` | `(i64, !eco.value) -> !eco.value` | 19 |
| `Elm_Kernel_JsArray_unsafeSet` | `(i64, !eco.value, !eco.value) -> !eco.value` | 14 |
| `Elm_Kernel_JsArray_unsafeSet_Char` | `(i64, i32, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_JsArray_unsafeSet_Float` | `(i64, f64, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_JsArray_unsafeSet_Int` | `(i64, i64, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_List_fromArray` | `(!eco.value) -> !eco.value` | 7 |
| `Elm_Kernel_List_map2` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 24 |
| `Elm_Kernel_List_map2_Float` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_List_map2_Int` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 5 |
| `Elm_Kernel_List_map3` | `(!eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_List_map3_Float` | `(!eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_List_map3_Int` | `(!eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map4` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map4_Float` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map5` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map5_Float` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_sortBy` | `(!eco.value, !eco.value) -> !eco.value` | 27 |
| `Elm_Kernel_List_sortWith` | `(!eco.value, !eco.value) -> !eco.value` | 18 |
| `Elm_Kernel_List_toArray` | `(!eco.value) -> !eco.value` | 35 |
| `Elm_Kernel_String_all` | `(!eco.value, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_any` | `(!eco.value, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_append` | `(!eco.value, !eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_cons` | `(i32, !eco.value) -> !eco.value` | 30 |
| `Elm_Kernel_String_contains` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_String_endsWith` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_String_filter` | `(!eco.value, !eco.value) -> !eco.value` | 4 |
| `Elm_Kernel_String_foldl` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 5 |
| `Elm_Kernel_String_foldr` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 13 |
| `Elm_Kernel_String_fromList` | `(!eco.value) -> !eco.value` | 12 |
| `Elm_Kernel_String_indexes` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_String_join` | `(!eco.value, !eco.value) -> !eco.value` | 35 |
| `Elm_Kernel_String_lines` | `(!eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_String_map` | `(!eco.value, !eco.value) -> !eco.value` | 6 |
| `Elm_Kernel_String_reverse` | `(!eco.value) -> !eco.value` | 10 |
| `Elm_Kernel_String_slice` | `(i64, i64, !eco.value) -> !eco.value` | 23 |
| `Elm_Kernel_String_split` | `(!eco.value, !eco.value) -> !eco.value` | 7 |
| `Elm_Kernel_String_startsWith` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_String_toFloat` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_toInt` | `(!eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_String_toLower` | `(!eco.value) -> !eco.value` | 4 |
| `Elm_Kernel_String_toUpper` | `(!eco.value) -> !eco.value` | 4 |
| `Elm_Kernel_String_trim` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_trimLeft` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_trimRight` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_String_uncons` | `(!eco.value) -> !eco.value` | 17 |
| `Elm_Kernel_String_words` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_Utils_append` | `(!eco.value, !eco.value) -> !eco.value` | 128 |
| `Elm_Kernel_Utils_equal` | `(!eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_VirtualDom_text` | `(!eco.value) -> !eco.value` | 961 |

G2 adds no op beyond the G1 set (only new combinations of operand types for `eco.case`,
`eco.papExtend`, `scf.while` and friends; `G2-op-shapes.tsv`), the same function attributes, and
these 22 kernel symbols (78 programs; largest function 1,226 ops, deepest nesting 7):

| Symbol | Declared signature | G2 programs |
|---|---|---|
| `Elm_Kernel_JsArray_indexedMap_Int_Char` | `(!eco.value, i64, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map2_Char` | `(!eco.value, !eco.value, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_List_map4_Int` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_List_map5_Int` | `(!eco.value, !eco.value, !eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value` | 1 |
| `Elm_Kernel_Platform_batch` | `(!eco.value) -> !eco.value` | 78 |
| `Elm_Kernel_Platform_leaf` | `(!eco.value, !eco.value) -> !eco.value` | 20 |
| `Elm_Kernel_Platform_map` | `(!eco.value, !eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_Platform_registerFlagsType` | `(i64) -> !eco.value` | 78 |
| `Elm_Kernel_Platform_worker` | `(!eco.value) -> !eco.value` | 78 |
| `Elm_Kernel_Process_sleep` | `(f64) -> !eco.value` | 7 |
| `Elm_Kernel_Scheduler_andThen` | `(!eco.value, !eco.value) -> !eco.value` | 20 |
| `Elm_Kernel_Scheduler_fail` | `(!eco.value) -> !eco.value` | 3 |
| `Elm_Kernel_Scheduler_fail_Char` | `(i32) -> !eco.value` | 1 |
| `Elm_Kernel_Scheduler_fail_Float` | `(f64) -> !eco.value` | 1 |
| `Elm_Kernel_Scheduler_fail_Int` | `(i64) -> !eco.value` | 1 |
| `Elm_Kernel_Scheduler_kill` | `(!eco.value) -> !eco.value` | 2 |
| `Elm_Kernel_Scheduler_onError` | `(!eco.value, !eco.value) -> !eco.value` | 5 |
| `Elm_Kernel_Scheduler_spawn` | `(!eco.value) -> !eco.value` | 4 |
| `Elm_Kernel_Scheduler_succeed` | `(!eco.value) -> !eco.value` | 18 |
| `Elm_Kernel_Scheduler_succeed_Char` | `(i32) -> !eco.value` | 2 |
| `Elm_Kernel_Scheduler_succeed_Float` | `(f64) -> !eco.value` | 3 |
| `Elm_Kernel_Scheduler_succeed_Int` | `(i64) -> !eco.value` | 9 |
