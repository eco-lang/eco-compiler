---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 08: shape classes in the lowering

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F5, F6, F7, F9, F11). Needs 01, 06,
07. Contract: `design_docs/jvm-backend/values-and-shapes.md §2`.

## Work

1. Collect the layouts of the module: every `eco.construct.record/custom` (kinds from operand
   types) and every projection's `layout`. A projection of the four kinds without `layout` is a
   lowering error.
2. Emit one `jvm.class` per record layout and per constructor layout under
   `eco/program/shapes/`, with typed fields, constructor, accessor methods; register them from
   the program's class initialiser. Deterministic naming from the layout key.
3. Conversion patterns: construct → `new` + typed constructor (no boxing of Int, Float, Char);
   projection → `checkcast` + `getfield` at the field's type; tuples and cons → the runtime
   families by kind; `eco.get_tag` and constructor cases → the base's `tag` (or `instanceof`
   where that is the same test); list templates and `Rt` helpers that take or return shapes
   updated with the runtime owner.
4. Peepholes now pay: box/unbox pairs around fields disappear by construction; check none
   remain at typed sites (a fixture counts `Rt.box*` calls in a sample).
5. Kernel ABI is unchanged (kernels take `Object`); kernels build through `Shapes`.
6. Flip the runtime switch: the factory uses registered classes and the fixed families.

## Done when

All regression gates pass; a census over the compiler jar shows the generated classes (count,
fields by kind) and no generic record or constructor instantiated for a registered layout (a
debug counter in the factory, checked in a test run); output deterministic.

## As built (2026-12-12)

- **Decided in the conversion** (SSA form): `runtime/src/codegen/jvm/EcoToJvmShapes.{h,cpp}` collects
  the module's narrow layouts before any function is converted (every `eco.construct.record`,
  `eco.construct.custom`/`eco.make.custom` by operand types, every `eco.project.record/custom`
  `layout`), emits one `jvm.class` per key in key order after the program classes (fields `f<i>`,
  `<init>`, `create`, `arity`, `kind`, `get`, typed getters; design_docs/jvm-backend/values-and-shapes.md §2.4) and registers them first
  in Main's `<clinit>` (§5.3). `EcoToJvmHeap.cpp`: typed construct = `jvm.new` +
  `jvm.invokespecial_init` with the primitives unboxed; typed projection = `jvm.checkcast` +
  `jvm.getfield` at the slot's type; tuples and cells through the families (a cell's letter from the
  head projection's result type); `eco.project.list_tail` reads `Cons.tail`. The builder gained
  `newInit`, `superInit`, `putField`, `invokeSpecial`, `self()` and `setSuperName`.
- **Projection without `layout` (deviation from item 1):** not an error. It reads through the base
  accessor chosen by its result type (`get`/`getLong`/`getDouble`/`getChar`, `Tuple2/3` likewise),
  which is correct for any class; hand-written fixtures in `test/codegen` use it. Compiler output
  under the profile always has `layout` (`test/scripts/jvm-check-projection-layouts.sh`).
- **Wide layouts** (more than 125 slots): built through `Rt.record`/`Rt.custom` with boxed slots,
  projected through the base accessor of the layout's kind at the index (`test/jvm/lowering/
  shapes-wide.mlir`); WideRecord1100Test, WideCtor1100Test and WideClosureArity2047Test pass.
- **`eco.get_tag` stays `Rt.getTag`**: from eco alone an `!eco.value` operand may be a NullCons,
  Bool or Empty constant, so `checkcast Custom; getfield tag` is not provably valid at any site the
  op context identifies; not changed (design_docs/jvm-backend/values-and-shapes.md §3.1 allows either).
- **List helpers:** generated code no longer calls `Rt.cons`/`tuple2`/`tuple3` (construct.list and
  tuples build the family member directly).
- **Typed list templates (follow-up ruling, BenchListInt):** a template that names its `callee` is
  expanded inline as natively (`EcoToJvmList.cpp` `lowerListDirect`): a loop over the cells reading
  each head at its `in_kinds` slot kind (`checkcast Cons<x>; getfield head`; boxed elements through
  `Cons.head()`), a direct `invokestatic` of the callee (captures first, every value at its JVM type)
  and, for a list result, a typed `eco.runtime.ListBuilder` (`addJ/addD/addC/addO`, `buildJ...`, which
  makes the cells back to front through `Shapes`). map, indexed_map, map2..map5, filter, foldl, foldr
  (heads collected in a ListBuilder, then called last to first with `getJ` etc.), any, all (stop at
  the first True/False) and filter_map (whose kept payloads also go to a typed ListBuilder) follow
  ListOps's order and results exactly (`test/jvm/lowering/lists-direct.mlir` prints exactly what
  `lists.mlir` does; the eco-elm ListMapTemplate* order tests pass). The callback closure is not
  built when nothing else reads it. sort_with stays on `ListOps.sortWith` (the native merge sort's
  comparator sequence; generating it inline would be large), and templates without a callee (a
  closure value), or with a wide or multi-result callee, stay on the ListOps path.
- **Runtime hot loops (`ConsJ.head()` boxing):** measured, not guessed: after the change no
  `ConsJ.head`/`headLong` frame appears among the allocation sites of the compiler profile or the
  benchmarks (design_docs/jvm-backend/strings-bytes-lists.md §4), so no ListOps/Structural loop was changed.
- **Peepholes:** typed sites generate no box/unbox at all (`test/jvm/dialect/shapes.mlir` checks
  none in the `--emit=jvm-mlir` output of `test/jvm/lowering/shapes.mlir`). On the compiler (M1),
  generated `Rt.boxInt` calls fell from 45,318 to 7,702 and `Rt.unboxInt` from 34,119 to 5,903;
  the remaining boxes feed closure calls, joins/returns of `!eco.value`, kernel arguments, and
  boxed Bool slots.
- **The flip** (design_docs/jvm-backend/values-and-shapes.md §5.2): `gen_shapes.py` `TRANSITIONAL = False`, families regenerated; the
  TRANSITIONAL fields, `GenericCons/GenericTuple2/GenericTuple3`, `Shapes.FAMILIES` and the
  package-private base constructors deleted; `fields` moved into `GenericRecord`/`GenericCustom`;
  `ShapeClassesTest` and the guard's comments updated; `-Deco.shapes.stats=true` now reports at exit.
  Invariants: JVM_REP_004 rewritten, JVM_REP_001 adjusted, JVM_SHAPE_001/002 added.
- **Strictness:** no ClassCastException in any gate; no value needed two layouts.

Results: see design_docs/jvm-backend/README.md §6.3.

## Owner

The C++ track owner with the Java runtime owner on call.
