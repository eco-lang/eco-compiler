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
  "hashIntrinsic": true, "hashedSpine": true,
  "list": { "chunks": true },
  "bytesFusion": { "enabled": true, "decode": false },
  "kernelGcLeaf": false,
  "arrayTemplates": true,
  "spanIntrinsics": false,
  "stringTemplates": true,
  "valueEqTypes": true,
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
| `hashIntrinsic`, `hashedSpine` | on | **on** since phase 5 (§4e; off before) | turning them off would remove `eco.hash*` and `eco.hashed.view/value` and the `$hashed` workers (eco/system `Hash` users only) |
| `bytesFusion.enabled` | on | **on** since phase 6 (§4h; off before) | turning it off would remove encoder fusion: nothing in core-only programs, the fused `Bytes.Encode.encode` sites of the bytes programs (§4h) |
| **`bytesFusion.decode`** (new, §4b) | on | **off** | decoder fusion: every `eco.span.{cursor,require,advance,extract,read,read_scalar}` and `eco.string.utf8_decode` a fused `Bytes.Decode.decode` emits; the decode stays an `Elm_Kernel_Bytes_decode` call |
| `kernelGcLeaf` | on | **off** | the `eco.gc_leaf` attribute (6 → 0) |
| `arrayTemplates` | on | **on** since phase 5 (§4e; off before) | turning it off would remove `eco.array.map/indexed_map/initialize/foldl/foldr` (140/22/72/166/266 → 0) |
| **`projectionLayouts`** (new, phase 3, §4c) | off | **on** | nothing: it adds `layout` (the slot kinds of the object read) to every `eco.project.record/custom/tuple2/tuple3`, which the per-layout classes are keyed by |
| **`spanIntrinsics`** (new, §4) | on | **off** | every `eco.span.*` op except String `eco.span.length`, and `eco.string.{shape,width,utf8_enabled,rest_view,reverse,append,foldl,foldr,any,all,map,filter}`; on the sample, flipping it back adds 2,013 span ops, 599 `eco.string.*` ops, `arith.maxsi/minsi/muli/trunci` and 431 `scf.if` |

Left on (each measured by flipping it on top of the profile):

| Switch | Turning it off would ... | Why it stays on |
|---|---|---|
| **`list.chunks`** | remove the `eco.list_chunks` attribute and every `eco.list.*` template op (`map/map2..5/foldl/foldr/filter/filter_map/indexed_map/any/all/length/reverse/concat/take/drop/sort_with/unwrap_yield`), and `eco.project.closure`; elm/core's `List` functions then compile from their Elm source | **eco semantics**: §2.1 |
| `stringLengthOp` | replace `eco.span.length` (String) by `Elm_Kernel_String_length` calls | **Still crashes when off** in the current compiler: 2 sample programs (`elm-conformance/SliceFormsTest`, `StringRopeSearchTest`) fail with "Kernel signature mismatch for Elm_Kernel_String_length: existing (eco.value -> i64) vs new (eco.value -> eco.value)" (a CGEN_038 bug). The op it leaves is one `eco.span.length {family = 1 (string), published}` : `(!eco.value) -> i64`, i.e. `String.length()` on the JVM (master ruling: leave on, report) |
| `valueEq` | replace `eco.value.eq` by `Utils_equal` calls | same runtime equality either way |
| `appendSplit` | replace `eco.list.append` by kernel calls, and String `++` (the plain `eco.string.append` under `spanIntrinsics: false` since phase 5, §4d) by `Utils_append` calls | trivial ops |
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
cursor or value-word op, and no kernel symbol beyond G1's. The JVM's lists are `Cons` cells and chunk views ending in `Empty`
(it ignores `eco.list_chunks` itself); on the JVM `list.chunks` also means chunk views (phase 6 plan 04, since S4):
the runtime's bulk producers (`ListOps` take/reverse/append/concat/sortWith, `Rt.listAppend`, the List,
String and JSON kernels that build big lists; `eco.runtime.ChunkBuilder`) make chunk views from 4 elements,
and the templates and the runtime's walkers walk their runs by index (JVM_LIST_001, JVM_LIST_003). A template that names its `callee` is expanded inline with a direct, typed
call of it and a typed `eco.runtime.ListBuilder` (phase 3, JVM_LIST_002); `sort_with`, and every template
without a usable callee, is one call of `eco.runtime.ListOps` (`filter_map` is always inline code). Both
paths reproduce the native expansion's callback order, short-circuits and sharing
(Passes/EcoSpanTemplate.cpp), including `sortWith`'s comparator calls (JVM_LIST_001).

## 3. What remains under the profile (961 G1 programs)

- **Value-word ops: none** (`tag_word`, `untag`, `word_tag`, `is_word`, `constant.spare`: 0, also
  in all 113 compiled workers; `hashed.view`/`hashed.value` were 0 too until phase 5 turned
  `hashIntrinsic`/`hashedSpine` on, §4e). `eco.constant.null_cons`
  remains (1,051); D4 models it as `NullCons.of(tag)`.
- **`$sret` / multi-result functions: none.** Multi-result *ops* remain and are structural:
  `scf.while` (1,850), `eco.case` (1,791 with more than one result) and `eco.papCreateGroup` (9).
- **SSA aggregates: none.** **Chunk-node ops: none**; the `eco.list.*` templates are present (§2.1).
- **Span ops: one** — `eco.span.length` on a String (717 in 71 programs), from `stringLengthOp`.
  Since the phase-6 flip (`bytesFusion.enabled` on, §4h) the bytes family's encoder side joins it: `eco.span.alloc`,
  `write`, `write_scalar`, `cursor`, `length` (bytes), `copy`, `finish`, `eco.string.utf8_width` /
  `utf8_encode` and `eco.bytes.encoder_width` / `encoder_write`, all lowered by eco-jvmc since phase 6
  (JVM_SPAN_001); the decoder side stays out (`bytesFusion.decode` off).
- **`eco.string.*`: only plain ops** — `eco.string.eq` (new: `==` on Strings, `(!eco.value,
  !eco.value) -> i1`), `cmp3`, `cmp_order`, `from_int`, `from_float`, and since phase 5 `append`
  (String `++`, §4d).
- **`eco.array.*` templates: none** before phase 5 (present since the §4e flip); `eco.list.*` templates as in §2.1, `eco.list.append` with its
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

## 4d. The compiler changes of phase 5: `stringTemplates`, String `++`, `valueEqTypes` (sub-plan 05, H12-H15)

`compiler/src/Compiler/Config.elm`, `GenerateMlir/Expr.elm`, `GenerateMlir/Intrinsics.elm`,
`GenerateMlir/Patterns.elm`. Native-neutral (H15, evidence below).

- **`stringTemplates`** (file key `stringTemplates`, `EcoConfig.stringTemplates : Maybe Bool`):
  whether String's `foldl/foldr/any/all/map/filter` and elm/parser's `isSubChar` are emitted as
  their template ops (`eco.string.*`, `eco.parser.is_sub_char`), which hold no span sequence. Unset
  (`Nothing`, the default) it follows `spanIntrinsics`, so a configuration that does not name it
  emits what it did before; `Config.stringTemplatesOn` is the effective value, read by
  `generateArrayTemplate`. `hash` token only when the effective value differs from
  `spanIntrinsics`: `stmpl=1` (on with spans off, the JVM's intended setting) or `stmpl=0`. With
  `spanIntrinsics: false, stringTemplates: true` a program has the template ops and still no
  `eco.span.*` op but the String `eco.span.length`. Off in the profile until the JVM lowering
  (plan 08) landed; **on since flip 2** (§4f).
- **String `++` (H13)**: `AppendString` is no longer in `spanIntrinsic`; it is admitted under
  `appendSplit` alone, and `Intrinsics.generateOperationOps` emits `StringSpan.append` (the span
  sequence) while `spanIntrinsics` is on and the single op `eco.string.append` (`(!eco.value,
  !eco.value) -> !eco.value`, `Rt.stringAppend` on the JVM) while it is off. No new switch and no
  token: under the profile every `++` known to be on Strings that was an
  `Elm_Kernel_Utils_append` call is now `eco.string.append`.
- **`valueEqTypes`** (file key `valueEqTypes`, default `false`, token `veqty=1` only when on; off
  in the profile until flip 3, **on since**, §4g): every `eco.value.eq` gets `type_id = <id> : i64`, the type-table id
  (`Ctx.getOrCreateTypeIdForMonoType`, the ids `eco.dbg`'s `arg_type_ids` use, so the type is in the
  module's `eco.type_table`) of the Mono type both operands have: `Intrinsics.withValueEqType`,
  called from `Expr.generateIntrinsic` for `ValueEq` (`==`/`/=`, with the first argument's type) and
  from `Patterns.generateMonoTest` for a String-literal pattern test (String). It is a discardable
  attribute today (no ODS declaration): `ecoc --emit=mlir` prints and verifies it (`eco.value.eq %4,
  %4 {type_id = 1 : i64} : !eco.value`), the native lowering ignores it, and eco-jvmc lowers it
  (H14 stage 2, `runtime/src/codegen/jvm/EcoToJvmEquality.h`: `Rt.stringEq` for a String, a generated
  `<pkg>Eq.eq$<id>` for a specialisable type, else `Rt.valueEq`; a module without `type_id` lowers
  byte for byte as before). The type is the post-representation-pass Mono type; under the profile no
  representation pass runs, so it is the declared type.

Tests: `compiler/tests/Compiler/ConfigCompilerSwitchesTest.elm` (defaults, file keys, tokens, the
profile leaves both switches off) and `compiler/tests/Compiler/GenerateMlir/StringSwitchesTest.elm`
(`++` with spans on/off, `String.foldl` under the four combinations, `type_id` on and off for `==`
and for a String pattern).

**Native neutrality (H15):** the Stage-1 compiler built before the edit (md5 `2b97974e…`) and after
it (`ba7354ce…`), each run on the same inputs under the default configuration (2026-12-13):
- the compiler itself (the J1a recipe of `jvm-bootstrap.sh`, without `--config`, the pre-edit
  sources as input): `eco-compiler.mlir` byte-identical (15,437,929 bytes, md5 `69f0f6f6…`);
- 267 E2E programs (the 30-program sample plus every candidate whose name mentions String, Parser,
  Span, Append, Eq, Array or Template), fresh build dirs and ECO_HOMEs: all 267 bytecode files
  byte-identical;
- the settings hash string recorded in the build's `d.dat` is the same before and after.

**Effect under the profile:** of the same 267 programs, 59 differ, each exactly by its
`Elm_Kernel_Utils_append` calls becoming `eco.string.append` and the kernel's declaration going
(no other op count changes); no program keeps a `Utils_append`. JVM E2E on 148 String/append tests
(those 59 and every String/Parser test of the sample): 148 pass, 0 regressions against the last
full-tier report. The compiler itself under the profile (J1a recipe, pre-edit sources) against
bootstrap M1: 4,330 `Utils_append` calls → 4,329 `eco.string.append` and 1 call left (in the
polymorphic forwarder `Basics_append_$_80`), no other op count changes; eco-jvmc lowers it (6 s),
and that jar, as the JVM-hosted compiler, matches the JS-hosted one byte for byte on the bootstrap
smoke list (76 same, 0 different; `default` and the profile).

## 4e. Profile flip 1 (phase 5, H16): `hashIntrinsic`, `hashedSpine`, `arrayTemplates` on

2026-12-13, one step, after the JVM lowering of `eco.hash*`/`eco.hashed.*` (plan 06) and of the
`eco.array.*` callback ops (plan 07) passed their fixtures: the three keys are `true` in
`test/jvm/eco-jvm-profile.json`, `Config.jvmProfile` forces them `True` (a jar build always gets
them; an `eco-config.json` that sets one `false` gets the usual warning), the copy in
`ConfigJvmProfileTest` follows, JVM_PROFILE_001 is updated, and `jvm_corpus.py` drops
`eco.hashed.view/value` from `VALUE_WORD_OPS`, puts the kept ops (`jvm:eco.hash`,
`jvm:eco.hashed.view`, `jvm:eco.array.foldl/map`) in the sample target and adds `hashIntrinsic`
and `arrayTemplates` to `PROFILE_FLIP`. The settings hash under the profile gains `arrtmpl=1` and
`hash=1` and loses `hsp=0`, so no JVM artifact of the old profile is reused. To restore the old
profile, set the three keys back to `false` in those places (the pre-flip copies are in
`/tmp/jvm5/p05/flip1/pre/`). Validation (eco-jvmc md5 `feedd6a6…`, runtime jar `d92bdd11…`):
Config/profile elm tests 94/94; JVM E2E tier (`--strings-check=log --java-opt
-Deco.arrays.check=true`, the corpus recompiled under the new profile) 1,911 pass / 2 fail / 6 skip,
the 2 being the timing-sensitive `eco-system/LiveHttpUpgradeGoneTest` and `WebSocketHeartbeatTest`
under a load average of ~40, both passing when rerun alone; BOXES 33/33 within limit and the
box counts identical to the last full-tier report; strings check 0 records of missed producers;
stress 115/115; MLIR fixtures 243/243; jar-output 9/9; kernel ABI G1 77/77. The compiler's kernel
census (`research2/compiler-kernels-jvm-profile.tsv`, regenerated from the new M1) drops from 134
to 127 symbols (`FNV_hash`, `FNV_value`, `JsArray_foldr/map/indexedMap_Int/initialize_Int/
initialize_Int_Int` no longer called), 127/127 resolve. Bootstrap (`jvm-bootstrap`, which rebuilt
eco-jvmc to `07eda230…`; jar `dc235dd0…`): M1 == M2 (14,612,725 bytes), jar1 == jar2 == jar3
(33,401,542 bytes); J1a 12:27 (9.0 GiB peak), J2 1:25 (11.8 GiB), J2j 1:24 (7.7 GiB).

## 4f. Profile flip 2 (phase 5, H16): `stringTemplates` on

2026-12-13, one step, after eco-jvmc lowered the String/Parser template ops (`eco.string.foldl/
foldr/any/all/map/filter`, `eco.parser.is_sub_char`, helper `eco.runtime.StringLoops`): the key
`"stringTemplates": true` is in `test/jvm/eco-jvm-profile.json` and the `ConfigJvmProfileTest`
copy, `Config.jvmProfile` forces it (`ProfileSetting "stringTemplates" True stringTemplatesOn`),
the pin test in `ConfigCompilerSwitchesTest` now expects it on (and `stmpl=1` in the hash),
JVM_PROFILE_001 is updated and `jvm_corpus.py` `PROFILE_FLIP` gains `stringTemplates: false`.
`spanIntrinsics` stays off, so the hash under the profile gains `stmpl=1`. Restore: remove the key
and the `ProfileSetting` (pre-flip copies in `/tmp/jvm5/p05/flip2/pre/`). Validation (eco-jvmc `07eda230…`, runtime jar snapshot `44316acb…` with
`eco.runtime.StringLoops`, private runner build dir): Config/profile elm tests 93/93; JVM E2E tier
(`--strings-check` in throw mode, `-Deco.arrays.check=true`, corpus recompiled under the new
profile; 221 programs carry template ops) 1,913 pass / 0 fail / 6 skip, 0 string records, BOXES
33/33 with counts identical to flip 1; stress 115/115 (0 string records); MLIR fixtures 243/243;
jar-output 9/9; kernel ABI G1 77/77. The compiler under the profile (J1a recipe) has 26 template
ops and its kernel census drops from 127 to 122 symbols (`String_all/filter/foldl/foldr/map` no
longer called; `research2/compiler-kernels-jvm-profile.tsv` regenerated), 122/122 resolve, and
eco-jvmc lowers it.

## 4g. Profile flip 3 (phase 5, H16): `valueEqTypes` on

2026-12-13, one step, after eco-jvmc learned to lower a typed `eco.value.eq` into a call of a
generated per-type method `eco/program/Eq.eq$<id>` (plan 09 stage 2): `"valueEqTypes": true` in
`test/jvm/eco-jvm-profile.json` and the `ConfigJvmProfileTest` copy, `ProfileSetting "valueEqTypes"
True` in `Config.jvmProfile`, the pin test in `ConfigCompilerSwitchesTest` expects it on (and
`veqty=1`), JVM_PROFILE_001 is updated and `jvm_corpus.py` `PROFILE_FLIP` gains `valueEqTypes:
false`. The hash under the profile gains `veqty=1`. Restore: remove the key and the
`ProfileSetting` (pre-flip copies in `/tmp/jvm5/p05/flip3/pre/`). Validation (eco-jvmc `438dc1a6…`, runtime jar
snapshot `dd3637d5…`, private runner build dir, every run under the heavy lock): Config/profile elm
tests 94/94; JVM E2E tier (`--strings-check`, `-Deco.arrays.check=true`, corpus recompiled under
the new profile; 384 programs carry 2,049 typed `eco.value.eq`, none untyped) 1,913 pass / 0 fail /
6 skip, 0 string records, BOXES 33/33 with counts identical to flip 2, 0 regressions against
flip 2; stress 115/115; MLIR fixtures 243/243; jar-output 9/9; kernel ABI G1 77/77. The compiler
under the profile (J1a recipe) has 1,282 typed `eco.value.eq` and no untyped one; its kernel census
is unchanged (122, all resolve) and eco-jvmc lowers it (jar 33,826,590 bytes).

## 4h. Phase 6 flip: `bytesFusion.enabled` on (K1)

2026-12-14 (plans/jvm-phase6-01-bytes-fusion.md). eco-jvmc lowers every op the encoder emitter
(`BytesFusion/Emit.elm`) produces (`EcoToJvmSpan.cpp`, JVM_SPAN_001: an `int` cursor, a cursor-class
pre-pass, a hidden `byte[]` per class, `eco.kernel.elm.bytes.SpanBytes` helpers), and `profileHintFor`
no longer names `bytesFusion.enabled` (the decoder ops name `bytesFusion.decode`). So turning
`bytesFusion.enabled` on is a profile change only: no compiler code changes, so native output cannot
change, and `bf=1` is already a settings-hash token, so JVM artifacts get new cache keys and native ones
do not. The flip (2026-12-14, one step, approved by the user): `"enabled": true` in
`test/jvm/eco-jvm-profile.json` and in the `ConfigJvmProfileTest` copy, `ProfileSetting
"bytesFusion.enabled" True` in `Config.jvmProfile`; JVM_PROFILE_001 updated. `bytesFusion.decode` stays
off (unfused decoding is already 0.4-0.6x native). The benchmark program fuses the same six encoders as
natively (`BytesFrame_encodeFrame`, `encodeFramePrefixed`, `Utf8Bytes_bench`, `Adler32_bench`,
`Base64_ascii`, `StringSearch_decodeAscii`), and the compiler itself 8. Validation:
plans/jvm-phase6-01-bytes-fusion.md, As built.

As at the phase-5 flips, `jvm_corpus.py` `PROFILE_FLIP` gains the flipped key
(`bytesFusion: {enabled: false}`, config `v-p-bytesFusion`; added at the phase-6 close-out, plan 05),
so the one-switch variant census measures what turning encoder fusion back off would remove.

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
