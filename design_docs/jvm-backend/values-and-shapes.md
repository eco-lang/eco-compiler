# JVM backend: values and heap shapes

How the JVM backend represents Elm values: the Java form of each value kind, the classes of records,
constructors, tuples and list cells, how the lowering and the Java runtime agree on those classes, how
runtime state and JsArrays hold primitives, and which boxes remain and why. Related:
[README.md](README.md), [lowering.md](lowering.md), [closures-and-calls.md](closures-and-calls.md),
[strings-bytes-lists.md](strings-bytes-lists.md), [kernels-and-platform.md](kernels-and-platform.md).
The native model is [../theory/value-representation.md](../theory/value-representation.md).

## 1. The value model

### 1.1 Two models instead of four

Natively a value has a logical, an SSA, an ABI and a heap form. The JVM has no tagged value words, so
the four collapse to two, neither inferred from the other (JVM_REP_001):

- **In a method and at calls**: Int is `long`, Float `double`, Char an `int` code point (as is an `i32`
  tag that never leaves SSA), `i1` an `int` 0/1, and `!eco.value` and every SSA aggregate type
  `Object`. The same raw types are the typed heap fields, closure captures, typed closure entry
  parameters, typed array elements and the bits of runtime state holders.
- **In an `Object` position** (a boxed slot, an `Object[]` element, a boxed closure entry, a kernel
  parameter typed `!eco.value`): Int is `java.lang.Long`, Float `java.lang.Double`, Char
  `eco.runtime.ElmChar`, Bool `Boolean.TRUE`/`FALSE`. A boxed `i32` is always a Char.

The lowering derives a value's JVM type only from its MLIR type (`JvmTypes`), boxes with
`Rt.boxInt/boxFloat/boxChar/boxBool` exactly where a value enters an `Object` position and unboxes with
`Rt.unbox*` (or `Closure.resultJ/D/C`) where it leaves one. An SSA aggregate is the heap object
itself: `eco.make.*` builds it and `eco.to_heap`/`from_heap` emit nothing.

### 1.2 Each value kind

| Elm value | Typed position (field, capture, array) | `Object` position |
|---|---|---|
| Int, Float, Char | `long`, `double`, `int` (`long[]`, `double[]`, `int[]`) | `Long`, `Double`, `ElmChar` (shared below 256) |
| Bool | never typed | `Boolean.TRUE`/`FALSE` only (JVM_REP_003) |
| `()`, `{}`, `[]`, `Nothing`, `""` | - | `Empty.INSTANCE` (JVM_REP_002) |
| String | - | `EStr` or `ERope`, never `java.lang.String` ([strings-bytes-lists.md](strings-bytes-lists.md)) |
| List | - | `Cons<x>` cell or chunk view (§2.7) |
| Tuple | - | fixed `Tuple2xy`, `Tuple3xyz` |
| Record, constructor with fields | - | fixed class (1 to 3 slots), program class (4 to 125), generic (wider) |
| Nullary constructor | - | `NullCons.of(tag)`, interned per tag |
| Function | - | a `Closure` subclass ([closures-and-calls.md](closures-and-calls.md)) |
| JsArray | - | `long[]`, `double[]`, `int[]` or `Object[]` (§7) |

`Maybe` and `Result` are ordinary constructors: the profile switches off `eraseWrappers`,
`eraseUnboxed`, `nullableMaybe`, `nullableUser` and `taggedUnions`, so `Just 5` is a `CustomJ` with tag
0, `Nothing` is `Empty`, and `type Id = Id Int` is a one-field `CustomJ`.

Kernel values are boxed-kind objects of kernel classes or reserved-tag constructors: `ElmBytes`
(JVM_REP_007), `Hashed`, Json values (tags 0xFFF0 to 0xFFF5, JVM_REP_008), `Dynamic` (0xFFFA), the
Regex handle (a `CustomJJJ`), tasks. The runtime names no kernel class; kernels extend equality and
printing only through hooks (JVM_REP_006).

### 1.3 Where the JVM deliberately differs from native

- **No embedded constants.** Native constant words become singletons whose identity is their value:
  `Empty.INSTANCE`, the two `Boolean`s, interned `NullCons`. As natively, a Bool is never unboxed in a
  field.
- **Kinds live in classes, not headers.** The collector needs no per-field kinds, and a field's kind is
  its Java type, so a layout becomes a class (§2). Typed constructors impose a width limit (§2.6).
- **Runtime state is a `long` plus a kind** (§6), and **arrays are Java arrays of their kind** (§7).
- **The box bound is relative**: four causes rooted in JVM limits and the generic PAP are allowed, every
  other box is forbidden, where natively the bound is absolute (REP_BOX_002; §8).

`Rt.getTag` gives native's numbers: a `Custom` or `NullCons` its tag, `TRUE` 1, `FALSE` 0, `Empty`
0xFFFD, a `Cons` 1, else 0. It tests the final `GenericCustom` before the abstract `Custom`, because
`instanceof` of an abstract class costs a supertype-display load. A nullary constructor is never a
`Custom`: `Rt.custom` asserts a field and the lowering rejects an operand-less construct.

## 2. Heap shape classes

### 2.1 Kinds, letters and layout keys

| Kind (`Shapes.KIND_*`) | Letter | Field type | Boxed form |
|---|---|---|---|
| 0 boxed (Bool included) | O | `Object` | itself |
| 1 Int | J | `long` | `Long.valueOf` |
| 2 Float | D | `double` | `Double.valueOf` |
| 3 Char | C | `int` code point | `ElmChar.of` |

These are native's slot kinds (`slot_kinds`, `Types.elm`). A **layout key** is a prefix and one letter
per slot: `R:` for a record in `computeRecordLayout` order (unboxed fields first, then boxed, each group
by name, so `[JDC]*O*`; `{x : Int, y : Int, vx : Float, name : String}` is `R:JJDO`), `C:` for a
constructor in declaration order. The tag is not part of the key (`Just 5`, `Ok 5`, `Err 5` are all
`C:J`), and record types with the same kinds share a class. `T2:`, `T3:`, `L:` name tuples and cells for
diagnostics only (`Shapes.layoutKeyOf`). A class name is `Record`/`Custom` plus the letters run-length
encoded, a count after each run of two or more: `R:JJDO` is `RecordJ2DO`, `C:OJJOO` `CustomOJ2O2`.

### 2.2 Three tiers

| Tier | Classes | Built by |
|---|---|---|
| Fixed, `eco/runtime/shape/` | `Cons<x>`, `Chunk<x>`, 16 `Tuple2xy`, 64 `Tuple3xyz`, records and constructors of 1 to 3 slots (84 + 84), three wider kernel layouts | compiled code and kernels |
| Generated, `eco/program/shapes/` | one `Record<RLE>`/`Custom<RLE>` per layout of 4 to 125 slots the module uses | compiled code; kernels via the registry |
| Generic | `GenericRecord`, `GenericCustom` over a boxed `Object[]` | wide layouts; the factory's fallback |

The split follows from who can name a class. A kernel cannot name a class only the program has, so every
layout kernels commonly build while holding a primitive has a fixed class; the open-ended set of wider
program layouts is generated and registered (JVM_REP_004, JVM_SHAPE_003, JVM_SHAPE_005).

### 2.3 The bases and the accessor API

The abstract bases are `eco.runtime.Record`, `Custom` (with `public final int tag`), `Tuple2`, `Tuple3`
and `Cons`. The first four implement `eco.runtime.Shape` (`arity()`, `kind(i)`, `get(i)`,
`getLong/getDouble/getChar(i)`); `Cons` has `head()`, `headKind()`, `headLong/headDouble/headChar()`,
the final `tail()`, `withTail(newTail)` and `chunk()`. For every class of one value: `kind(i)` is the
constant layout kind (a generic class answers `Shapes.kindOf(value)`); `get(i)` boxes a typed slot; a
typed getter on a slot of another kind throws `ClassCastException`, an index out of range
`IndexOutOfBoundsException`; `equals`, `hashCode` and `toString` are never overridden (§9).

**Generic walkers read shapes only through this API (JVM_SHAPE_004)**: the printer, equality, ordering,
hashing, port and flags codecs, Json.Auto, Dynamic and every kernel. They work by kind, never by class,
so a generic and a typed instance of one value give the same output byte for byte, and a walker that
would box asks `kind(i)` and calls the typed getter.

### 2.4 The generated class contract

A generated class extends `Record` or `Custom`, is final (unless hash-slotted, §2.6), and has exactly:
`public final` fields `f0..f<n-1>` of the slots' types; a constructor taking the slots typed in order
(a constructor's tag first); `static create(Object[])` / `create(int, Object[])`, which unboxes into the
constructor for the registry; `arity()`; `kind(i)` and `get(i)` as `tableswitch`es; and
`getLong/getDouble/getChar(i)` only for a layout with a slot of that kind, defaulting to the base. No
`equals`, `hashCode`, `toString` or static state. Compiled code never calls the accessors on a narrow
layout; it reads the fields. `EcoToJvmShapes.cpp` `emitShapeClass` emits it; the hand-written classes in
`test/jvm/selftest/eco/program/shapes/support/` are the contract in Java, and
`test/jvm/selftest/eco/runtime/ShapeClassesTest.java` runs every walker over them.

### 2.5 The fixed classes

`runtime/jvm/src/eco/runtime/shape/` is generated by `runtime/jvm/tools/gen_shapes.py` (checked in;
`--check` fails on a stale or extra file): cells `ConsO/J/D/C` (field `head`, the tail in the base),
chunk views `ChunkO/J/D/C` (§2.7), pairs and triples (fields `a`, `b`, `c`), the 168 small record and
constructor classes, and `RecordJ2O2` (Regex `Match`), `RecordJO3` (Http `Metadata`) and `CustomJ2O2`
(elm/core `Array`), which only the typed factories build when the program has no class of its own. The
small record and constructor classes have exactly a generated class's members, and the lowering names
them through the same `shapeClass` function. Record, tuple and view classes are final; constructor
classes are not, so a hash-slotted subclass can extend them, and cell classes are not, because views
extend them. `eco.runtime.shape.Families` picks a member from the runtime classes of boxed values by a
static switch over the layout code, with no registry lookup.

### 2.6 Wide layouts and hash-slotted subclasses

A typed constructor takes `1 (this) + 1 (tag) + Σ(2 for J/D, 1 for O/C)` parameter slots, and the JVM
allows 255. `Shapes.MAX_TYPED_ARITY = 125` (`MaxTypedArity`) keeps every narrow layout within it
whatever its kinds (2 + 2·125 = 252), so the lowering's rule needs only the key: **more than 125 slots is
wide.** A wide layout has no class and cannot be registered; it is built with `Rt.record`/`Rt.custom`
from boxed slots as a `GenericRecord`/`GenericCustom` and read through the base accessors (box cause
W1/W2, §8.2). Records of up to 2,047 and constructors of up to 2,040 fields work this way.

A constructor built with `hash_slot` is an instance of `eco/program/shapes/Custom<RLE>$H`, a subclass
of its layout class adding one `int hashSlot` (`eco.runtime.HashSlot`); typed sites still cast to the
layout class. Records are never slotted (JVM_HASH_002; [strings-bytes-lists.md](strings-bytes-lists.md)).

### 2.7 List cells and chunk views

A list node is a `Cons<x>` cell or `Empty`. `Cons.tail` is a non-final field of the base so that the
runtime's forward builders can link a cell they just made before returning the list (`Cons.linkTail`,
package-private; JVM_REP_010). A node may also be a chunk view `Chunk<x> extends Cons<x>` over the run
`a[off, end)` of an immutable typed backing followed by `next`; its head is the inherited field and its
tail field is **null while the run continues**, so every reader goes through the final `Cons.tail()`
(JVM_LIST_003). No code may test a node's exact class, and chunk boundaries are never observable
(JVM_LIST_004). The list algorithms are in [strings-bytes-lists.md](strings-bytes-lists.md).

## 3. How the lowering picks a shape

`runtime/src/codegen/jvm/EcoToJvmShapes.{h,cpp}` names, collects, emits and registers classes;
`EcoToJvmHeap.cpp` lowers construction, projection, constants and tags.

### 3.1 Construction and projection

A construct's layout is the letters of its operand types (`operandLetters`; an `i1` operand is a boxed
Bool, O), equal to its verified `slot_kinds`/`unboxed_bitmap`. A projection natively carries only an
index and a result type, but the compiler knows the whole layout at every projection site, so under the
JVM profile (`projectionLayouts`) it attaches `layout`, the kinds of every slot, to `eco.project.record`,
`.custom`, `.tuple2` and `.tuple3`, verified against the result type and absent from native MLIR
(JVM_CGEN_009). The backend never reconstructs a layout.

| Op | Bytecode |
|---|---|
| narrow record/custom construct | `new C; dup; [tag;] <typed slots>; invokespecial <init>`, `C` = `shapeClass(...)`: `eco/runtime/shape/` for 1 to 3 slots, else `eco/program/shapes/`; the `$H` class with `hash_slot` |
| wide record/custom construct | `Rt.record`/`Rt.custom` over an `Object[]` of boxed slots |
| tuple, `eco.make.tuple*`, list construct | `new Tuple2xy` / `Tuple3xyz` / `Cons<x>` with typed slots |
| record/custom/tuple projection with `layout` | `checkcast C; getfield f<i>` (`a`/`b`/`c` for tuples) |
| wide projection, or no `layout` | `checkcast` base; `invokevirtual get/getLong/getDouble/getChar(i)` by the slot's (or result's) kind |
| `list_head` | `checkcast Cons<x>; getfield head` (x from the result type) |
| `list_tail` | `invokevirtual Cons.tail()`; nothing when unused |

A projection without `layout` occurs only in hand-written fixtures.

### 3.2 Collecting and registering layouts

Before any function is converted, `collectLayoutKeys` gathers every key of 4 to 125 slots: construct
sites, projection `layout`s (so a layout the program only reads, built by a kernel, has its class), and
every record and constructor layout the module's `eco.type_table` names (Int, Float, Char fields J, D,
C, all else O). The last source exists for kernels that build values from the table (flags, ports,
Json.Auto), such as the `Dict String Int` node `C:OOJOO` of a flags record that no code constructs.
Classes are emitted in key order (deterministic jars, JVM_CGEN_007), and the main class's `<clinit>`
registers each, before anything else that can build a shape:

```
ldc "R:JJDO"
ldc MethodHandle REF_invokeStatic eco/program/shapes/RecordJ2DO.create:([Ljava/lang/Object;)Ljava/lang/Object;
invokestatic eco/runtime/Shapes.register:(Ljava/lang/String;Ljava/lang/invoke/MethodHandle;)V
```

`register` validates the key and handle type. Programs never register a key of 1 to 3 slots; `register`
still accepts one (older jars, tests), and that registration then wins over the fixed class, because
such a program's typed sites cast to its own class.

### 3.3 Tags and what generated code may reference

`eco.get_tag` is `Rt.getTag`, except where every use compares with 0xFFFD (then `x == Empty.INSTANCE`)
or with 1 on a value proven a list (then `x instanceof Cons`) (JVM_CGEN_011); typed equality methods read
`Custom.tag` by `getfield` behind their own `instanceof` (JVM_EQ_002). Generated code never references
`GenericRecord`, `GenericCustom`, `Families` or a fixed class's `create`. **Typed sites are strict
(F7):** no `instanceof`-guarded slow path; a `ClassCastException` there is a soundness bug.

## 4. Building shapes in Java, and why typed sites are sound

### 4.1 Shape by runtime class (JVM_SHAPE_001)

Every Java construction of a record, constructor, tuple or cell goes through `eco.runtime.Shapes` (or
the `Rt` delegators), which picks the class from the **runtime classes of the slot values**
(`Shapes.kindOf`: `Long` J, `Double` D, `ElmChar` C, else O): for records and constructors the
registered class of the layout, else for 1 to 3 slots the fixed class, else the generic class, which no
typed site casts because the program has none for that layout (F9); for tuples and cells always the
family member. No Java code outside the shape classes, `Shapes` and `Rt` names a shape constructor or
field.

Lookup cost falls on kernels only. A layout of up to 31 slots is keyed by a `long` (a 1 bit, then two
bits per kind) computed without allocating, in an open-addressing table, and built by `invokeExact` of
its `create`; wider keys are `String`s, built only if a registered key is that wide.
`-Deco.shapes.stats=true` counts generic objects built while classes are registered
(`Shapes.fallbackCounts`). Registration is `synchronized` and publishes immutable tables with `final`
fields (JLS 17.5); since it all happens in `<clinit>` before any Elm code or kernel thread, every lookup
on any thread sees the full registry.

### 4.2 Typed factories and `SlotRow` (JVM_SHAPE_005)

A kernel holding a primitive builds through a factory named by its layout letters, so no overload
resolution between `long`, `int` and `Object` can pick a boxing form: `Shapes.tuple2JJ/JD/JO/OJ/OD/CO`,
`tuple3JJJ/JJO/JOJ/JOO/OOJ`, `customJ/D/C/JO/DO/OJ/OD/OC/JJ/JD/JC/JJJ/JJOO`, `recordJJ/JO/JJOO/JOOO`,
`customOfSlot`/`customOfSlotAnd` (a slot copied in its kind, e.g. `Just` of a decoded value),
`Shapes.cons(long|double, tail)`, `consChar`, and `Cons.withTail`. Each honours a registration of its
layout. A kernel that learns kinds at run time (flags, ports, Json.Auto, Dynamic) fills an
`eco.runtime.SlotRow` (kinds, refs, raw bits) and calls `Shapes.record/custom/tuple(SlotRow)`, which
adapts the layout's typed constructor once per layout and boxes only for a layout with no class.

### 4.3 Boxes only for primitives (JVM_SHAPE_002)

A typed site casts to the class of its static layout, so a kernel-built value must hold in each slot a
value whose runtime class gives the static kind. JVM_SHAPE_002, the JVM analogue of HEAP_046 and
MONO_028, makes runtime classes agree with static types: **a `Long`, `Double` or `ElmChar` in an
`Object` position only ever stands for a value of static type Int, Float or Char, and such a value,
boxed, is only ever one of those three** (never `Integer`, `Character`, `Short`, `Byte` or `Float`).
Bool is only the two `Boolean`s; `()`, `{}`, `[]`, `Nothing`, `""` only `Empty`. In compiled code it
follows from MONO_028/029: an Int never flows through an erased variable, and every view of a value has
a layout-equal type. For a registered layout the factory never builds the generic class, so generic and
typed instances of one layout meet only in walkers, which are indifferent; a violation shows as a
`ClassCastException` at a typed site.

### 4.4 The F7 construction-site review

Before the switch to typed classes, three reviewers traced every construction call in `runtime/jvm/src`
and `<lib>-kernel/jvm/src` (and file-local wrappers such as `ok`, `just`, `pair`) to the Java classes of its
slots and the Elm static type of the value built. The tables, one row per site with its evidence, are
in three construction-site reviews (F7: elm kernels and runtime; json, Dynamic and platform; io and eco/system). Of
210 sites none was a bug. Sites were OK-proven against source, OK-internal (values compiled code never
projects with a static layout, such as Json forms, Dynamic, Cmd/Sub bags, read only through accessors)
or OK-likely (the `Rt.*` delegators, which pass what generated code gives them). Caveats that still
hold: AutoDecode and Dynamic treat the wrapper, nullable and tagged type-table kinds as ordinary
customs, right only while the profile switches those passes off; and eco/system's
`SystemManager.subMap` rebuilds a kernel-internal `MySub` with the message in its own kind where the
declared slot type is a variable (`eco/System.java`), read only by the Java manager.

### 4.5 Guards

`test/scripts/check-jvm-shape-access.sh` scans the constant pools of the runtime, kernels and tests and
fails on a shape field or constructor reference outside the shape classes, `Shapes`, `Rt` and the
test's contract classes. `test/scripts/check-jvm-chunk-views.sh` forbids exact-class tests of cell and
view classes, views built outside `Shapes`, and `getfield` of the tail in program jars.
`ShapeClassesTest` checks all 168 small layouts against the generic class, `KernelShapesTest` the
kernel sites against their boxed builds; every E2E program exercises the typed sites.

## 5. Research and rejected alternatives

### 5.1 Per-layout classes (research3)

Until phase 3 every heap field was boxed in generic classes (master plan D4). The phase-3 shapes research (RA-shapes)
established: projections did not carry their layout, but every emitter computed it, so one verified
attribute per op was cheap; a layout is a pure function of the mono type (REP_HEAP_001) and views are
layout-equal (MONO_029), so a class named by kinds is the same at every site of a type; no compiled
primitive box reached a construct, so kinds from runtime classes equal the static layout; distinct
layouts are few; and an accessor API let the generic walkers move first without behaviour change.
Options:

- **(A) a class per layout signature, per program, for every family**: kernels would need the registry on
  hot paths even for tuples and cells.
- **(B) a class per monomorphic type or constructor**, rejected: the MLIR carries no type identity at
  sites, it multiplies classes by an order of magnitude with no gain in field access, and kernels could
  not build values of types they do not know (Json decoders, `String.toInt`, Regex, Http) without a
  type-keyed registry and a kernel ABI change.
- **(C) the hybrid, chosen**: fixed families for cells, pairs and triples, per-program classes keyed by
  kinds for records and constructors, a registry, and the `layout` attribute (master plan F5, F6, F8, F9).

RA-shapes recommended an `instanceof`-guarded projection with an accessor slow path as a safety net. **It
was rejected** for strict sites (F7): a guard hides a soundness bug behind a silent slow path, a
`ClassCastException` is loud, and the E2E suite and bootstrap are the net. The review of §4.4 and
JVM_SHAPE_002 replaced it. Closures and JsArrays stayed on `Object[]` for that phase (F10) and were redone
in phase 4.

### 5.2 Later amendments

- **Fixed small classes (phase 4, G9).** The phase-4 boxing research (RB-boxing) §4b found that kernels
  holding primitives (`Just` of an Int, Json numbers, `Posix`) could not name a program class and went
  through the boxed factory. Of typed tuple and cell factories, fixed classes for all layouts of at most
  three slots (which cover most program uses), and exactly-typed `MethodHandle`s cached per layout in
  kernels, the first two were done; the third was rejected as more moving parts with a boxing fallback
  for unregistered layouts. The three wider kernel layouts got fixed classes too.
- **Type-table layouts (phase 4)**: §3.2's third source, after a flags `Dict String Int` fell back to a
  boxed generic object.
- **Hash slots (phase 5)** made constructor classes non-final; **forward builders and chunk views
  (phase 6)** made the tail field and the cell classes non-final.
- **The flip (phase 3 sub-plan 08)** switched every construct and projection in one commit and deleted
  the bases' TRANSITIONAL boxed fields (`Record.fields`, `Tuple2.a/b`, `Cons.head`, ...), the
  `GenericCons`/`GenericTuple2/3` classes and the `-Deco.shapes.families` switch that had let programs
  run on family cells and tuples before it.

## 6. Runtime state holders

Runtime state that may hold an Int, Float or Char keeps it raw with its kind, as natively (HEAP_046,
HEAP_089, HEAP_092, PLAT_MSG_001): a `long` (the Int, the Float's bits, the Char's code point) beside a
kind and an `Object` for anything else (JVM_REP_009). Kinds come from values and from
`Closure.resultKind`, never from reflection; a kernel calls the typed entry of the kinds it holds.

| Holder | JVM representation |
|---|---|
| A value in flight (message, model, port payload, MVar content) | `eco.runtime.platform.KSlot` (`kind`, `ref`, `bits`): `applyTo` calls the entry of the value's kind, `applyTo2` that of both kinds, `mapBy` maps in place by the closure's result kind |
| Task payload | `Task.kind` with `bits` or `ref`; `Scheduler.succeed_Int/_Float/_Char`, `fail_*` build it raw; the scheduler applies `andThen`/`onError` by kind; continuations are `TaskManager.SlotCallback` |
| Model, messages, taggers | `Effects.model` is a `KSlot`, `update` applied by `msg.applyTo2(update, model)`; `Router.sendToApp(KSlot)`; tagger chains `KSlot.compose` / `Effects.TaggerChain` |
| Flags, ports | `Flags.makeSlot`; a primitive port leaf is `CustomOJ/OD/OC`, `PortListener.onInt/onFloat/onChar`, `Ports.sendInt/...`; `PortJson` numbers unboxed; composites through `SlotRow` |
| MVar contents, stream queues | `KSlot`s; readers resumed with a Task of the value's kind |
| `Hashed`, `Dynamic` | `Hashed` fields `hash`, `kind`, `ref`, `bits`; Dynamic's payload slot in its kind, walker slots (ref, type, kind, bits) |
| Printing raw values, `List.sortBy` keys | `Printer.toStringTypedSlotRaw`, `Rt.dbg2J/D/C`; sort keys in a typed array by the callback's `resultKind` |
| 3+-argument callback arguments | boxed in `ApplyArgs.boxJ/D/C` only (cause K3, §8.2) |

A `KSlot` or `SlotRow` is an allocation where natively a slot is two words, but not a box: it holds any
kind, is never an Elm value, and replaces at least one box. research4 tied the per-effect holders to
the closure redesign, which had to deliver payloads to typed continuations anyway; they landed in
phase 4 after it.

## 7. JsArray by element kind

A JsArray is a raw Java array whose class is its element kind (JVM_REP_005; phase 4 G10): `long[]`,
`double[]`, `int[]` code points, or `Object[]` for everything else. The kind is **canonical, as natively
(HEAP_046)**: Ints are always in a `long[]`, and an `Object[]` JsArray never holds a `Long`, `Double`,
`ElmChar` or `null`. The empty array is one shared zero-length `Object[]` (`JsArrays.empty()`, never
`Empty`), so an array born empty has no kind until its first element, as natively; readers treat any
zero-length array as empty. In elm/core's `Array` (the fixed class `CustomJ2O2`) the tree is always an
`Object[]` of nodes and only leaves and tail hold elements.

An array's kind is decided (1) by a typed variant the compiler selects (`push_Int`, `map_Float`,
`initialize_Int_Char`, ...), (2) for an unsuffixed form by the value or the first result
(`JsArrays.Builder`), or (3) for an operation on arrays by its input (`appendN`: the operand contributing
elements). A value of another class (impossible when well-typed) degrades the result to `Object[]`. An
array is never written after it is returned. Callback operations are inline templates over the typed
array (JVM_ARRAY_001, [lowering.md](lowering.md)).

Only `eco.runtime.JsArrays` and the kernel `eco.kernel.elm.JsArray` test or cast a value to an array
class. `JsArrays` gives kinds, typed reads without boxing (`getLong/getDouble/getChar`, raw views), a
boxing `get` for cold walkers, `primitiveElementsEqual` and canonical producers; `-Deco.arrays.check=true`
verifies every produced array. Field arrays, closure argument arrays and work arrays are `Object[]` too
but never Elm values; the one risk, `Shapes.custom(int, Object...)` spreading a lone `Object[]`, cannot
reach a JsArray because producers return `Object`, and `test/scripts/check-jvm-array-access.sh` fails on
array casts or tests elsewhere. A tensor's element array (`ElmTensor.data`, HEAP_099) is a
`double[]`/`long[]`/`int[]`/... too, but it is the private storage of an `ElmTensor`, never an Elm value: the
guard allow-lists only `ElmTensor`'s typed views (`f64()`, `i64()`, `i32()`) and the `Tensor` kernel's
dtype-dispatched storage primitives, and every other tensor reader (linear-algebra's `MJS`, the printer,
`ValueHash`) goes through them.

research4 (§4a) weighed raw arrays against final wrappers `ArrJ/D/C/O` and a mix. Wrappers would make
the kind a class test no internal `Object[]` could pass, but add an object and an indirection per array
and were measurably slower on `get` and `push`. The risk they would remove was not found: every array
test of an Elm value goes through `JsArrays`, and the guard keeps it so. So raw arrays.

## 8. The boxing policy

### 8.1 The rule and how boxes were removed

A primitive is boxed only in an `Object` position (JVM_REP_001), and only as a `Long`, `Double` or
`ElmChar` (JVM_SHAPE_002). The goal is native's (REP_BOX_002); the JVM keeps a short allow-list that only
shrinks, and what remains is measured by the census (§8.4).

The phase-4 boxing research (RB-boxing) mapped native's mechanisms to the JVM: typed kernel variants
and twins taking primitives raw ([closures-and-calls.md](closures-and-calls.md)); templates instead of
kernel calls (first off in the profile, now list, array and string templates and `hashIntrinsic` are
on); typed closure entries; a `long` plus a kind for state (§6); canonical kinds in cells and arrays;
and a census with a hard mode. It verified that erased variables cost nothing (no compiled primitive
box at a join, return, direct call, global or heap slot) and ranked the causes: closure application,
kernels boxing in Java (a Bytes read autoboxing two `long`s into a tuple factory was the largest single
site), Json numbers and `Map<Long, ...>` tables, the disabled templates. Phase 4 and later removed them
all: typed factories, fixed small classes, `Rt.dbg2J/D/C`, primitive-keyed tables (`LongMap`,
`StringLongMap`, ...), kind-carrying Json decoding, templates, typed arrays, typed closures, state
holders.

### 8.2 Allowed causes

Four run-time causes are allowed (JVM_TEST_005). The machine-read list, with evidence and removal route
per cause, is [test/jvm/box-allowlist.md](../../test/jvm/box-allowlist.md).

- **W1/W2, wider than the JVM allows**: a record or constructor of more than 125 slots (§2.6) boxes its
  primitive fields when built and unboxes when read; a function of more than 255 parameter slots takes
  one `Object[]` (JVM_CGEN_004). Parallel arrays per kind would remove it, but no real program has such a
  layout and it would add a second wide path to the printer, equality and hashing.
- **W3, the array convention**: a closure stage of more than eight parameters has no typed entry, so its
  arguments travel boxed in one `Object[]` (`Closure.apply`, `sat`), also when reached through a generic
  `Pap` or a guarded program-entry site whose receiver is one. Same remedy, same reason not to.
- **U1, under-application through a typed entry**: a typed entry given fewer arguments than the stage
  takes builds a generic `Pap`, which holds them boxed (`Closure.holdJ/D/C`). Natively the PAP keeps them
  unboxed; a generic PAP with typed held slots and typed tails would fix it. A known gap.
- **K3, kernels applying a callback of three or more arguments** (Json `map3..map8`,
  `List.map3..map5`): typed entries exist for one and two arguments, since three would need 64 signatures
  per result kind in every closure class. A raw-bits apply convention (a `long[]` and a kind mask) would
  remove it.

### 8.3 Examined and not allowed

An erased type variable (an Int never flows through one, so allowing it would only hide a regression);
`Debug.log`/`toString` of a primitive (typed `Rt.dbg2J/D/C` and raw printer reads); walkers using `get(i)`
(they ask `kind(i)`, as native's FORBID_LAYOUT_001 requires); port and flags codecs, Java-internal
tables and every state holder (§6); the host API `PortHost`, a documented boxed contract natively
(REP_BOX_001) but with no box observed, so not listed.

Generated code keeps box and unbox instructions on generic paths that the run-time list need not
allow: closure classes' boxed entries `call<N>`/`sat`, entry choice at sites with no typed entry, a
template reading a generic `Pap`'s capture, shape classes' `get(i)` and `create`, and two dead unboxes of
a constant `Nothing`. `test/scripts/jvm-box-census-static.py` counts them by cause in the compiler's and
the corpus's jvm-dialect output and fails on a cause outside the allow-list's static block.

### 8.4 Census and forbid mode

The census is the Java agent `test/jvm/tools/boxcensus` (target `jvm-box-census`; its README lists options
and causes). research4 had proposed counting inside `Rt.box*` and a `Box` class; an agent changes
nothing in the tree or the output and sees every box by construction: it rewrites each class under
`eco/` as it loads and counts every `Long.valueOf`, `Double.valueOf`, `ElmChar.of`, `Rt.box*`,
`new Long` and `new Double` (autoboxing included) by site, with a cause decided by rule.

- A `-- BOXES: n` E2E test runs under the agent and fails above `n` boxes outside the allow-list
  (`-- XFAIL-BOXES:` as natively); natively the bound counts every box, the documented difference.
- Forbid mode (`run-jvm-e2e.js --box-forbid`, the agent's `forbid` option, target `jvm-e2e-forbid` over
  the e2e and stress tiers) throws on the first box of a cause not on the list.

## 9. Equality, ordering, hashing and printing over shapes

These depend on the representation only in that they must ignore it (details of strings and hashing:
[strings-bytes-lists.md](strings-bytes-lists.md)).

- **By kind, never by class**: generic and typed instances of one value, slotted and unslotted
  constructors, and cells and chunk views of any split are equal, order equal, hash equal and print the
  same (JVM_SHAPE_004, JVM_LIST_004; `ShapeClassesTest`, `ChunkEquivTest`).
- **Typed slots raw**: `Structural.equal`/`cmp` compare a pair of one kind with `getLong`,
  `getDouble` (IEEE `==`: NaN unequal, as for boxed `Double`s) or `getChar`, cells by `headKind`, one
  slot loop per family (JVM_EQ_001); typed equality methods specialise by type (JVM_EQ_002).
  `ValueHash` hashes a typed slot as native's kInt/kFloat/kChar, equal to the boxed value's hash.
- **Printing** uses `kind(i)` for shape checks and `get(i)` for output (it allocates anyway).
- **Constants** compare by identity, which is their value; `Empty`'s five meanings are told apart by
  static type only.
- **Hot Java loops** may add monomorphic fast paths (`p instanceof ConsJ c`, which a view also passes).
