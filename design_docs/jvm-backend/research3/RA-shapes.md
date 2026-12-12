# RA-shapes: facts for per-layout heap classes on the JVM

Status: research, 2026-12-12. Read-only on the repository; scratch under `/tmp/jvm3/ra/`.
Question: the JVM backend stores every heap field boxed in generic classes (`Record(Object[])`,
`Custom(int, Object[])`, `Tuple2/3(Object...)`, `Cons(Object, Object)`, `Closure(MethodHandle, int,
Object[])`; master plan D4, JVM_REP_001/JVM_REP_004). The next phase generates specific classes with
unboxed `long`/`double`/`int` fields. This report gives the facts to design that.

Files beside this one:

| File | What |
|---|---|
| `RA-shapes-layouts-compiler.tsv`, `RA-shapes-layouts-corpus.tsv` | every distinct layout signature per family, with construct sites and programs |
| `RA-shapes-programs-corpus.tsv` | per program: distinct layouts, closure targets, classes per scheme, primitive store/project sites |
| `RA-shapes-java-inventory.tsv` | per Java file and pattern: count (section 3) |
| `RA-shapes-java-files.tsv`, `RA-shapes-java-top30.tsv` | per file totals by pattern group; the top 30 classified |
| `RA-method/` | scripts (`shape_stats.py`, `box_users.py`, `java_inventory.py`, `jfr_alloc.py`, `JfrWrap.java`, `run-stats.sh`, `run-compiler-profile.sh`, `run-bench.sh`), benchmark sources (`bench/`), raw results (`results/`) |

Slot-kind letters below use JVM descriptor letters: **L** boxed (native kind 0), **J** Int (1),
**D** Float (2), **I** Char (3). A layout signature is the slot kinds in slot order, e.g. a record
`{x : Int, name : String, ok : Bool}` is `JLL`.

---

## 0. The answer in short

- **A projection site does not carry its object's layout today.** `eco.project.record` and
  `eco.project.custom` carry `field_index` and the result type only; `eco.project.tuple2/3` carry
  `field` and the result type. The result type gives the kind of the projected slot and nothing
  about the others. `eco.project.list_head` is the exception: a Cons has one kinded slot, so the
  result type *is* the layout; `list_tail` needs no layout at all.
- **The compiler knows the full layout at every projection site.** Every emitter has the container's
  mono type in hand (`Mono.getMonoPathType subPath`, `Mono.typeOf record`, the split spec) and
  computes the layout from it already (`computeRecordLayout`, `lookupCtorFieldInfo` ->
  `computeCtorLayout`, `computeTupleLayout`). Attaching it is one attribute per op and about 40
  emission call sites in 6 modules, gated by one profile switch.
- From today's MLIR alone, the full layout is recoverable (local construct, a parameter's or a
  callee result's `eco.logical_*_types`) at 39% of record, 9% of custom, 52% of tuple2 and 35% of
  tuple3 projection sites in the compiler (81%, 16%, 64%, 63% in the corpus). Not enough: an
  attribute is needed.
- Distinct layouts are few: the compiler has 75 record and 46 constructor layouts (by kinds), 5
  tuple2, 8 tuple3, 3 cons head kinds; 83% of record and 85% of constructor layouts contain an
  unboxed slot. A "one class per distinct layout" scheme generates 137 classes for the compiler
  jar, at most 37 for any test (median 3).
- Allocation (JVM-hosted compiler, largest E2E test): shape objects and `Long` are 23.6% of bytes,
  their `Object[]` field arrays an estimated 9-13% more; the biggest single item is not shapes but
  `Closure.apply*` argument/slot arrays (27.5%).
- **Recommendation: hybrid (C)** -- fixed runtime families for Cons (4), Tuple2 (16), Tuple3 (64);
  per-program generated classes keyed by kind signature for records and constructors, registered at
  class init for kernels; a `layout` attribute on the four projection ops under a JVM-profile
  switch; closures keep `Object[]` in this phase; JsArray stays `Object[]`.

---

## 1. What the ops carry today

The corpus programs are bytecode (`<Test>.mlir`); each has its text dump beside it
(`<Test>.ecoc.mlir`, byte-identical to `ecoc --emit=mlir <Test>.mlir`, checked). `eco-jvmc` runs
no pass before lowering: it parses with `verifyAfterParse=true` and lowers
(`runtime/src/codegen/jvm/EcoJvmDriver.cpp:95`), so the dump is exactly what the lowering sees.
Examples below are verbatim from the compiler's own MLIR
(`build/compiler/build-jvm/bin/eco-compiler-jvm.mlir`, dumped with `ecoc --emit=mlir`, 91.8 MB of
text).

| Op (Ops.td) | Attributes / types | Verbatim (JVM profile) | Layout at the op |
|---|---|---|---|
| `eco.construct.record` (`Ops.td:902-931`) | `field_count`, `slot_kinds : DenseI8Array` (required); operand types | `%5 = eco.construct.record(%4, %arg8, %arg9) <field_count = 3, slot_kinds = [1, 0, 0]> : (i64, !eco.value, !eco.value) -> !eco.value` | full kinds; no field names, no type identity |
| `eco.construct.custom` (`Ops.td:960-1007`) | `tag`, `size`, `slot_kinds`, optional `constructor` (name, "readability only"), `hash_slot` | `%4 = eco.construct.custom(%1, %3) <tag = 2, size = 2, constructor = "Nest", slot_kinds = [1, 0]> : (i64, !eco.value) -> !eco.value` | full kinds + tag + ctor name; no type name |
| `eco.construct.tuple2/3` (`Ops.td:793-851`) | `unboxed_bitmap` (default 0, elided when 0; not verified against operands: value-representation.md "Layouts") | `%7 = eco.construct.tuple2 %4, %6 <unboxed_bitmap = 1> : i64, !eco.value -> !eco.value` | full kinds (operand types) |
| `eco.construct.list` (`Ops.td:708-740`) | `head_unboxed`, `head_kind` (defaults elided) | `%0 = eco.construct.list %arg0, %arg1 <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value` | full (one kinded slot) |
| `eco.project.record` (`Ops.td:933-958`) | `field_index`; result type | `%1 = eco.project.record %0[4] : !eco.value -> !eco.value` | **only the projected slot's kind** |
| `eco.project.custom` (`Ops.td:1009-1034`) | `field_index`; result type | `%6 = eco.project.custom %arg0[0] : !eco.value -> i64` | **only the projected slot's kind; no tag** |
| `eco.project.tuple2/3` (`Ops.td:853-900`) | `field`; result type | `%5 = eco.project.tuple2 %4[0] : !eco.value -> !eco.value` | **only the projected element's kind** |
| `eco.project.list_head` / `list_tail` (`Ops.td:742-791`) | none; result type | `%19 = eco.project.list_head %8 : !eco.value -> !eco.value` | head: full (the result type is the head kind); tail: not needed |
| `eco.get_tag` (`Ops.td:567-586`) | none | `%0 = eco.get_tag %arg0 : !eco.value -> i32` | none |
| `eco.case` (`Ops.td:253-316`) | `tags`, `case_kind`, `string_patterns` | `%0 = eco.case %arg0 : !eco.value [0, 2, 1, 4, 3] -> (!eco.value) {case_kind = "ctor"} {` | tags per region, no kinds. Most constructor matches are not `ctor` cases: they are `eco.get_tag` + `arith.cmpi` + a `bool` case (compiler: 28,753 `get_tag`, 3,507 `ctor` cases, 38,755 `bool` cases), so a projection inside a region cannot even learn the tag structurally |
| `eco.box` / `eco.unbox` (`Ops.td:1501-1542`) | types only | `%4 = eco.box %arg1 : i64 -> !eco.value`, `%8 = eco.unbox %7 : !eco.value -> i1` | n/a |
| `eco.papCreate` (`Ops.td:1091-1146`) | `function`, `arity`, `num_captured`, `slot_kinds` (captures), `_result_kind`, `_fast_evaluator`, `_closure_kind`; discardable `self_capture_indices` | `%14 = "eco.papCreate"(%13, %11, %arg6, %arg5, %arg4) <{_fast_evaluator = @Terminal_Main_lambda_205$cap, _result_kind = 0 : i8, arity = 6 : i64, function = @Terminal_Main_lambda_205$cap, num_captured = 5 : i64, slot_kinds = array<i8: 0, 0, 1, 1, 1>}> : (!eco.value, !eco.value, i64, i64, i64) -> !eco.value` | capture kinds + target (whose signature gives the remaining parameters) |
| `eco.papCreateGroup` (`Ops.td:1148-1206`) | `functions`, `arities`, `num_captured`, `slot_kinds` (per sibling), `capture_counts`, `cross_edges` | `%5:2 = "eco.papCreateGroup"(%3, %4) <{arities = [5, 7], capture_counts = [0, 2], cross_edges = [...], ..., slot_kinds = [array<i8: 0, 0>, array<i8: 0, 0, 0, 0>]}>` | per sibling capture kinds |
| `eco.papExtend` (`Ops.td:1208-1292`) | `slot_kinds` (new args), `remaining_arity`, `_call_kind`, `_result_kind` | `%1 = "eco.papExtend"(%0, %arg0) <{_call_kind = "direct_known_segmentation", _result_kind = 0 : i8, remaining_arity = 2 : i64, slot_kinds = array<i8: 0>}> : (!eco.value, !eco.value) -> !eco.value` | new-arg kinds; not the closure's existing slots |
| `eco.project.closure` (`Ops.td:1294-1340`) | `index`, `is_unboxed`; result type | `%0 = "eco.project.closure"(%arg0) <{index = 0 : i64, is_unboxed = true}> : (!eco.value) -> i64` | inside the target's own entry, so the target (and its capture kinds) is known from the enclosing function |
| `eco.list.*` callback templates (`EcoListOps.td:17-58`) | `in_kinds`, `result_kind`, `callee` | `%1 = "eco.list.foldl"(%arg0, %arg1, %arg2, %0) <{callee = @Terminal_Main_lambda_58$cap, in_kinds = array<i64: 0>, result_kind = 0 : i64}>` | element kind of each list input and of the result |
| `eco.list.reverse/concat/take/drop` (`EcoListOps.td:99-121`) | `kind` | `%0 = eco.list.reverse %arg0 <kind = 0> : !eco.value` | element kind |
| `eco.constant`, `eco.constant.null_cons` (`Ops.td:1544-1592`) | kind / tag | `%2 = eco.constant Empty : !eco.value`, `%0 = eco.constant.null_cons 0 : !eco.value` | not heap shapes (Empty singleton, `NullCons.of(tag)`) |
| `eco.type_table` (`Ops.td:529-565`) | `types`, `fields`, `ctors`, `func_args`, `strings`, `type_meta` | `eco.type_table <types = [[0, 0, 0], [1, 5, 0, 1, 0], [2, 3, 0, 2], ...], fields = [[0, 1], [1, 1]], ctors = [], func_args = [0, 2], strings = ["op", "op2"], type_meta = [...]>` | records in layout order with names (TypeTable.elm:40-44); only the types code generation registered (debug, ports, flags, Dynamic), with no link from a construct or project op to a type id |
| `eco.dbg` (`Ops.td:504-527`) | `arg_type_ids` | `eco.dbg %0, %1 : !eco.value, !eco.value <arg_type_ids = [0, 0]>` | type id of each argument (4,640 of 4,640 corpus `dbg`s are typed) |
| `func.func` | discardable `eco.logical_param_types`, `eco.logical_result_types` (LogicalTypes.elm:1-40) | `func.func private @Array_foldl_$_30981(%arg0: !eco.value, %arg1: i64, %arg2: !eco.value) -> i64 attributes {eco.logical_param_types = ["value", "i64", "custom:0:4:i:i:v:v"], ...}` | one level of kinds for parameters/results that are tuples, records, **single-constructor** customs or lists |

How the JVM lowering uses them today (`runtime/src/codegen/jvm/JvmOpsHeap.cpp`): projection
(`:184-218`) is `checkcast Record|Custom; getfield fields; aaload` or `checkcast Tuple2; getfield a`,
then `Rt.unbox*` to the result type; construction (`:238-276`) boxes each operand by its SSA type and
calls `Rt.cons/tuple2/tuple3/record/custom`; `slot_kinds`, `unboxed_bitmap`, `head_kind` are not
read (JVM_REP_004, invariants.csv:850). `eco.get_tag` is `Rt.getTag` (`:311-316`, an `instanceof`
chain, `jvm/runtime/src/eco/runtime/Rt.java:79-98`). Closures: `Closure.create(handle, arity,
Object[])` and generic `Closure.apply*` (`JvmOpsCall.cpp:11-20`, JVM_CLOSURE_001).

### 1.1 What the compiler knows at each projection site

| Emitter | What it has | Code |
|---|---|---|
| Record access `r.f` | `recordType = Mono.typeOf record`, `layout = computeRecordLayout (getRecordFields recordType)`, the field's `index` | `compiler/src/Compiler/GenerateMlir/Expr.elm:558-574`, `generateRecordAccess` `:6623-6660` |
| Record update (unchanged fields) | the `RecordLayout` it rebuilds | `Expr.elm:6667-6720` |
| Destructuring record field | `containerType = Mono.getMonoPathType subPath`, `layout = computeRecordLayout ...` | `Patterns.elm:865-905` (`generateMonoFieldOnHeap`) |
| Constructor field in a pattern | `containerType` and `ctorName` (`Mono.CustomContainer ctorName`), `fieldInfo = lookupCtorFieldInfo ctx containerType ctorName index`, i.e. the constructor's `CtorLayout` (tag and every field) | `Patterns.elm:776-858`, `generateMonoPathHelper` `:533-563`, `generateMonoIndexOnHeap` `:604` |
| Wrapper unbox | `Mono.layoutMapGet containerType ctorShapes` -> `computeCtorLayout shape` | `Patterns.elm:910-960` (MONO_026) |
| Tuple element in a pattern | `Mono.getMonoPathType subPath` is the tuple type -> `computeTupleLayout` | `Patterns.elm:694-770` |
| Tuple comparison | all element types (`fieldsSign arity index rest a b`) | `CompareSpan.elm:185-205`, `:253-256` |
| Split parameters (off in the profile: `psplitParams`) | `Ctx.SplitTuple layout` / `SplitCtor` | `TailRec.elm:690-760`, `Functions.elm:1435-1462` |
| `Bytes.Decode` decoder field 0 | the `Decoder` wrapper type: one boxed field | `Expr.elm:4196-4211` |

Projection call sites to change: `Ops.ecoProject{Record,Custom,Tuple2,Tuple3,...}` and raw
`"eco.project.*"` names: Patterns.elm 11, Expr.elm 9, TailRec.elm 8, CompareSpan.elm 6,
Functions.elm 5, BytesFusion/Emit.elm 3 (off in the profile). The builders are
`Ops.elm:375-440` and `:631-668`; each takes `fieldIndex resultType var` and would take the layout
as one more argument (a `List Int` of kinds, from `Types.recordSlotKinds`, `ctorSlotKinds`,
`tupleBitmap`'s input).

### 1.2 Attaching it: declaration, verification, survival, gating

- **Unknown attributes are tolerated.** The eco dialect declares no `verifyOperationAttribute`
  (`Ops.td:28-50`, `EcoDialect.cpp`), so a discardable attribute, dialect-prefixed or not, passes
  the verifier and both lowerings ignore it unless they ask. Precedents: `eco.cse_safe` (8,892 in
  the compiler), `self_capture_indices` (read by the JVM lowering, `JvmFunction.cpp:233`),
  `eco.logical_param_types`. One trap: the elm-mlir bytecode writer drops an attribute named
  `_operand_types` (a printer convention, `elm-mlir 6.0.0 src/Mlir/Mlir.elm:226-240`); other
  names survive into bytecode.
- **Declared is better.** Add `OptionalAttr<DenseI8ArrayAttr>:$layout` to
  `Eco_RecordProjectOp`, `Eco_CustomProjectOp`, `Eco_Tuple2ProjectOp`, `Eco_Tuple3ProjectOp` and a
  verifier: `layout[index]` equals the result type's kind (`i64`->1, `f64`->2, `i32`->3, else 0),
  the same cross-check `slot_kinds` gets on construction (REP_BOUNDARY_001/002, invariants.csv:22,24;
  CGEN_026). The ops' assembly formats use `attr-dict` without `prop-dict` (`Ops.td:952,1028,873,894`),
  and the dialect is under strict properties (`Ops.td:46-49`: "a custom assembly format names every
  inherent attribute or prints them with `prop-dict`"), so the format gains `prop-dict`; with the
  attribute absent nothing extra prints, so existing text fixtures are unchanged. The Elm bytecode
  writer emits all attributes as one dictionary and MLIR's reader moves inherent ones into
  properties, so no writer change is needed (elm-mlir `src/Mlir/Bytecode/IrSection.elm:394`, "properties and no use-list
  orders are written" -- none are).
- **Gating.** Pattern of the JVM switches added in phase 1 (`spanIntrinsics`, `bytesFusion.decode`):
  a field in `EcoConfig` (`compiler/src/Compiler/Config.elm:151`), its default (`:757`), the JSON
  decoder (`:907`), a hash token (`:1702-1712`: those two add `span=0`/`bfd=0` only when *off*, so the
  default hash is unchanged), and a `ProfileSetting` in `jvmProfile` (`:795-819`), which
  `Builder/Eco/Config.elm:64,108` (`loadForJar`) forces for `--output=x.jar`. A layout switch is the
  opposite polarity: default `False` (native MLIR and its hash byte-identical), the profile forces
  `True` (as it does `list.chunks`), the token is added only when on. `test/jvm/eco-jvm-profile.json`
  must gain the key (`Compiler.ConfigJvmProfileTest` and `test/scripts/jar-output.test.js` check
  equality).
- **Native lowering.** Ignores it (as it ignores `_result_kind` on generic calls). The native
  `hasFolder` on the projections (kernel-opt-10) folds through constructs; the attribute only rides
  along.

---

## 2. Invariants that make per-layout classes sound (or not)

**Sound by construction.**

- *Layout is a pure function of the mono type* (REP_HEAP_001, invariants.csv:18; value-representation.md
  "Layouts come from the type"; `Types.elm:308-505`). Every builder and reader computes it the same
  way, so a class named by the kind signature is the same class at every construct and project
  site of one type.
- *Every view of one runtime value has a layout-equal type* (MONO_029, invariants.csv:204): all views
  concrete-equal or all erased; an erased residual is `!eco.value` everywhere (CGEN_013, :259). So a
  projection's static layout equals the constructing site's. On the JVM today this cannot fail
  visibly, because every field is `Object`; with typed classes it becomes a `checkcast` that fails
  loudly instead of a silent misread.
- *Only Int, Float, Char are unboxed; Bool is always boxed* (REP_HEAP_001; value-representation.md
  table). On the JVM a Bool field stays `Object` holding `Boolean.TRUE/FALSE` (JVM_REP_003, :849).
- *Record slot order*: unboxed fields first, then boxed, each group by name (`computeRecordLayout`,
  `Types.elm:410-446`). Kinds-only signatures therefore have the shape `[JDI]*L*`. Sorting by name
  makes `{x,y}` and `{y,x}` one layout; two record types with the same kinds share a class. The type
  table, `type_meta` slot indices and the logical-type strings follow the same order (CGEN_065).
- *Constructor field order*: declaration order, `field0..` (`computeCtorLayout`, `Types.elm:490-505`);
  tag is a separate number (`eco.construct.custom tag`). Kinds can interleave (`LJLLL`).
- *Tuples*: element order, kinds by element type (`computeTupleLayout`, `Types.elm:479-488`).
- *Canonical kinds in lists and arrays* (HEAP_046, invariants.csv:716): a list cell holds a
  primitive head raw wherever it was built; kernels take the kind from the runtime tag
  (`consConverted`), "sound: taintNumber forbids erased Ints, MONO_028". The JVM equivalent is
  *kind from the runtime class* (`Long`->J, `Double`->D, `ElmChar`->I, else L).
- *A boxed primitive only ever has the static type of that primitive* (MONO_028, :203; REP_BOX_001,
  :32; REP_BOX_002, :33: natively no program boxes a primitive at all, census 0 over self-build and
  E2E). On the JVM, `eco.box` of a primitive does occur, but only into kernel calls whose parameter
  is a type variable without a typed variant. Measured (`RA-method/box_users.py`): compiler 106
  primitive boxes -> `Eco_Kernel_FNV_hash` 82, `Elm_Kernel_JsArray_foldl` 24; corpus 384 ->
  `String.foldl` 136, `FNV.hash` 128, `JsArray.foldl` 91, `JsArray.foldr` 25, `String.foldr` 4. No
  primitive box reaches a construct or a closure capture (the script's few such hits were sibling-region
  name reuse, checked by hand). So **a `Long`/`Double`/`ElmChar` in an `Object` position always
  stands for a statically Int/Float/Char value**, which makes "kinds from runtime classes" equal to
  the static layout. Stated as an invariant, this is the JVM analogue of HEAP_046 + MONO_028 and
  should be written down with the change.
- *Empty, nullary constructors, `{}`, `()`* are not heap shapes (JVM_REP_002, :848;
  HEAP_010/HEAP_044/CGEN_019): `Empty.INSTANCE` and `NullCons.of(tag)`. A zero-field constructor is
  never a `Custom` (`Rt.custom` asserts, `Rt.java:68-71`). `get_tag` must keep handling them.

**What the JVM profile's switches imply for shapes** (`Config.elm:795-819`, `test/jvm/eco-jvm-profile.json`,
JVM_PROFILE_001 :864):

| Switch (profile value) | Consequence for shapes |
|---|---|
| `repr.eraseWrappers`, `repr.eraseUnboxed` off | single-constructor wrappers (`type Id = Id Int`) are real one-field customs: `C$J` instead of `Custom + Object[1] + Long` |
| `repr.nullableMaybe`, `repr.nullableUser` off | `Just x` is a one-field custom (tag 0 in the compiler's MLIR) and `Nothing` is Empty; `Maybe Int` -> `C$J` |
| `repr.taggedUnions` off | no tag-in-word constructors (no `eco.untag`/`tag_word`); every constructor with fields is a heap object with a `tag` |
| `repr.sretCtors`, `sretResults`, `sretFresh`, `sretTailFuncs`, `psplitParams`, `aggPromote` off | no SSA aggregates (`eco.make.*`, `to_heap`, `!eco.tuple2<...>`): every tuple/record/custom value is a heap object, so the heap classes are the only shapes |
| `hashedSpine`, `hashIntrinsic` off | no `hash_slot` constructors (rejected by the lowering, `JvmOpsHeap.cpp:276-277`) |
| `list.chunks` on | list templates over plain Cons (JVM_LIST_001); templates carry element kinds (`in_kinds`, `kind`) |
| `arrayTemplates` off | JsArray callbacks are kernel calls with closures; accumulators of primitive type are boxed into the kernel (the `JsArray.foldl` boxes above) |
| `spanIntrinsics`, `bytesFusion.*` off | no span ops except `eco.span.length` on strings |

**Where two sites could disagree on the JVM once fields are typed** (today nothing can disagree on a
field's *layout*, since every field is `Object`; a box's class follows the SSA type, JVM_REP_001):

1. *Kernels that build aggregates from boxed values* (category (a) in section 3): Json decoders
   (`Ok v`, `Just v`, `Index Int Error`: `jvm/kernel/src/eco/kernel/elm/json/Decoders.java:65-103`),
   `String.toInt` and friends, Regex match records (`Regex.java:134`, `{index:Int, number:Int, match,
   submatches}` = `JJLL`), Http metadata and progress records (`HttpKernel.java:257,280,283`), the
   Http manager (`HttpManager.java:101`), List kernels' cons cells (`List.java:57-80`, the typed
   `cons_Int/_Float/_Char` variants already exist), eco/system managers' events. Compiled code
   projects these with its static layout, so each must create the class the static layout names.
   Kinds-from-runtime-class gives exactly that (invariant above). A kernel that keeps building the
   generic class is the failure mode: with a plain `checkcast` it throws; with the guarded projection
   recommended in section 6 it still works.
2. *Type-table driven builders*: `PortJson.fromJson` (`PortJson.java:1078`), flags (`Flags.java:246`),
   `AutoDecode` (`dynamic/AutoDecode.java:368`). They know each field's type from the table, so they
   can compute kinds from it, or use the runtime-class factory; both agree.
3. *Generic walkers* (printer, equality/compare, value hash, PortJson.toJson, Dynamic walker,
   HtmlWriter, SeqDictTrie): read through accessors; no disagreement, only a boxing cost.
4. *Kernel readers of compiled-built objects with primitive fields*: Bytes encoder
   (`elm/bytes/Encoder.java:46,50` cast `c.fields[i]` to `Long`/`Double`), option records/tuples
   read by `WsKernels`, `SocketKernels`, `SpawnSpec`, Platform effect trees (`platform/Effects.java`).
   They must switch to kind-aware getters (`getLong(i)`), since the slot is then a `long` field.
5. *Dynamic* (HEAP_092, :815): a Custom with tag `0xFFFA`, slot 0 an Int type id, slot 1 the
   payload "with its own kind" -- the payload kind varies per value, not per type. Kernel-internal;
   keep it a generic object.
6. *Json.Value reserved-tag customs* (JVM_REP_008, :883; HEAP_093): kernel-internal, never projected
   by compiled code; equality hooks are keyed by tag (`Structural.registerCustomEquality`,
   JVM_REP_006 :881). Keep generic or use the factory; either works if the hooks use `tag()`.
7. *Elm `Dict` read by the runtime*: `Structural` reads RBNode fields 1-4 by index
   (`Structural.java:267-282`). With typed classes, `Dict Int Int` nodes are `C$LJJLL`; the code
   must use `get(i)`/kind-aware getters.
8. *Erased closure parameters*: `papExtend` passes a primitive argument boxed to a closure whose
   parameter may be erased (kind 0). If such a value were stored into a constructed object, a
   compiled `L` slot would hold a `Long`; a kernel copying that object by runtime class would then
   pick `J`. Natively the same flow would be a runtime box, and the census finds none (REP_BOX_002);
   on the JVM there is no census. The guarded projection (section 6) keeps this harmless; a
   validating build can count fallbacks.
9. *Field order in kernel-built records* must follow `computeRecordLayout`; it already must
   (projection by index), so nothing new.

---

## 3. Inventory of the Java code that touches the generic shapes

Method: `RA-method/java_inventory.py` over `jvm/runtime/src` and `jvm/kernel/src` (218 files,
61,785 lines), comments and string literals stripped. Full table: `RA-shapes-java-inventory.tsv`;
per-file group totals: `RA-shapes-java-files.tsv`.

| Pattern | Count | Pattern | Count |
|---|---:|---|---:|
| `.fields` | 253 | `instanceof Custom` | 72 |
| `.tag` | 119 | `instanceof Cons` | 63 |
| `new Custom(` | 89 | `instanceof Record` / `Tuple2` / `Tuple3` | 9 / 8 / 4 |
| `new Cons(` / `Rt.cons(` | 39 / 2 | `(Custom)` / `(Record)` casts | 36 / 2 |
| `new Tuple2(` / `Rt.tuple2(` | 17 / 28 | `(Tuple2)`/`(Tuple3)` casts | 57 |
| `new Tuple3(` / `Rt.tuple3(` | 10 / 26 | `(Cons)` cast | 1 |
| `new Record(` / `Rt.record(` | 8 / 1 | `Closure.applied` | 6 |
| `Rt.custom(` | 21 | `.head` / `.tail` | 53 / 55 |
| `.a`/`.b`/`.c` in files naming Tuple2/3 (approximate) | 186 | | |
| boxing: `Long.valueOf` 60, `Double.valueOf` 24, `ElmChar.of` 30, `(Long)/(Double)/(ElmChar)` casts 71, `instanceof Long/Double/ElmChar` 39 | 224 | autoboxing (`Object o = longValue`) | invisible to the scan; frequent (e.g. `List.cons_Int`) |

**Size: 70 of 218 files, 1,165 shape-touching sites** (build 241, read 372, instanceof 156,
casts 96, list `.head/.tail` 108, tuple fields ~186, closure 6), plus 224 explicit box/unbox sites.

Top 30 files (`RA-shapes-java-top30.tsv`; 971 of the 1,165 sites). Class (a) builds/reads values
whose static type the kernel knows; (b) walks values generically; (c) hot-path list traversal.

| # | File | Sites | Class |
|---:|---|---:|---|
| 1 | runtime/Printer.java | 71 | b |
| 2 | runtime/Structural.java | 69 | b |
| 3 | kernel/eco/ValueHash.java | 61 | b |
| 4 | kernel/io/ws/WsKernels.java | 58 | a |
| 5 | kernel/io/net/SocketKernels.java | 57 | a |
| 6 | kernel/eco/HttpServer.java | 54 | a |
| 7 | kernel/elm/http/HttpKernel.java | 52 | a |
| 8 | kernel/platform/PortJson.java | 50 | b |
| 9 | runtime/ListOps.java | 49 | c |
| 10 | kernel/eco/dynamic/Walker.java | 44 | b |
| 11 | kernel/elm/List.java | 31 | c |
| 12 | kernel/eco/SeqDictTrie.java | 28 | b |
| 13 | kernel/elm/http/HttpManager.java | 27 | a |
| 14 | kernel/io/proc/ChildProcessManager.java | 25 | a |
| 15 | kernel/platform/Effects.java | 25 | a |
| 16 | kernel/eco/dynamic/AutoDecode.java | 24 | b |
| 17 | kernel/elm/json/Decoders.java | 24 | a |
| 18 | kernel/eco/HttpStream.java | 22 | a |
| 19 | kernel/io/proc/SpawnSpec.java | 21 | a |
| 20 | kernel/eco/System.java | 19 | a |
| 21 | kernel/elm/VirtualDom.java | 19 | a |
| 22 | kernel/elm/bytes/Encoder.java | 18 | a |
| 23 | kernel/io/stream/StreamTable.java | 18 | a |
| 24 | kernel/elm/json/JsonValue.java | 17 | a (kernel-internal tags) |
| 25 | kernel/io/ws/WsTables.java | 16 | a |
| 26 | kernel/eco/Dynamic.java | 15 | b |
| 27 | kernel/elm/Regex.java | 15 | a |
| 28 | kernel/io/ws/WsManager.java | 15 | a |
| 29 | kernel/elm/html/HtmlWriter.java | 14 | b |
| 30 | kernel/elm/Bytes.java | 13 | a |

Of the top 30: (a) 515 sites in 19 files, (b) 376 in 9, (c) 80 in 2. The remaining 40 files (194
sites) are almost all (a): small builders of results of known type.

**Accessor API that keeps (b) unchanged in behaviour.** One abstract base for every heap shape
(`Record`, `Custom`, `Tuple2`, `Tuple3`, `Cons` become abstract, generic and typed classes extend
them):

```java
public abstract class Shape {                 // in eco.runtime
    public abstract int arity();               // number of slots
    public abstract int kind(int i);           // 0 L, 1 J, 2 D, 3 I (a per-class constant)
    public abstract Object get(int i);         // boxed on demand: Long.valueOf, Double.valueOf, ElmChar.of
    public long getLong(int i);                // kind(i) == 1, no boxing (default: unbox get(i))
    public double getDouble(int i);            // kind(i) == 2
    public int getChar(int i);                 // kind(i) == 3
    public Object getRef(int i);               // kind(i) == 0
}
public abstract class Custom extends Shape { public final int tag; }   // tag stays a field
public abstract class Cons extends Shape { public final Object tail; public abstract Object head(); }
public abstract class Tuple2 extends Shape { public abstract Object a(); public abstract Object b(); }
// factories for (a): kinds from runtime classes (Long->J, Double->D, ElmChar->I, else L)
Shapes.custom(int tag, Object... boxed); Shapes.record(Object... boxedInLayoutOrder);
Rt.tuple2(Object, Object); Rt.tuple3(...); Rt.cons(Object head, Object tail);
// typed fast paths for (c): Rt.consJ(long, Object), ...; ConsJ.h is a long
```

Behaviour stays identical if: equality compares slot by slot by value, with `long ==` for J,
`double ==` (IEEE, so NaN != NaN as today, invariants JVM_E8 table "NaN equality") for D, code point
for I, and `Structural.equal` for L; `compare` the same order; the value hash reads kind 1/2/3 as
native `kInt/kFloat/kChar` (JVM_KERN_004 already says "boxed or not"); the printer boxes through
`get(i)` (it is driven by the type table); `getTag` keeps its numbers. Hot (b)/(c) loops should
use `kind(i)` + typed getters, not `get(i)`, or they allocate a box per read where today the box was
allocated once at construction (worst case: repeated equality/sort over `List Int`).

---

## 4. Statistics

Method: `RA-method/shape_stats.py` over the 1,859 corpus dumps and the compiler's dump (run by
`RA-method/run-stats.sh`). Construct-site counts are static (sites in MLIR, not executions).
"With unboxed" = the signature has at least one J/D/I slot.

### 4.1 Distinct layouts

| Family | Compiler: distinct | with unboxed | construct sites | sites with unboxed | Corpus (union): distinct | with unboxed | construct sites | sites with unboxed |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Record (by kinds) | 75 | 62 (83%) | 3,892 | 2,110 (54%) | 69 | 58 (84%) | 8,269 | 3,342 (40%) |
| Constructor (by kinds) | 46 | 39 (85%) | 61,060 | 13,950 (23%) | 46 | 41 (89%) | 66,322 | 19,814 (30%) |
| Constructor (tag + kinds) | 291 | 125 (43%) | | | 105 | 73 | | |
| Constructor (name + tag + kinds) | 1,729 | 475 | | | 634 | 242 | | |
| Tuple2 | 5 | 4 | 15,019 | 5,247 (35%) | 16 (all 16) | 15 | 13,628 | 5,045 (37%) |
| Tuple3 | 8 | 7 | 2,561 | 621 (24%) | 23 of 64 | 22 | 3,592 | 3,323 (93%) |
| Cons head | 3 (L, J, I) | 2 | 23,409 | 799 (3%) | 4 | 3 | 59,801 | 34,652 (58%) |
| Closure capture signature | 72 | 57 | 11,336 papCreate with captures | | 64 | 52 | 12,960 | |

Records by (name, kind), only where names exist (the type table): compiler 514 record types in the
table -> 75 distinct by kinds, **438 by (name, kind)**; corpus 72 vs 400. Names multiply classes by
about 6 and buy nothing at runtime.

Compiler tuple2 combinations: `LL` 9,772, `JL` 2,662, `JJ` 2,142, `LJ` 442, `JI` 1. Tuple3: `LLL`
1,940, `LJL` 414, `LLJ` 86, `JJL` 38, `JLL` 36, `LJJ` 23, `JJJ` 19, `JLJ` 5. Cons: `L` 22,610, `J`
666, `I` 133. Corpus Cons: `J` 33,018, `L` 25,149, `I` 961, `D` 673.

Largest layouts: compiler record 33 slots (`JJJ` + 30 `L`), records of 31 with 23 `J`, constructor
10 (`JJJJJJJJJJ`); corpus record and constructor 1,100 slots (`WideRecord1100Test`,
`WideCtor1100Test`). Arity coverage of construct sites: constructors <=3 slots 83% (compiler) / 84%
(corpus), <=6 slots 100%; records <=3 slots 37% / 56%, <=6 slots 65% / 92%.

Closures: the compiler has 10,601 distinct targets with captures, 661 of them with an unboxed
capture; captured primitive slots: 940 (compiler), 2,256 (corpus). Top compiler capture signatures:
`L` 4,864, `LL` 4,312, `LLL` 742, `LLLL` 316, `LLLLL` 170, `LJ` 169, `J` 135.

### 4.2 Sites and boxing today

| | Compiler | Corpus |
|---|---:|---:|
| `eco.project.custom` / `.record` / `.tuple2` / `.tuple3` | 89,503 / 40,090 / 31,401 / 7,087 | 65,719 / 28,272 / 19,271 / 7,952 |
| `eco.project.list_head` / `list_tail` | 11,136 / 11,276 | 27,240 / 28,819 |
| primitive operands stored into a heap field (a box on the JVM today) | 37,856 | 82,430 |
| projections with a primitive result (an unbox today) | 28,384 | 41,644 |
| primitive captures (`papCreate`) | 940 | 2,256 |
| primitive arguments to `papExtend` (boxed into `Closure.apply`) / primitive results | 6,941 / 373 | 15,959 / 1,236 |
| `eco.box` i1 (free) / i64 / f64 / i32 | 4,960 / 106 / 0 / 0 | 12,866 / 322 / 53 / 9 |
| `eco.unbox` i1 / i64 / f64 / i32 | 3,318 / 26 / 0 / 2 | 9,868 / 276 / 41 / 29 |
| list templates with a primitive element in / result | 166 / 64 | 4,097 / 581 |
| `Elm_Kernel_JsArray_*` calls (of which typed `_Int/_Float/_Char` variants) | 2,489 (611) | 11,060 (2,216) |
| `eco.get_tag` / `case` ctor / bool | 28,753 / 3,507 / 38,755 | 45,774 / 2,159 / 80,739 |

Projection results by kind (compiler): custom J 9,813, D 32, I 51, L 79,607; record J 11,928, L
28,162; tuple2 J 5,786, D 5, I 18, L 25,592; tuple3 J 393, L 6,694; list head J 294, I 64, L 10,778.

### 4.3 How much of the layout a projection can recover from today's MLIR

`shape_stats.py` traces each projection's operand (with sibling-region scoping): to a construct in
the same function, to a parameter with an `eco.logical_param_types` aggregate entry, or to an
`eco.call` whose callee has an `eco.logical_result_types` aggregate entry.

| Family | Compiler: local construct | param logical type | callee logical type | **unknown** | Corpus unknown |
|---|---:|---:|---:|---:|---:|
| record | 892 | 13,285 | 1,627 | **24,286 (61%)** | 5,446 (19%) |
| custom | 704 | 7,268 | 460 | **81,071 (91%)** | 54,981 (84%) |
| tuple2 | 3,423 | 3,536 | 9,261 | **15,181 (48%)** | 6,989 (36%) |
| tuple3 | 364 | 400 | 1,697 | **4,626 (65%)** | 2,956 (37%) |
| list head | all (result type) | | | 0 | 0 |

Logical types describe only single-constructor customs, and most constructor projections sit in case
regions on a multi-constructor scrutinee, so an attribute is the only complete source.

### 4.4 Classes per scheme

| Scheme | Compiler jar | Corpus per program (median / p90 / max) |
|---|---:|---:|
| A: one class per distinct kind signature, all families (records + customs + tuple2 + tuple3 + cons) | 137 | 3 / 15 / 37 |
| A, only signatures with an unboxed slot | 114 | 2 / 8 / 25 |
| C (hybrid): generated records + customs; Cons/Tuple2/Tuple3 fixed in the runtime (84) | 121 generated | 2 / 9 / 25 generated |
| B: one class per (constructor name, tag, kinds) + records by kinds (needs type identity; this proxy undercounts) | 1,804 | 2 / - / 89 |
| B with record names | + ~6x records (438 vs 75 in the type table) | |
| Per-target closure classes (targets with captures) | 10,601 | 0 / 20 / 156 |

These counts are from construct sites. The generated set must also include signatures that appear
only at projection sites (with the new attribute): values built by kernels and only read by compiled
code (e.g. the Regex `Match` record `JJLL`, Http `Metadata` `JLLL`). The JVM has no per-class limit
of concern here: 121 small classes add roughly 100-250 KB to a 20.5 MB jar, are loaded lazily, and a
1,100-slot class is well under the 65,535-field and constant-pool limits.

---

## 5. Measured baseline

JDK: Temurin 27.0.1.1, default G1. Each run once. `EcoMain.terminate` ends the process with
`Runtime.halt` (`jvm/runtime/src/eco/runtime/EcoMain.java:196`), which skips JFR's dump-on-exit, so
allocation profiles use `RA-method/JfrWrap.java`: it starts a `profile` recording and dumps it from
an `EcoMain.addExitHook` hook. Allocation shares are JFR `ObjectAllocationSample` weights
(`RA-method/jfr_alloc.py`).

### 5.1 The JVM-hosted compiler on the largest E2E program

`eco-compiler.jar` (`build/compiler/build-jvm/bin`) compiling `test/eco-system/src/HashTypedTest.elm`
(3.1 MB of MLIR, the largest corpus program) with `make ... --output=x.mlir`, default config, private
ECO_HOME seeded from `~/.eco/0.2.0`, launched as `test/scripts/jvm-bootstrap-smoke.sh` does (`env -i`,
`-Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED -XX:-DontCompileHugeMethods`, `--local-package
eco/system=... eco/experimental=...`). Dependencies were already built in the seed, so the run is
front end + monomorphization + MLIR generation of the program (2 modules). Script:
`RA-method/run-compiler-profile.sh`.

| Run | Wall | User | Max RSS | GC |
|---|---:|---:|---:|---|
| plain, `-Xlog:gc*` | 8.04 s | 26.41 s | 1.94 GiB (2,033,404 KB) | 30 pauses, 160.6 ms |
| under JfrWrap | 8.52 s | 30.23 s | 1.90 GiB | JFR: 5.83 GB sampled allocation in 7.94 s |

Output identical between the two runs. (Full self-compile stage 2, known: 5:20 wall, 12.1 GiB.)

| Class | Share of allocated bytes |
|---|---:|
| `Object[]` | **58.28%** |
| of which `Closure.apply*` argument and slot arrays | 27.47% |
| of which generated code (`Custom`/`Record` field arrays, `papCreate` capture arrays, `apply` with >4 args) | 18.54% |
| of which `JsArray` kernel (`setImpl` 5.86%, `push` 1.67%) | 7.66% |
| of which `ListOps` templates / `Structural`+`Printer` | 2.43% / 2.03% |
| `eco.runtime.Custom` | 7.64% |
| `byte[]` | 6.27% |
| `eco.runtime.Tuple2` | 5.62% |
| `eco.runtime.Cons` | 4.72% |
| `String` | 3.28% |
| `ArrayDeque` | 2.90% |
| `eco.runtime.Closure` | 2.71% |
| `eco.runtime.Tuple3` | 2.54% |
| `java.lang.Long` (`Rt.boxInt` 1.86%, bytes `Reads.result` 0.43%) | 2.33% |
| `eco.runtime.Record` | 0.76% |
| `Double`, `ElmChar` | < 0.02% |

**Upper bound of what shapes can save here:** the shape objects and `Long` are 23.6% of bytes; their
field arrays are inside the 18.5% generated-code `Object[]` (estimated 9-13%: one array per `Custom`
or `Record`, about the object's own size for 1-3 fields). Typed shapes remove the field arrays and
the field boxes and shrink nothing else, so the realistic saving is about **11-15% of allocated
bytes** in the compiler, the upper bound about 35%. The largest single item, 27.5%, is the closure
calling convention (`Closure.apply` allocates an argument array and a slot array per call), which
shapes do not touch.

### 5.2 Micro-benchmarks

Sources: `RA-method/bench/` (`BenchRecordFold.elm`, `BenchListInt.elm`, `BenchDictInt.elm`); run
script: `RA-method/run-bench.sh` (compiles with `node compiler/bin/index.js make ... --output=x.jar`
and, for reference, to default-config MLIR for `ecoc --emit=jit`; runs `java -Xss16m -jar`, default
heap). Workdir `/tmp/jvm3/ra/bench`.

| Bench | What | JVM wall | JVM user | JVM max RSS | GC pauses | Native JIT (default config) |
|---|---|---:|---:|---:|---|---|
| BenchRecordFold | 60 rounds: `List.map` over 1M `{x:Int, y:Int, vx:Float, vy:Float}` + `List.foldl` into one | 6.96 s | 25.23 s | 6.5 GiB | 76, 2,798 ms | failed: `ecoc --emit=jit` lacks `eco_scratch_*` symbols |
| BenchListInt | 120 rounds of map/filter/foldl over `List.range 1 1000000` | 6.49 s | 14.85 s | 5.4 GiB | 54, 1,403 ms | failed (same) |
| BenchDictInt | 36 rounds: insert ~200k Int keys into `Dict Int Int`, then look each up | 6.50 s | 6.74 s | 3.4 GiB | 50, 129 ms | 4.00 s wall, 4.89 s user, 368 MB |

Allocation by class (JFR):

| Bench | Breakdown |
|---|---|
| RecordFold | `Object[]` 47.5% (record field arrays in `step`/`combine` 19.2%, `Closure.apply*` 18.7%, `ListOps.map` 9.5%), `Long` 18.4%, `Record` 16.4%, `Double` 11.8%, `Cons` 6.0% |
| ListInt | `Object[]` 72.2% (`Closure.apply*` 66.4%), `Cons` 15.5%, `Long` 12.3% |
| DictInt | `Long` 40.1%, `Object[]` 33.9% (`Dict_balance` 31.5%), `Custom` 26.0% |

Per-object arithmetic (compressed oops, 12-byte headers, 8-byte alignment): a `Particle` today is
`Record` 16 + `Object[4]` 32 + 2 `Long` 48 + 2 `Double` 48 = 144 B, as `R$JJDD` 48 B (-67%); an Int
list cell is `Cons` 24 + `Long` 24 = 48 B, as `ConsJ` 24 B (-50%); a `Dict Int Int` node is
`Custom` 24 + `Object[5]` 40 + 2 `Long` 48 = 112 B, as `C$LJJLL` 48 B (-57%). Note BenchRecordFold's
first version (a tail-recursive loop over one record) ran 60M iterations in 0.85 s: C2's escape
analysis removed every allocation, so record shapes matter where values escape (lists, closures,
dictionaries), which is the case the final benchmarks measure.

---

## 6. Design options

### (A) One class per distinct layout signature, generated per program

Classes `eco/program/shapes/R$JJL`, `C$LJ`, `T2$JL`, `T3$JLL`, `K$J` (cons) named by signature
(run-length encode long ones, e.g. `R$J3L30`), each `final`, extending an abstract runtime base
(`Record`, `Custom` with `final int tag`, `Tuple2`, `Tuple3`, `Cons` with `final Object tail`) that
implements the accessor API of section 3.

- *Projection:* with the layout attribute, `checkcast <class>; getfield fK <desc>`; no unbox.
  Without it (hand-written fixtures, an old compiler), `checkcast Custom; iconst i;
  invokevirtual getLong(I)J` etc., always correct. Recommended form even with the attribute, at
  least during migration: `dup; instanceof C$JL; ifeq slow; checkcast C$JL; getfield f0 J; ...
  slow: Shape.getLong(i)`. It costs one type check the JIT folds, and it makes item 1 and 8 of
  section 2 harmless instead of a `ClassCastException`.
- *Compiler:* the `layout` attribute on four projection ops (section 1.2). Construction needs
  nothing new: kinds come from operand types (REP_BOUNDARY_002), tag from `tag`.
- *Kernels:* a registry the program fills from the main class's static initialiser (as it does
  `TypeTable.register`, JVM_DBG_001): signature -> factory. `Shapes.record(Object...)` /
  `Shapes.custom(tag, Object...)` derive the signature from runtime classes and look it up; a
  missing signature falls back to `GenericRecord`/`GenericCustom` (today's `Object[]` classes).
  Sound w.r.t. typed projections because (i) the program generates a class for every signature at
  any construct *or project* site, so any value a compiled site projects with signature S was built
  with class S when the kinds-from-runtime-class rule holds (section 2), and (ii) the guarded
  projection handles a fallback object anyway.
- *Closures:* per-target classes with typed capture fields would mean 10,601 classes for the
  compiler and a different `Closure.apply` (it copies `applied` arrays for partial application);
  only 940 captured primitive slots exist there. Keep `Closure(MethodHandle, int, Object[])`.
- *Tag / case dispatch:* the tag stays a final `int` in the `Custom` base, so `getTag` is a field
  read after one `instanceof Custom` (today the same chain, `Rt.java:79-98`). Class-per-constructor
  `instanceof` dispatch is neither needed nor possible with kinds-only classes.
- *Equality, printing, hashing:* through `kind(i)` and typed getters: no boxing for J/D/I; a
  virtual call per slot instead of an `aaload`. Equality must not compare classes (a generic
  fallback and a typed object of the same value must be equal).
- *Determinism:* the class set is a function of the module (signatures sorted), names derive from
  signatures, so JVM_CGEN_007 holds.
- Cost: Cons/Tuple classes are per program too, so kernels building tuples and cons need the
  registry on hot paths.

### (B) One class per monomorphic type / constructor

- Needs type identity at every site; the MLIR has none (construct has a constructor *name*, project
  has nothing; the type table is partial and not linked to sites). The compiler would emit a type
  key on every construct and project op.
- 1,804+ classes for the compiler (13x scheme A), 438 record classes where 75 suffice.
- Kernels cannot build values of a type they do not know (Json decoders, `Maybe Int` from
  `String.toInt`, Regex, Http): they would need a type-keyed registry and type ids passed in, i.e. a
  kernel ABI change. `instanceof`-based case dispatch saves a field read at most.
- Rejected.

### (C) Hybrid -- recommended

- **Fixed in the runtime:** `Cons` + `ConsL/ConsJ/ConsD/ConsI` (4), `Tuple2` x 16, `Tuple3` x 64
  (84 classes, a few KB each). Kernels and `ListOps` build them directly by runtime class or with
  typed variants (`List.cons_Int` already exists), no registry on hot paths. `list_head` needs no
  attribute (its result type picks `ConsJ`); `list_tail` is `checkcast Cons; getfield tail`.
- **Generated per program:** records and constructors keyed by kind signature (121 classes for the
  compiler; median 2, max 25 per test), plus a fallback generic pair in the runtime; registry for
  kernels as in (A).
- **Compiler:** `layout` attribute (kinds of all slots) on `eco.project.record`, `.custom`,
  `.tuple2`, `.tuple3`, behind a JVM-profile switch, default off natively; verifier cross-checks
  the projected slot's kind.
- **Closures:** unchanged (`Object[]`). The measured 27.5% (compiler) and 66% (BenchListInt) of bytes
  in `Closure.apply` arrays argue for a *separate* phase on the calling convention (arity-specific
  entries `(Object,Object)Object`, no slot array on exact calls), which gives more than shapes for
  list-heavy code.
- **JsArray:** stays `Object[]` (JVM_REP_005). Arrays hold one kind, and the kernels' typed
  variants already know it (611 of 2,489 JsArray calls in the compiler, 2,216 of 11,060 in the
  corpus are `_Int/_Float/_Char`), so `long[]`/`double[]`/`int[]` is possible later. In the
  compiler profile the JsArray `Object[]` share (7.7%) is copy-on-write copying (`setImpl`), not
  boxing; `Long` is only 2.3% overall. Not worth it in this phase; revisit with an Array-heavy
  benchmark.
- **Java refactor:** 70 files, ~1,165 sites. (b) files (Printer, Structural, ValueHash, PortJson,
  Walker, AutoDecode, SeqDictTrie, Dynamic, HtmlWriter; 376 sites in the top 30) move to the
  accessor API mechanically; (c) (ListOps, List: 80 sites) get kind-specialised loops; (a) builders
  (515 sites in the top 30, most of the rest) switch from `new Custom(t, new Object[]{...})` to
  `Shapes.custom(t, ...)`, and (a) readers of primitive fields (Encoder, option tuples) to typed
  getters. `Closure.applied` (6) is untouched.
- Write down two invariants with the change: the JVM shape rule (classes by kind signature; kinds
  from runtime classes at every kernel construction) and "a `Long`/`Double`/`ElmChar` in an `Object`
  position has static type Int/Float/Char" (section 2), with a validating mode that counts guarded
  projection fallbacks.
