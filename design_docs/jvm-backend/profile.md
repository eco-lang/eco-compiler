# JVM compiler-config profile

Sub-plan: `plans/jvm-backend-02-profile-and-corpus.md` (master decision D3). The profile is
`test/jvm/eco-jvm-profile.json`; the corpus, manifest and census are produced by
`test/scripts/jvm-compile-corpus.sh` (with `test/jvm/jvm_corpus.py`). Numbers are from the run of
2026-12-12 with the compiler (`guida`) and `ecoc` **rebuilt from the current sources**, including the
`spanIntrinsics` switch added for this profile (§4). The census itself is `census.md`.

## 1. How the compiler takes its configuration

Three layers, each overriding the one before (`compiler/src/Builder/Eco/Config.elm`, `load`):

1. **A JSON file**: `eco-config.json` beside the project's `elm.json`, or the file named by
   `eco make --config=<path>`. Every setting can be set here (decoder: `Compiler.Config.decoder`).
   A missing key keeps `Compiler.Config.default`; **an unknown key is silently ignored**; an
   explicit `--config` file that does not exist is an error. Values go through `Config.clamp`.
2. **The environment**: only the commonly used settings (`ECO_OPT_LEVEL`, `ECO_SPLIT_CODEGEN`,
   `ECO_PARALLEL_OPT`, `ECO_MONO_ENGINE`, `ECO_MONO_LSS`, `ECO_INLINE_THRESHOLD`, `ECO_BORROW`, ...)
   and the `ECO_REPORT_*` / `ECO_VALIDATE_*` diagnostics. The codegen and representation switches
   are file-only; their old variables (`ECO_TAGGED_UNIONS`, `ECO_SRET_RESULTS`, ...) are `retired`
   and only print a warning.
3. **The `eco make` command line**, for those same common settings.

Every artifact-affecting setting puts a token in `Config.hash`, so artifacts built under the profile
are never reused under another configuration (package artifacts are configuration-independent:
compiling under the profile wrote nothing to `$ECO_HOME/0.2.0/packages`).

**The JVM path passes `--config=<repo>/test/jvm/eco-jvm-profile.json` and removes every `ECO_*`
variable except `ECO_HOME` from the environment** (`jvm-compile-corpus.sh` does this). The JVM E2E
runner (sub-plan 07) and `--output=x.jar` (sub-plan 08) should do the same.

## 2. The profile

```json
{
  "repr": { "eraseWrappers": false, "eraseUnboxed": false, "nullableMaybe": false,
            "nullableUser": false, "taggedUnions": false, "sretCtors": false },
  "aggPromote": false,
  "sretResults": false, "sretFresh": false, "sretTailFuncs": false, "psplitParams": false,
  "hashIntrinsic": false, "hashedSpine": false,
  "list": { "chunks": true },
  "bytesFusion": { "enabled": false, "decode": false },
  "kernelGcLeaf": false,
  "arrayTemplates": false,
  "spanIntrinsics": false,
  "projectionLayouts": true
}
```

`list.chunks` is **on** (2026-12-12, master ruling on the ListMapTemplate* tests): see §2.1.
`projectionLayouts` is **on** (phase 3, F6): it adds an attribute and removes nothing (§4c).

Effect of each switch, measured two ways: the 1,100 candidate programs that compile, under the
default config and under the profile (`census/default-vs-profile.tsv`), and a 30-program sample
compiled once per one-switch variant (`census/sample-variant-deltas.tsv`; `v-d-X` = default with X
flipped, `v-p-X` = profile with X flipped). Corpus counts are default → profile.

| Switch (file key) | Default | Profile | What turning it off removes (measured) |
|---|---|---|---|
| `repr.taggedUnions` | on | **off** | `eco.tag_word` 171, `eco.untag` 104, `eco.word_tag` 56 → 0 |
| `repr.nullableMaybe` | on | **off** | `eco.is_word` 740, `eco.constant.spare` 162 → 0; `Just x` becomes a real constructor |
| `repr.nullableUser` | on | **off** | nothing measurable alone (inert while `nullableMaybe` is off) |
| `repr.eraseWrappers`, `repr.eraseUnboxed` | on | **off** | no op; one-field wrappers become real constructors, so the printer and kernels see the declared type |
| `sretResults` | on | **off** | every multi-result `func.func` (47 in 27 programs → 0), `eco.to_heap` 2, `eco.from_heap` 1 → 0 |
| `repr.sretCtors`, `sretFresh`, `sretTailFuncs`, `psplitParams` | on | **off** | their share of the `$sret`/split workers (inert or nearly so once `sretResults` is off) |
| `aggPromote` | on | **off** | every `eco.make.tuple2/tuple3/custom` (142/18/33 → 0) and every SSA aggregate type (566 → 0). On the JVM an aggregate is the heap object (D4), so it buys nothing (master ruling: off) |
| `hashIntrinsic`, `hashedSpine` | on | **off** | nothing in core-only programs (no `Hash` use); off for safety |
| `bytesFusion.enabled` | on | **off** | encoder fusion: nothing in core-only programs |
| **`bytesFusion.decode`** (new, §4b) | on | **off** | decoder fusion: every `eco.span.{cursor,require,advance,extract,read,read_scalar}` and `eco.string.utf8_decode` a fused `Bytes.Decode.decode` emits; the decode stays an `Elm_Kernel_Bytes_decode` call |
| `kernelGcLeaf` | on | **off** | the `eco.gc_leaf` attribute (6 → 0) |
| `arrayTemplates` | on | **off** | `eco.array.map/indexed_map/initialize/foldl/foldr` (140/22/72/166/266 → 0) |
| **`projectionLayouts`** (new, phase 3, §4c) | off | **on** | nothing: it adds `layout` (the slot kinds of the object read) to every `eco.project.record/custom/tuple2/tuple3`, which the per-layout classes are keyed by |
| **`spanIntrinsics`** (new, §4) | on | **off** | every `eco.span.*` op except String `eco.span.length`, and `eco.string.{shape,width,utf8_enabled,rest_view,reverse,append,foldl,foldr,any,all,map,filter}`; on the sample, flipping it back adds 2,013 span ops, 599 `eco.string.*` ops, `arith.maxsi/minsi/muli/trunci` and 431 `scf.if` |

Left on (each measured by flipping it on top of the profile):

| Switch | Turning it off would ... | Why it stays on |
|---|---|---|
| **`list.chunks`** | remove the `eco.list_chunks` attribute and every `eco.list.*` template op (`map/map2..5/foldl/foldr/filter/filter_map/indexed_map/any/all/length/reverse/concat/take/drop/sort_with/unwrap_yield`), and `eco.project.closure`; elm/core's `List` functions then compile from their Elm source | **eco semantics**: §2.1 |
| `stringLengthOp` | replace `eco.span.length` (String) by `Elm_Kernel_String_length` calls | **Still crashes when off** in the current compiler: 2 sample programs (`elm-conformance/SliceFormsTest`, `StringRopeSearchTest`) fail with "Kernel signature mismatch for Elm_Kernel_String_length: existing (eco.value -> i64) vs new (eco.value -> eco.value)" (a CGEN_038 bug). The op it leaves is one `eco.span.length {family = 1 (string), published}` : `(!eco.value) -> i64`, i.e. `String.length()` on the JVM (master ruling: leave on, report) |
| `valueEq` | replace `eco.value.eq` by `Utils_equal` calls | same runtime equality either way |
| `appendSplit` | replace `eco.list.append` by kernel calls (String `++` is already a `Utils_append` call under `spanIntrinsics: false`) | trivial op |
| `stringOrderIntrinsic` | remove `eco.string.cmp3` | trivial op |
| `list.consIntrinsic` | replace `eco.construct.list` by `List_cons` calls | needed anyway |
| `ctorInline` | replace `eco.construct.custom` by calls to constructor functions | no op removed |
| `cafMemo.enabled` | remove `eco.global` and `eco.caf_memo` | D7 wants memo slots |
| `constThunks` (2) | no op removed | |
| `callPurityAttrs` | remove the `eco.cse_safe` attribute | ignorable attribute |
| `repr.knownCtorCase` | no change measured | harmless inliner fold |

Inlining, monomorphization (solver + LSS) and eta expansion stay at their defaults.

### 2.1 Why the JVM profile keeps `list.chunks` on

`List.map` calls its callback first element first in eco (SPAN_014, SPAN_015; plans/eco-span-05-list.md
D1), the reverse of elm/core's `foldr`-based definition, and Debug.log makes the order visible (the
ListMapTemplate* E2E tests pin it). The compiler gives that order only through the `eco.list.*`
templates, and it emits them only with `list.chunks` on (`Compiler.MonoOpt.ListTemplate.derive`; there
is no other switch: the old `list.mapTemplate` key is gone). Measured on 196 list-heavy G1 programs,
turning it on adds exactly the template ops above, `eco.list.unwrap_yield`, `eco.project.closure` (a
closure's capture, read before a template that calls its `callee` directly) and the `eco.list_chunks`
attribute on `@main`; no chunk-node op (`eco.list.node_kind/cons_head/cons_tail/chunk/make_chunk`), span
cursor or value-word op, and no kernel symbol beyond G1's. The JVM keeps lists as plain `Cons`/`Empty`
and ignores `eco.list_chunks`. A template that names its `callee` is expanded inline with a direct, typed
call of it and a typed `eco.runtime.ListBuilder` (phase 3, JVM_LIST_002); `sort_with`, and every template
without a usable callee, is one call of `eco.runtime.ListOps` (`filter_map` is always inline code). Both
paths reproduce the native expansion's callback order, short-circuits and sharing
(Passes/EcoSpanTemplate.cpp), including `sortWith`'s comparator calls (JVM_LIST_001).

## 3. What remains under the profile (961 G1 programs)

- **Value-word ops: none** (`tag_word`, `untag`, `word_tag`, `is_word`, `constant.spare`,
  `hashed.view`, `hashed.value`: 0, also in all 113 compiled workers). `eco.constant.null_cons`
  remains (1,051); D4 models it as `NullCons.of(tag)`.
- **`$sret` / multi-result functions: none.** Multi-result *ops* remain and are structural:
  `scf.while` (1,850), `eco.case` (1,791 with more than one result) and `eco.papCreateGroup` (9).
- **SSA aggregates: none.** **Chunk-node ops: none**; the `eco.list.*` templates are present (§2.1).
- **Span ops: one** — `eco.span.length` on a String (717 in 71 programs), from `stringLengthOp`.
- **`eco.string.*`: only plain ops** — `eco.string.eq` (new: `==` on Strings, `(!eco.value,
  !eco.value) -> i1`), `cmp3`, `cmp_order`, `from_int`, `from_float`.
- **`eco.array.*` templates: none**; `eco.list.*` templates as in §2.1, `eco.list.append` with its
  `kind` attribute.

## 4. The compiler change: `spanIntrinsics`

Authorised by the master (2026-12-12). Two files, native-neutral:

- `compiler/src/Compiler/Config.elm`: field `spanIntrinsics : Bool` in `EcoConfig` (after
  `arrayTemplates`), documented in the `EcoConfig` doc comment; `default` `True`; decoded from the
  file key `spanIntrinsics`; `hash` token `span=0` **only when off**, so the default's hash, and so
  every existing cache key, is unchanged (the pattern `hashedSpine` uses). No environment variable
  or flag (new codegen switches are file-only; `Builder/Eco/Config.elm` needs no change).
- `compiler/src/Compiler/GenerateMlir/Expr.elm`: `gateIntrinsic` returns `Nothing` (an ordinary
  kernel call) for every operation `spanIntrinsic` names while the switch is off; `spanIntrinsic`
  lists `ArrayGet/Set/Length/Singleton/Push/Slice/AppendN`, `StringSlice`, `StringReverse`,
  `StringAffix`, `StringCase`, `StringToInt`, `StringCons`, `AppendString` and the five `Parser*`
  span intrinsics. `generateArrayTemplate` emits String's `foldl/foldr/any/all/map/filter` and
  elm/parser's `isSubChar` template ops only while the switch is on. `StringLength` stays under
  `stringLengthOp`; `CharCase`, `CompositeCompare` and `StringEq` emit no span op and are untouched.

**Native neutrality:** 20 tests (16 from `test/elm` using String/Array intrinsics, 4 from
`test/elm-core`; 17 of the 20 contain `eco.span.*` ops) compiled under the default config with the
compiler built before the edit (`/tmp/jvm/02/guida-base.js`) and after it: **all 20 bytecode files
byte-identical**.

## 4b. The compiler change: `bytesFusion.decode` (phase 2, sub-plan 01, E2)

`bytesFusion.enabled` gates only encoder fusion; decoder fusion was attempted whatever the
configuration said, so every program that decodes `elm/bytes` (and the compiler itself,
`Codec_Utf8_decode`, `Terminal_Main`) contained `eco.span.*` and `eco.string.utf8_decode` under the
profile. Native-neutral, as `spanIntrinsics`:

- `compiler/src/Compiler/Config.elm`: field `decode : Bool` in `BytesFusionConfig`, file key
  `bytesFusion.decode`, `default` `True`, `hash` token `bfd=0` **only when off**.
- `compiler/src/Compiler/GenerateMlir/Expr.elm`: `tryInlinedDecodeFusion` (the `MonoLet` entry) returns
  `Nothing` and `resolveDecoderNode` (the saturated `Bytes.decode` calls, through
  `generateSaturatedCallPlain` and the kernel-call case) reifies nothing while the switch is off, so
  the existing unfused paths (`Elm_Kernel_Bytes_decode`) are taken.

**Native neutrality:** 28 tests (14 `elm-bytes`, 6 `eco-elm-bytes`, 3 `elm-json`, 3 `elm-parser`, 2
`eco-system`; 24 of them contain span ops) compiled under the default config with the compiler built
before the edit and after it: **all 28 bytecode files byte-identical** (2026-12-12).

**Effect under the profile:** all 204 tests of `elm-bytes`, `eco-elm-bytes`, `elm-json`,
`eco-elm-json` and `elm-parser` compile with no `eco.span.*` op except `eco.span.length` and no
`eco.string.utf8_*` or `eco.bytes.*` op; so does the compiler itself (sub-plan 01, item 5). No other
unconditional span-emitting intrinsic was found: the only span emitters are `ArraySpan`, `StringSpan`,
`ParserSpan` (all under `spanIntrinsics`, `StringLength` under `stringLengthOp`) and
`BytesFusion.Emit` (under `bytesFusion.enabled` / `bytesFusion.decode`). `eco.int.bitmap_index`
(eco/system's `Bitmap.index`, ungated) is plain value arithmetic and is lowered instead.

## 4c. The compiler change: `projectionLayouts` (phase 3, sub-plan 01, F6)

A construct op carries the layout of the object it builds in its operand types (and `slot_kinds`,
`unboxed_bitmap`); a projection carries only its index and result type, so the JVM backend could
not tell which per-layout class (F5) an `eco.project.*` reads. The compiler knows the layout at
every projection site, so it writes it down, behind a switch that is the opposite polarity of
`spanIntrinsics`: off by default, on in the profile (`list.chunks` is the other forced `true`).

- `runtime/src/codegen/Ops.td`: `OptionalAttr<DenseI8ArrayAttr>:$layout` on `eco.project.record`,
  `.custom`, `.tuple2`, `.tuple3` (the formats gain `prop-dict`; absent, nothing prints, so every
  existing text fixture and dump is unchanged). Printed `<layout = [1, 0]>`; written by hand
  `<{layout = array<i8: 1, 0>}>`. No constructor tag: classes are keyed by kinds alone (F5).
- `runtime/src/codegen/EcoOps.cpp` `verifyProjectionLayout`: entry count (record 1..2047, custom
  1..2040, tuple exactly 2/3), kinds 0..3, index within the layout, the kind at the index equal to
  the result type's (an `i1` result is rejected: Bool is boxed), and equality with the defining
  construct's kinds when the operand is one. Fixtures `test/codegen/project_layout_*.mlir` (one
  executable, seven `*_rejected`).
- `compiler/src/Compiler/Config.elm`: `projectionLayouts : Bool`, file key `projectionLayouts`,
  `default` `False`, `hash` token `playout=1` **only when on**; `jvmProfile` forces it `True`.
- `compiler/src/Compiler/GenerateMlir/Ops.elm`: every projection builder takes the layout
  (`ecoProjectRecord/Custom/Tuple2/Tuple3` and their `Agg` forms) and writes it only under the
  switch (`withLayout`); `projectionLayout` computes a site's layout only under the switch, so the
  default path does no extra work and cannot crash; `layoutAttrs` for `CompareSpan.project`. Call
  sites: `Patterns.elm` (tuple element: the tuple type; constructor field and wrapper unbox: the
  registered shape that gives the field; record field: `computeRecordLayout`), `Expr.elm` (record
  access and update, the `Bytes.Decode` decoder field, split and sret slots), `TailRec.elm`,
  `Functions.elm` (split and sret slots), `CompareSpan.elm` (tuple comparison).
- The elm-mlir bytecode writer keeps the attribute (only `_operand_types` is dropped); `eco-jvmc`
  accepts it and, for now, ignores it, as the native lowering does.

**Native neutrality:** 40 E2E programs (the 30-program sample plus 10 record/tuple/custom-heavy
ones) compiled under the default config by the compiler before the edit
(`/tmp/jvm3/p01/guida.pre.js`) and after it: **all 40 bytecode files byte-identical and the same
settings hash string**. Under the old profile file the two compilers also agree byte for byte.
Under the new profile versus the old one with the old compiler, the only text difference is the
attribute: 21 programs differ, each only by `<layout = [...]>` on its projections (1,361
projections: 152 record, 1,067 custom, 140 tuple2, 2 tuple3), and the 19 others (no projection)
are identical; the hash string gains exactly `|playout=1`.

**Completeness:** `test/scripts/jvm-check-projection-layouts.sh <corpus dir or .mlir>...` dumps
each program with `ecoc --emit=mlir` (verifying it) and fails on any projection of the four kinds
without `layout`. Results (2026-12-12): the regenerated corpus (`corpus/jvm`, 1,859 programs:
e2e and stress tiers plus 28 stale out-of-tier files recompiled) has 121,214 projections, all
with `layout` (record 28,272, custom 65,719, tuple2 19,271, tuple3 7,952); the compiler's own MLIR
(bootstrap `stage1`, M1) has 168,222, all with `layout` (record 40,220, custom 89,514, tuple2
31,401, tuple3 7,087). No corpus program fails the verifier. Gates with the attribute present and
ignored by the lowering: E2E 1,913 pass / 6 skip, stress 115, fixtures 243 (235 + 8 new),
`jvm-lowering-test` 15, `run-jar-output-tests` 9, `elm-tests` 918 + 22,566.

## 5. Shapes the lowering relies on

- **`@main`**: always `func.func private @main() -> !eco.value attributes {eco.flags_type = N :
  i64}` (961/961). Body for `Html.text` programs: `%0 = eco.call @<Module>_main_$_0() :
  () -> !eco.value; eco.return %0`. `eco.flags_type` is 4294967295 (no flags) for `Html.text`
  programs; workers carry the flags' type id and call `@__eco_register_ports()` first. The
  Nov-30 `eco.flags_schema` is gone, and workers no longer use any Json kernel (the flags are
  registered with `Elm_Kernel_Platform_registerFlagsType`).
- **CAFs**: `"eco.global"() {sym_name = "__eco_caf$<F>"}` at module level, followed by
  `func.func private @<F>() -> !eco.value attributes {eco.caf_memo}`; callers `eco.call @<F>()`.
  238 in 127 G1 programs; all return `!eco.value`; no `eco.load_global`/`store_global`.
- **`eco.dbg`**: two operands, label then value; **the value is now passed unboxed** when it is an
  Int, Float or Char: `(!eco.value, !eco.value)` 1,953, `(!eco.value, i64)` 963, `(!eco.value,
  f64)` 103, `(!eco.value, i32)` 25. `arg_type_ids = array<i64: L, V>` holds **plain type ids**
  (no kind bits): the native lowering ORs the slot kind into bits 31:30 itself, from the operand's
  SSA type (`EcoToLLVMErrorDebug.cpp:124`).
- **`eco.type_table`**: one per module, six attributes `types, fields, ctors, func_args, strings,
  type_meta`; `type_meta` has one `[name_index, builtin, flags, item...]` entry per type
  (`TypeTable.elm:31`, `Ops.td:544`). Example in `census.md` §3.
