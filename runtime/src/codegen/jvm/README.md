# runtime/src/codegen/jvm — JVM backend, C++ side

Plans: `plans/jvm-backend-00-master.md` (D1, D6, D7), `plans/jvm-backend-04-classfile.md`
(this library), `plans/jvm-backend-05-lowering.md` (its consumer, `eco-jvmc`); phase 3:
`plans/jvm-phase3-00-master.md` (the `jvm` dialect, `dialect/README.md`, and the pipeline below:
sub-plans 03–06).

## The class-file library (`EcoJvmClassFile`)

Standard C++20 only: no MLIR, no LLVM, no exceptions. Namespace `eco::jvm`. Specification:
JVMS (Java SE 27) chapter 4; output is class-file major version 71 by default.

| File | Contents |
|---|---|
| `ClassFile.{h,cpp}` | `Status`, `Result<T>`, `Error`; `JType`, descriptor parsing; modified UTF-8; `ConstantPool`; `ClassWriter`; `MethodInfo`; `Acc::*` flags |
| `CodeBuilder.{h,cpp}` | `CodeBuilder` (one method body), `Local`, `Label`, `Cond`, `Op`, `ArrayElem`, `FrameEncoding` |
| `JarWriter.{h,cpp}` | `JarWriter` (deterministic stored jar, manifest), `crc32`, `writeFileAtomically`, `readStoredJar` (reads a STORED jar's entries, for runtime bundling) |

Link from a sibling target with `target_link_libraries(<tgt> PRIVATE EcoJvmClassFile)`; the
include directory is this one (`#include "CodeBuilder.h"`).

### Errors

Nothing aborts or throws on bad input. `ClassWriter::addField/addMethod` return `Status`;
`CodeBuilder::finish` and `ClassWriter::finish` return `Result`. Inside a method body, emit
functions return `void` and the **first** error is sticky: later calls are ignored and
`finish()` returns it. Every message names the class and method (`method P0.f(J)J at
instruction 12 (ladd): expected long on the operand stack, found int`), so the lowering can
prefix the MLIR function name and report it unchanged. The constant pool is sticky in the same
way: after an overflow every request returns index 0, and both the next builder that needs a
constant and `ClassWriter::finish` report `constant pool overflow`.

Documented limit errors (the caller partitions or splits):

* constant pool: indices 1..65534; `ConstantPool::slotsUsed()`/`slotsFree()` let a partitioner
  budget before it overflows;
* a `CONSTANT_Utf8` over 65,535 bytes of modified UTF-8 (`modifiedUtf8Length` lets the lowering
  split string literals first);
* more than 65,535 fields or methods; duplicate field or method name+descriptor;
* method code over 65,535 bytes (after relaxation): `method C.m(D)V: code is N bytes; the JVM
  limit is 65535 (split the method)`;
* more than 65,535 local slots, parameters over 255 slots.

### The method discipline (D6)

`CodeBuilder` supports exactly one way of using the JVM's type checker, and enforces it:

1. **Locals are declared, typed handles.** `newLocal(JType, ref_class = "java/lang/Object")`
   returns a `Local {index, slot, type}`; Long/Double take two slots. Parameters (and `this`)
   are the first locals: `param(i)`, `thisLocal()`. `load`/`store`/`iinc` pick the short
   (`xload_n`), normal or `wide` form, and check the type.
2. **Every local is initialised at entry, by the builder.** Locals can be declared at any point
   while lowering; at `finish()` the builder places a prologue at offset 0 storing `0`, `0L`,
   `0.0f`, `0.0` or `null` into every non-parameter local. The body is recorded as a list of
   items and laid out only at `finish()`, so the prologue's size never invalidates a branch
   offset, a switch's padding or a frame offset. The caller never writes the prologue.
3. **The operand stack is empty at every label and every branch.** `bind(label)` and every
   branch (`goTo`, `if*`, switches) with a non-empty stack is an error. So every branch target's
   frame is "all declared locals at their declared types, empty stack".
4. **Frames are written by the builder.** One frame per bound branch target, per instruction
   after an unconditional transfer that is reached by a later branch, per relaxed conditional's
   fall-through, and per unreachable code position. `FrameEncoding::Full` writes each as a
   `full_frame`; `FrameEncoding::Compact` (default) writes the first as `full_frame` and the rest
   as `same_frame`/`same_frame_extended`, which the verifier reads as the identical frame.
   Reference locals appear as their declared class; keep `java/lang/Object` unless every value
   stored is assignable to the narrower type. In an instance `<init>` (not of `Object`) the
   receiver is `uninitializedThis` until `invokeSpecial(..., "<init>", ...)` on it.
5. **Unreachable code is allowed.** After `goto`, a switch, a return or `athrow`, code that is
   not at a referenced label gets its own frame, so it verifies; a label bound there may still
   be targeted by a later backward branch.
6. **Control must not fall off the end**, and every referenced label must be bound: both are
   errors at `finish()`.

The builder models the operand stack's computational types (int, long, float, double,
reference, uninitialised from `new` / `uninitializedThis`), checks each instruction's
operands, and computes `max_stack` and `max_locals`.

### Instruction selection

* `iconst(i32)`: `iconst_<n>`, `bipush`, `sipush`, else `ldc`/`ldc_w` Integer.
* `lconst(i64)`: `lconst_0/1`; 16-bit values as `bipush`/`sipush` + `i2l` (no pool entry); else
  `ldc2_w`. `fconst`/`dconst`: `fconst_0/1/2`, `dconst_0/1` for those exact bit patterns (so
  `-0.0` is a pool constant), else `ldc`/`ldc_w`/`ldc2_w`.
* `ldcString`, `ldcClass`, `ldcMethodHandle(RefKind, owner, name, desc, is_interface)`,
  `ldcMethodType`: `ldc` when the pool index is ≤ 255, else `ldc_w`.
* Branches: `goTo`, `ifZero(Cond)`, `ifICmp(Cond)`, `ifACmp(Eq|Ne)`, `ifNull`, `ifNonNull`.
  Each is laid out short; one whose offset does not fit 16 bits becomes `goto_w`, or the
  inverted conditional over a `goto_w` (`if<!cond> +8; goto_w target`). Layout iterates to a
  fixed point (relaxed branches never shrink).
* Switches: `tableSwitch(low, targets, default)`, `lookupSwitch(cases, default)` (sorted for
  you; duplicate keys are an error), `intSwitch(cases, default)` picks one by javac's cost model.
  Padding is computed from the final offset.
* `op(Op)`: arithmetic, shifts, logic, conversions, `lcmp`/`fcmp*`/`dcmp*`, array loads and
  stores, `arraylength`, `nop`. `pop`, `pop2`, `dup`, `dup2`, `dupX1`, `swap`.
* `getStatic`/`putStatic`/`getField`/`putField`, `invokeStatic`/`invokeVirtual`/
  `invokeSpecial`/`invokeInterface` (descriptor-driven stack effects; `invokeinterface`'s count
  is computed; `MethodHandle.invokeExact` is an ordinary `invokeVirtual` with the call site's
  descriptor), `newObject`, `checkcast`, `instanceOf`, `anewarray`, `newArray(ArrayElem)`,
  `returnValue()` (picks the return by the method descriptor), `athrow`.

### Minimal example

```cpp
using namespace eco::jvm;
ClassWriter cw("eco/program/P0");
CodeBuilder cb(cw, Acc::Public | Acc::Static, "add", "(JJ)J");
Local r = cb.newLocal(JType::Long);
cb.load(cb.param(0)); cb.load(cb.param(1)); cb.op(Op::LAdd); cb.store(r);
cb.load(r); cb.returnValue();
Result<MethodInfo> m = cb.finish();
if (!m) return m.error();                 // "method eco/program/P0.add(JJ)J: ..."
if (Status s = cw.addMethod(std::move(*m)); !s) return s.error();
Result<std::vector<u8>> bytes = cw.finish();

JarWriter jar;
jar.setMainClass("eco/program/Main");
jar.setClassPath("eco-runtime.jar");       // optional
(void)jar.addClass(cw.thisClass(), std::move(*bytes));
Status w = jar.writeFile("out.jar");      // or jar.writeToDirectory("classes")
```

### Jars

`JarWriter` writes STORED entries only, `META-INF/MANIFEST.MF` first (always
`Manifest-Version: 1.0`, then attributes in the order set, CRLF, lines wrapped at 72 bytes),
then the entries sorted by name, every timestamp DOS 1980-01-01 00:00:00, sizes and CRC-32 in
the local headers (no data descriptors), no extra fields. Same input, same bytes. No ZIP64.
`writeToDirectory` writes the same entries as files for `java -cp <dir>`.

## The lowering and `eco-jvmc` (sub-plan 05)

`eco-jvmc <in.mlir> -o <out.jar> [--classes-dir d] [--main-class Name] [--emit-map f]
[--class-path cp] [--bundle-runtime eco-runtime.jar] [--kernel-twins F|none] [--method-stats] [--emit=…]` parses an
eco-dialect module (bytecode or text) with the eco, func, arith and scf dialects (verified), lowers
it through the pipeline below and writes a deterministic jar. Run it with
`java -Xverify:all -cp eco-runtime.jar:out.jar eco.program.Main`. Errors are
`eco-jvmc: <message> in @<function>`; every unsupported op, type or attribute is one (with the
profile switch that removes the op, where known), nothing is skipped. CMake targets: `EcoJvmDriverStatic`, a static library of everything
but `eco-jvmc.cpp` (EcoDialect, EcoJvmDialect, EcoJvmEmitter + MLIR IR/Parser/Func/Arith/SCF, no
LLVM lowering), which the unified
`eco` links whole-archive (`compiler/CMakeLists.txt` `eco_apply_unified_link`); and `eco-jvmc` over
it. Neither is in ALL.

The manifest is `Main-Class`, then `Class-Path` when one is given, and no `Enable-Native-Access`: the
kernels make no native calls (JVM_IO_003), so neither `java -jar` nor `-cp` needs a grant.
`--bundle-runtime` copies every entry of a STORED runtime jar (the `jvm-runtime` target builds
`eco-runtime.jar` with `jar --no-compress`) into the program jar, dropping its manifest and directory
entries; a compressed entry or a name the program already has is an error. The result is still
sorted and timestamped by `JarWriter`, so it is deterministic. `eco make --output=x.jar` runs this
path in every host (docs/jvm-backend.md, JVM_DRIVER_001).

| File | Contents |
|---|---|
| `eco-jvmc.cpp` | the tool: a thin main over `lowerFileToJar` |
| `EcoJvmDriver.{h,cpp}` | `JarJob`, `lowerFileToJar`: parse and verify a file, lower, write the jar (manifest Main-Class, Class-Path), bundle a stored runtime jar |
| `EcoJvmNativeAPI.cpp` | `eco_jvm_lower_to_jar` (`../EcoNativeAPI.h`), the in-process driver of `eco make --output=x.jar` in the unified `eco`; finds the runtime jar (`ECO_JVM_RUNTIME_JAR`, then `eco::config::resolveFile` of `jvm/eco-runtime.jar`) |
| `JvmConversion.{h,cpp}` | the pass `convert-eco-to-jvm` (eco module -> `jvm.class` ops, SSA form) |
| `EcoToJvmModule.{h,cpp}` | module level of the conversion: top-level ops, the symbol map, the closure plan, the classes in order (program classes, `Fn`, capture-layout classes, closure classes, typed PAP classes, shape classes, globals class `G`, main class) |
| `JvmSymbols.{h,cpp}` | symbol map: kernel binding, class partition, method names, wide functions, CAF fields |
| `EcoToJvmClosures.{h,cpp}` | the closure plan (`design_docs/jvm-backend/closures-and-calls.md`): closure keys and their classes `eco/program/fn/<symbol>`, capture-layout classes `eco/program/fn/caps/Caps<RLE>`, typed PAP classes `<K>~p<k>`, the program's typed entries in `eco/program/Fn`, each closure site's form (`planSite`, `planProject`), the traces through creations and partial applications, and the classes' emission |
| `JvmTypes.{h,cpp}` | `SsaKind` (D4), descriptors, runtime class names |
| `EcoToJvmFunction.{h,cpp}` | one function -> one SSA-form `jvm.method`: values, control flow (`eco.case`, `scf.while`, `scf.for`, `scf.if`, `eco.joinpoint`/`eco.jump`), globals, the `jvm.remat`/`jvm.sink` hints |
| `EcoToJvmScalar.cpp` | constants, `eco.int/float/char/bool.*`, `arith.*` |
| `EcoToJvmShapes.{h,cpp}` | heap shapes (`design_docs/jvm-backend/values-and-shapes.md §2`): slot letters, layout keys and class names, the module's layouts, the generated classes `eco/program/shapes/Record<RLE>`/`Custom<RLE>` and their registration; for every layout a program constructs with `hash_slot`, the hash-slotted subclass `eco/program/shapes/Custom<RLE>$H` (`eco.runtime.HashSlot`: an int slot, `getHashSlot`/`setHashSlot`), whose base is then not final (the runtime's 1-3-slot constructor classes never are) |
| `EcoToJvmHeap.cpp` | construct/project (typed classes and families, or the wide/accessor path; a `hash_slot` construct builds the `$H` subclass)/box/aggregates, strings (each class's literal fields `$s<k>` set by `<clinit>` through `EStrs.lit`, split into `$lits<j>` helpers above 60,000 bytes of initialiser code; invalid UTF-8 literals as native stores them; the String ops as `Rt.string*` calls), lists, `eco.value.eq` (through the `EqPlan`), `eco.dbg` (typed and untyped) |
| `EcoToJvmCall.cpp` | `eco.call` (direct, and indirect = a saturating closure application), `func.call`, `eco.papCreate`, `eco.papCreateGroup`, `eco.papExtend`, `eco.project.closure`, by the forms of `EcoToJvmClosures.h` (direct calls of traced closures, stamped capture reads, typed PAPs, the entry choice); creations and partial applications nothing reads are not emitted |
| `EcoToJvmList.cpp` | the `eco.list.*` templates: with a named `callee`, an inline loop calling it directly with typed heads and a typed `eco.runtime.ListBuilder` (map, indexed_map, map2..5, filter, foldl, foldr, any, all, filter_map), reading a `Chunk<x>` view's run from its backing (a counted loop per run, or a `ListReader` for mapN and filter_map; `ECO_JVM_LIST_CHUNK_ARMS=0` turns that off); otherwise one `eco.runtime.ListOps` call each (`filter_map` always inline); `eco.project.closure`; elm/core's `List.range` (`List_range_$_<n>` with its exact body) as one `ChunkBuilder.range` call (phase 6 plan 04 S5, JVM_CGEN_013; `ECO_JVM_LIST_RANGE=0` turns it off) |
| `EcoToJvmListCursor.cpp` | (node, idx) cursors for `scf.while` list walks (phase 6 plan 04 S3, the JVM twin of native's EcoListCursor, applied while the loop is lowered): a loop-carried `!eco.value` used only by `get_tag`, a ctor `eco.case`, `list_head`, a look-ahead `list_tail` read as a position, and the `list_tail` steps of its step tree (leaves: the argument or one tail of it; interior: `eco.case`/`scf.if` results) gets a hidden int index; a head is the node's head field at index 0, else `a[off + idx]` of its `Chunk<x>`; a step reads the node's tail field (not null: `(tail, 0)`; null: a chunk whose run continues, `idx + 1` or `(next, 0)`); an escape slot (a result slot the walk ends in) carries an index too, and a used result becomes `ListChunk.viewAt(idx)` after the loop. Non-loop sites keep `Cons.tail()`. `ECO_JVM_LIST_CURSOR=0` turns it off, `ECO_JVM_LIST_CURSOR_DEBUG` prints per-function counts and rejections |
| `EcoToJvmHash.cpp` | the value-hash ops (phase 5 H10): `eco.hash`, `eco.hash.mix`, `eco.hash.finish`, `eco.hash.walk` (two results, unpacked from one packed long), `eco.hashed.value`, `eco.hashed.view`; each one `invokestatic` of a small typed helper of `eco.runtime.HashOps` / `ValueHash`; `ECO_HASH_INLINE=0` sends Bools and Hasheds through the walker, as natively |
| `EcoToJvmEquality.{h,cpp}` | typed equality (phase 5 H14 stage 2, `valueEqTypes`): an `eco.value.eq` with a `type_id` calls `Rt.stringEq` for a String, a generated `<pkg>Eq.eq$<id>(Object,Object)Z` for a specialisable type (records, tuples, constructors, lists of a non-recursive type; guarded by `instanceof` of the layout class, everything unexpected to `Structural.equal`, and a list's rest from the first chunk view whose run continues), else `Rt.valueEq`; a recursive type, a type variable, a function, a builtin Dict/Set/Array or a reserved-tag type gets no method. The `Eq` class exists only when some site has a `type_id` |
| `EcoToJvmString.cpp` | the String and Parser callback templates (phase 5 H12, `stringTemplates`): `eco.string.foldl/foldr/any/all/map/filter` and `eco.parser.is_sub_char`; with a named `callee`, a loop at the call site over the code points of the flat String (`eco.runtime.StringLoops`, `EStr.codePointAt`/`codePointBefore`, an `EStrBuilder` for map and filter) calling it directly; otherwise one `eco.kernel.elm.String`/`Parser` kernel or typed-twin call |
| `EcoToJvmUncons.cpp` | uncons fusion (phase 5 H9), run on the eco module before the conversion: `String.uncons` read only through its tag and payload becomes `Elm_Kernel_String_unconsChar`/`unconsRest`, and `uncons (dropLeft n s)` becomes `charFrom`/`restFrom`; `ECO_UNCONS_FUSION=0` turns it off (`design_docs/jvm-backend/strings-bytes-lists.md §1` §7); and tuple scrutinee forwarding (P6-06, JVM_CGEN_015): a boxed tuple built in an `scf.while` and only projected is replaced by its operands, so `case (xs, ys)` walks become cursor walks; `ECO_JVM_TUPLE_FORWARD=0` turns it off |
| `EcoToJvmArray.cpp` | the `eco.array.*` templates (phase 5 H11): with a named `callee`, a counted loop at the call site over the array in its element class (`JsArrays.longsOf`/...), calling it directly and filling a typed result array (`JsArrays.ofLongs`/...); otherwise one `eco.kernel.elm.JsArray` kernel or typed-twin call each |
| `EcoToJvmSpan.cpp` | span ops (phase 6 K1/K10, JVM_SPAN_001), built as a family layer: a cursor is an `int` (`JvmTypes.cpp`); `analyseCursors`, run before each body, puts every cursor value in a cursor class (a union-find through the advancing ops and the operands, block arguments, results and yields of `scf.while`/`scf.for`/`scf.if`/`eco.case`/`eco.joinpoint`) with one root, `eco.span.alloc` or `eco.span.cursor`, whose typed array (and, for a published object, its offset) lives in a hidden local; a cursor without a root, a class with two, or another family is an error. The bytes family's encoder side: `alloc` → `SpanBytes.alloc` + `ElmBytes.wrap` (Empty for 0), `cursor` → `SpanBytes.arrayOf`/`offsetOf`, `length` → `ElmBytes.width`, `write`/`write_scalar` → `SpanBytes.putU8`/`put<W><LE/BE>`, `copy` → `System.arraycopy`, `finish` → nothing, `eco.string.utf8_width`/`utf8_encode` → `Utf8.width`/`encodeInto`, `eco.bytes.encoder_width`/`encoder_write` → `SpanBytes.encoderWidth`/`Encoder.writeAt`. The decoder side is not lowered (the profile keeps `bytesFusion.decode` off) |
| `JvmSsaBuilder.{h,cpp}` | `ClassBuilder`/`MethodBuilder`: the instruction-level API the per-op conversions write against (`ClassWriter`'s and `CodeBuilder`'s, as they use it), building SSA-form `jvm` ops by on-the-fly SSA construction |
| `JvmTypeTable.cpp` | `eco.type_table` -> payload of `design_docs/jvm-backend/lowering.md §5` |

Program layout: defined functions in classes `eco/program/P0, P1, ...` (module order, budgeted by
estimated constant-pool slots and method count), one public static method each, named by the MLIR symbol with `~` and `. ; [ / < >`
escaped as `~XX`. A function with more than 255 parameter slots takes one `Object[]` of boxed
arguments. Heap shapes follow `design_docs/jvm-backend/values-and-shapes.md §2` (sub-plan 08, JVM_REP_004): each
record or constructor layout of 4 to 125 slots constructed or projected anywhere in the module, or
named by its `eco.type_table`, gets a class `eco/program/shapes/Record<RLE>`/`Custom<RLE>` with typed fields (after the program
classes, in key order), registered with `eco.runtime.Shapes.register` first thing in the main class's
`<clinit>`; constructs are `new` + the typed constructor and projections `checkcast` + `getfield` at
the slot's type (no boxing for Int, Float, Char); tuples and list cells are the runtime's fixed
families (`eco/runtime/shape/Tuple2xy`, `Tuple3xyz`, `Cons<x>`, the cell's letter from the head
projection's result type; a list's tail is read with `invokevirtual Cons.tail()`, never the field,
since a chunk view of plan 04 leaves the field null while its run continues and `tail()` computes
it); a layout of one to three slots is the runtime's fixed class `eco/runtime/shape/Record<RLE>`/`Custom<RLE>` (G9: no class, no registration); a wider layout is built through `Rt.record`/`Rt.custom` and read through
the base accessors (`getLong(i)` etc.), as is a projection without `layout` (hand-written fixtures:
compiler output under the profile always has it, `test/scripts/jvm-check-projection-layouts.sh`).
`eco.get_tag` stays `Rt.getTag` (a `!eco.value` operand may be a NullCons, Bool or Empty), except
for the list tag tests (phase 6 K2, JVM_CGEN_011, `EcoToJvmHeap.cpp` `analyseTagTests`): a `get_tag`
whose every use compares it (`eq`/`ne`) with 0xFFFD becomes `x == Empty.INSTANCE` (only Empty has that
tag), and one compared only with 1 whose operand is proven a list (an `eco.project.list_tail` result, or
projected by `list_head`/`list_tail`) becomes `x instanceof Cons`; `ECO_JVM_TAG_PEEPHOLE=0` turns both
off. Kernels bind through one table (`kernelBindingRules` in `JvmSymbols.cpp`, phase-2 E1;
`test/scripts/jvm-check-kernel-abi.sh` and `test/scripts/jvm-e2e/report.js` carry copies), with the descriptor of their MLIR declaration:

| Symbol | Java method |
|---|---|
| `Elm_Kernel_<Module>_<name>`, `<Module>` in an elm-explorations row | `eco.kernel.explorations.<jpkg>.<Module>.<name>`, `<jpkg>` the package (`linearalgebra`, `webgl`, `test`, `markdown`, `benchmark`); a row per package lists its modules and comes before the catch-all below |
| `Elm_Kernel_<Module>_<name>`, any other module | `eco.kernel.elm.<Module>.<name>` |
| `Eco_Kernel_<Module>_<name>` | `eco.kernel.<lib>.<Module>.<name>`, `<lib>` the package of the library that owns the module (`eco`, `system`, `experimental`; a row per package lists its modules, and a module in no row is an error) |
| `Eco_System_registerManager_<Home>` | `eco.kernel.system.Managers.registerManager_<Home>()Object` (`<Home>` is the module with `.` as `_`) |

`<Module>` is the text up to the first underscore; typed suffixes (`_Int`, ...) stay in the name. A
name that is a Java reserved word, `_` or one of `true`, `false`, `null` gets `_` appended
(`Eco_Kernel_MVar_new` -> `MVar.new_`; it is the only one among all known kernel symbols); contextual
keywords (`var`, `yield`, `record`) are left alone. Any other prefix is a lowering error. A CAF thunk caches its value in a private static field `<m>~caf` beside it. Closures are
instances of generated classes (`design_docs/jvm-backend/closures-and-calls.md`, `EcoToJvmClosures.h`): one
final class per closure key in `eco/program/fn/`, extending the abstract capture-layout class
`eco/program/fn/caps/Caps<RLE>` that holds its captures (or `eco/program/Fn` without captures), with
the boxed entry of its stage, its typed entry when its signature is the runtime's or the program's,
and a shared `INSTANCE` when it has no captures and a stage arity of at most 20 (HEAP_033); kernel
targets get a class like any target. `eco/program/Main`: `<clinit>` registers the type
table, `main(String[])` calls `EcoMain.run` with a handle to `@main`.

Beyond compiler output, the lowering accepts the shapes of the hand-written `.mlir` fixtures
(`test/codegen`, `test/span-codegen`; sub-plan 07 runs them): an `@main` returning a primitive or
nothing (ignored, as natively), `func.return`/`func.call`, modules without `eco.type_table`, untyped
`eco.dbg` (one `[eco.dbg] ` line per operand through `Rt.dbgUntyped`, as `eco_dbg_print*`), non-CAF
`eco.global` (public static fields of `eco/program/G`, null at start; an `initializer` is ignored as
natively), indirect `eco.call`, `scf.for`, float and integer `arith.*` ops, and
`eco.joinpoint`/`eco.jump` with the native general lowering's meaning (continuation first, a jump is a
parallel move into the body's arguments, an `eco.return` directly in a joinpoint region continues
after the joinpoint; the SCF pass's rewrite of loop-shaped joinpoints is not reproduced).

`eco.case` dispatch follows the native lowering exactly (E3, `lowerCase`): a two-way case that
`EcoControlFlowToSCF`'s `CaseToScfIfPattern` would take (every region yields, no `eco.joinpoint`
ancestor, no nested `str` case) takes region 1 iff the key equals `tags[1]`, else region 0 (an `i1`
key: `tags[1] == 1 ? key : !key`); every other case takes the first region whose tag equals the
key, else the last. The two rules differ only for a key matching no tag.

Runtime contract for kernel values (`eco.runtime`): a kernel value class that Elm's `==` must
compare by content implements `eco.runtime.StructuralValue` (`structEquals(Object)`; `ElmBytes`
does); a kernel value that is a `Custom` with reserved tags registers
`Structural.registerCustomEquality(minTag, maxTag, eq)` (elm/json's Values, 0xFFF0-0xFFF5, through
`Structural.setJsonEquality`). Both are consulted at any depth and for `/=`; ordering needs no hook
(natively `compare` treats such values as equal). Untyped printing uses `eco.runtime.DebugRender`; a
kernel value the typed printer shows as the value it wraps (eco/system's `Hash.Hashed`) implements
`eco.runtime.TypedWrapper` (`wrappedValue()`).

Code size (the 64 KB method limit) is jvm-stackify's (`dialect/README.md`): constants are
re-emitted at each use; a projection with one use in its eco block is evaluated at that use; values
stay on the operand stack where the op order allows; locals are shared between values whose live
ranges do not overlap (linear scan); a wide function's arguments are read from its array at each
use; `eco.dbg` of two operands calls `Rt.dbg2`. The largest method in the corpus and the compiler is
about 52 KB. HotSpot does not JIT-compile a method over 8,000 bytes (HugeMethodLimit): a function whose
method would be over the outlining budget (`--arm-budget`, default 8000, JVM_CGEN_014) with its list
templates inline is converted again with them as private static helper methods of its class (mapN and
filter_map first, then all; identical direct instances share a helper), measured after jvm-stackify on a copy;
when that does not bring it under the budget it is left as it is (`ECO_JVM_OUTLINE_DEBUG` prints the cases).

Tests: `cmake --build build --target jvm-lowering-test` runs the fixtures of `test/jvm/lowering/`
(`run-lowering-tests.sh`: lower twice and compare the jars, check `// MAP:` lines against the
symbol map, run with `-Xverify:all`, compare the output). `case-dispatch`, `joinpoints` and
`fixture-shapes` carry native `ecoc -emit=jit` output as their expectation. `test/scripts/jvm-lower-corpus.sh [--run]` sweeps the G1 corpus.

## Pipeline (phase 3, sub-plans 03–06)

`dialect/` holds the `jvm` MLIR dialect, its emitter and its passes (`dialect/README.md`). The
lowering is a pipeline of MLIR passes (`EcoJvmDriver.cpp`):

```
eco module ──convert-eco-to-jvm──> jvm.class ops, SSA form ──per class: jvm-peephole,
jvm-stackify, verify, emitter──> class files ──JarWriter──> jar
```

1. **`convert-eco-to-jvm`** (`JvmConversion.h`), a module pass: the symbol map, then the classes,
   fields and methods in class-file order (`EcoToJvmModule.cpp`; no separate class-assembly pass),
   each function converted through the per-op conversions (`EcoToJvm*.cpp`) into the SSA builder
   (`JvmSsaBuilder.h`). Each eco value is one jvm SSA value; joins take block arguments; constants
   and wide-argument reads carry `jvm.remat`, single-use projections `jvm.sink`. Heap objects are
   the per-layout shape classes (`EcoToJvmShapes.cpp`, the program layout paragraph above): a
   construct's layout comes from its operand types, a projection's from its `layout` attribute.
2. **`jvm-peephole`** (`dialect/JvmPeephole.h`): kernel twins (`eco-jvmc --kernel-twins`, or the
   `--bundle-runtime` jar's table: `design_docs/jvm-backend/closures-and-calls.md §14`), unbox-of-box pairs,
   redundant checkcasts, dead
   pure ops.
3. **`jvm-stackify`** (`dialect/JvmStackify.h`): SSA form -> stack form (operand-stack scheduling,
   rematerialisation, sinking, phi copies, local allocation).
4. **verification** of the stack-form class and **the emitter** (`dialect/JvmEmitter.h`), which
   writes the class file (one `CodeBuilder` call per op).

For a jar the classes stream: the conversion hands each `jvm.class` to the driver as soon as it is
complete (`createEcoToJvmPass(..., on_class)`); the driver takes it out of the module and runs
steps 2–4 on it in a task of a thread pool of its own (a `PassManager` anchored on
`jvm.class`), then erases it. Only the eco module and the classes in flight exist at once; the jar's
entries keep the conversion's order, so the output does not depend on the thread count.
A context without multithreading processes each class at hand-off.

`eco-jvmc --emit=jar|classes|jvm-mlir|jvm-stack-mlir`: `classes` writes class files under the `-o`
directory; `jvm-mlir` prints the whole module after steps 1–2 (SSA form), `jvm-stack-mlir` after
step 3 (stack form; `-o` file or stdout). A module whose top level holds `jvm.class` ops is
jvm-dialect input and starts at step 2 (a stack-form method passes 2 and 3 unchanged; Main-Class
from the `jvm.main_class` module attribute). `--method-stats` reports the class and method counts,
the wall time (and the conversion's share, which overlaps the per-class work), the per-class time
summed over threads (peephole+stackify, verify, emit) and the largest methods.

History: sub-plan 04 put a stack-form recorder (the *bridge*) under the old direct lowering and
proved it byte-identical; sub-plan 05 added the conversion beside it and compared the two
structurally; sub-plan 06 deleted the bridge, the direct `ClassWriter` path and the lowering's own
scheduling and local allocation. `test/scripts/jvm-compare-pipelines.sh --reference BIN` compares
the jars of the current eco-jvmc with a saved earlier build (symbol maps, member lists, code size).

## Tests

`cmake --build build --target jvm-classfile-test` builds `eco-jvm-classfile-test`
(`test/jvm/classfile/ClassFileTest.cpp`) and runs it with the pinned JDK. It writes classes to
`build/runtime/src/codegen/jvm/classfile-test/classes/`, runs each with `java -Xverify:all`
comparing standard output, runs `javap -v -p -c` on each (kept as `*.javap` beside them),
builds jars and runs them with `-cp` and `-jar`, checks reproducibility and CRCs (through
`ZipCheck.java` and `JarInputStream`), and checks the documented errors.

`cmake --build build --target jvm-dialect-test` runs `test/jvm/dialect/` (`dialect/README.md`):
the `jvm` dialect's round trips, verifier negatives, emitted classes under `-Xverify:all`, encoding
checks with `javap`, the instruction-table self-check, the scale test, jvm-stackify and jvm-peephole
on hand-written SSA, the conversion's SSA form (`--emit=jvm-mlir` CHECKs) and eco-jvmc on jvm input.
