# JVM backend: lowering

How an eco-dialect MLIR module becomes the class files of a program jar. The value model is in
[values-and-shapes.md](values-and-shapes.md), closures and calls in
[closures-and-calls.md](closures-and-calls.md), Strings, bytes and lists in
[strings-bytes-lists.md](strings-bytes-lists.md), the kernels in
[kernels-and-platform.md](kernels-and-platform.md); [README.md](README.md) has the overview, the
compiler profile, the build and the bootstrap.

The lowering is C++ (`runtime/src/codegen/jvm/`), one pipeline of MLIR passes:

```
eco module ── eco rewrites (uncons fusion, tuple forwarding)
           ── convert-eco-to-jvm ──▶ jvm.class ops, methods in SSA form
           ── per class, on a thread pool: jvm-peephole ─▶ jvm-stackify ─▶ verify ─▶ emitter
           ──▶ class files ── JarWriter ──▶ jar
```

C++ beside the native backend reuses MLIR's bytecode parser, the eco dialect and its verifiers: one
reader of the bytecode, one definition of the dialect. A Java lowering was rejected because it needs a
second reader of MLIR bytecode, which is not a stable format outside MLIR's libraries. The price is a
hand-written class-file writer, which the JVM specification pins and `-Xverify:all` checks (master
plan D1).

## 1. The eco dialect as input

The ops are defined in `runtime/src/codegen/dialect/Ops.td` and the `Eco*Ops.td` files. The research (R1)
was a census of the dialect and of compiler output made before any lowering existed; where it and the
code differ, the code is the reference.

### 1.1 What the lowering may assume

- **Module shape.** Private `func.func`s, `eco.global` CAF slots, kernel declarations and exactly one
  `eco.type_table`; any other top-level op is an error. A body is one block whose control flow is
  region ops (`eco.case`, `scf.while`, `scf.if`, `scf.for`, in fixtures `eco.joinpoint`/`eco.jump`);
  more blocks or a `cf` op is an error (JVM_CGEN_002). Self tail calls are already `scf.while`.
- **Kernels** carry `is_kernel` and a placeholder body, which is dropped (§4).
- **CAFs**: a thunk named by `eco.global __eco_caf$<F>` or marked `eco.caf_memo` is
  `() -> !eco.value`; the lowering memoises it (JVM_CGEN_006).
- **No multi-result functions**: the profile keeps `$sret` out; one is a symbol-map error.
- **Types** map to five `SsaKind`s (`JvmTypes.h`, JVM_REP_001): `i64` → `long`, `f64` → `double`,
  `i32` (Char code point, tag, bytes span cursor) → `int`, `i1` → `int` 0/1, `!eco.value` and every
  SSA aggregate → `Object`. Anything else is an error. Aggregates are heap objects on the JVM, so a
  type conversion is a retyping, never code.

### 1.2 The profile contract

The native default emits ops that expose the bit encoding of the value word (`eco.tag_word`,
`untag`, `word_tag`, `is_word`, `constant.spare`) and `$sret` workers. A JVM reference cannot carry
tag bits; rather than model `!eco.value` as something that could (a wrapper, a `long` plus a side
table), the JVM compiles under a profile of existing compiler switches that keep those ops out
(master plan D3; list in [README.md](README.md)). The compiler decides, the backend transcribes.

The lowering never skips an op (JVM_CGEN_003): an unsupported op, type or malformed attribute stops
`eco-jvmc` with `unsupported op '<name>' in @<function>` (or a message naming op and function) and
the switch that removes it when known (`profileHintFor`). Allocation and reference-counting
placeholders (`eco.allocate*`, `eco.incref`, ...) are never compiler output and are rejected too.

### 1.3 Attributes the lowering reads

| Op | Attributes | Use |
|---|---|---|
| `eco.case` | `tags`, `case_kind`, `string_patterns` | dispatch (§3.4) |
| `eco.project.record/custom/tuple2/tuple3` | `layout` | the class to cast to (JVM_CGEN_009) |
| `eco.construct.custom` | `tag`, `hash_slot` | `$H` subclass (JVM_HASH_002); layouts come from operand types |
| closure ops | `function`, `self_capture_indices`, `cross_edges`, `remaining_arity`, `_capture_abi`, ... | the closure plan |
| list, array, String templates | `callee` | direct typed calls in an inline loop |
| `eco.value.eq` / `eco.dbg` | `type_id` / `arg_type_ids` | typed equality (JVM_EQ_002) / printing (§5.4) |
| `func.func` | `is_kernel`, `eco.caf_memo` | binding, memo |

Known and ignored: `eco.shadow_roots`, `eco.gc_leaf`, `eco.list_chunks`, `eco.logical_*_types`,
`eco.ordinary_maybes` (only the native kernels need the short forms), `eco.flags_type` (flags reach the
runtime through `@__eco_register_ports`); other function attributes draw one warning each. `slot_kinds` is verified by the eco verifier, not consulted.

### 1.4 Semantics reproduced bit for bit

Where a JVM instruction differs from Elm's semantics, the op calls an `eco.runtime.Rt` helper citing
its native lowering (D9); the native lowering, not `Ops.td` prose, is the reference. Division by zero
gives 0 and `modBy` is floored with the modulus first; shifts take the amount first; `float.round` is
JavaScript `Math.round`; `floor`/`ceiling`/`truncate` saturate (as Java's `(long)d`); `tan` is
`sin/cos`; `pow` is C `pow`; Float comparisons are ordered except `ne`; `cmp_order` on Float is a
total order with NaN above every number and `-0 == +0` (not `Double.compare`); `eco.get_tag` of Empty
is 0xFFFD. `eco.value.eq` is identity first, so identity is observable: no CSE of allocations and no
interning beyond the canonical objects (JVM_REP_002, JVM_REP_003).

### 1.5 Native passes and what replaces them

No native eco→eco pass runs; where one carries meaning it is reproduced:
`EcoControlFlowToSCF`'s two-way case rule through a shared header (§3.4); `EcoSpanTemplate`'s
template semantics as Java loops or runtime calls (§3.5); `EcoUnconsFusion` by a JVM rewrite (§3.2);
what `EcoToLLVM` does inline (CAF memo, self-capture patching, `papCreateGroup` cross edges,
saturation of closure application, kernel stubs) in the conversion. Optimisations (`EcoPAPSimplify`,
`EcoCompareCaseRewrite`, `EcoFoldProject`) are not.

### 1.6 Hand-written input beyond compiler output

For the fixture suites (§6) the lowering also accepts `@main` returning a primitive or nothing
(ignored, as natively), `func.return`/`func.call`, no type table, untyped `eco.dbg` (`[eco.dbg] `
lines through `Rt.dbgUntyped`), non-CAF globals (public static fields of `eco/program/G`, null at
start, `initializer` ignored as natively), indirect `eco.call`, `scf.for`, float and integer `arith`,
`eco.crash`/`eco.expect` (`Rt.crash`, `athrow`), and joinpoints with the native general lowering's
meaning (a jump is a parallel move into the body's arguments). Each has one meaning, so JVM_CGEN_003
holds.

## 2. The `jvm` MLIR dialect

Code: `runtime/src/codegen/jvm/dialect/` (libraries `EcoJvmDialect`, `EcoJvmEmitter`,
`EcoJvmTransforms`, which do not link the eco dialect). Research: RB.

### 2.1 Why a dialect, and at which level

Phase 2 wrote class files straight from eco ops, deciding scheduling and locals inside the lowering
on eco-op boundaries. Phase 3 made bytecode an MLIR dialect: printable, parsable, verifiable IR that
passes work on, emitted one op per instruction. Three levels were weighed:

| | SSA only | literal stack machine | SSA form + stack form of one op set (chosen) |
|---|---|---|---|
| conversion, optimisation | natural | every pass simulates the stack | natural (SSA form) |
| scheduling, locals | the emitter | the conversion | a pass, testable alone |
| emitter one op per instruction | no | yes | yes |
| MLIR type checking | yes | no | yes |

SSA-only makes the emitter a code generator; a stack machine loses def-use chains and generic
verification. One op set with a per-method form marker costs one attribute and a stack-form verifier
instead of two copies of every op (JVM_DIALECT_001). Stack form is "stackified SSA", as LLVM's
WebAssembly backend uses.

### 2.2 Types, structure and references

Types: `i32`, `i64`, `f32`, `f64`; `!jvm.ref<"java/lang/String">`; `!jvm.array<T>` (plus array-only
`i1`, `i8`, `ui16`, `i16` elements); `!jvm.uninit<"C">`, the result of `jvm.new` before its
constructor. Descriptors stay strings: the class file stores that text, and builtin types cannot tell
`Z` from `I`.

`jvm.class @"Name" extends "Super" access … { members }` is a symbol table whose member order is
class-file order and hence constant-pool order; `jvm.field` and `jvm.method` are named by their JVM
names (so no overloading, which Eco never needs); `jvm.main_class` on the module names the main
class. A reference is `@"owner"::@member` plus a descriptor, resolved from the module. An in-module
owner must have the member (or a module super, except for constructors) with the use's descriptor
and staticness; an outside owner (runtime, kernels, JDK) is trusted, and the JVM verifier and the
kernel ABI check cover it (JVM_DIALECT_003).

### 2.3 Instruction ops

Every instruction is one op. The operand-free ones (arithmetic, conversions, compares, array access,
`arraylength`, `nop`) come from one TableGen list, `SimpleInsns` in `JvmOps.td` (mnemonic,
`CodeBuilder` op, opcode, operand and result types), which defines the ops, gives the emitter its
call and the verifier its types; `jvm-dialect-tool --check-insn-table` checks that `CodeBuilder`
accepts every row. The rest are hand-written: constants and `ldc_*`, locals and stack ops, fields, the
four invokes plus `invokespecial_init`, `new`/`checkcast`/`instanceof`/array creation, and control
(`goto`, `fallthrough`, the `if` family, `tableswitch`, `lookupswitch`, `return`, `athrow`). Only
`jvm.goto` carries successor operands, so phi elimination needs no edge splitting. No
`invokedynamic`, no exception tables: nothing generated needs them.

### 2.4 The two forms and the verifier

**SSA form**: entry-block arguments are receiver and parameters at the descriptor's exact types; a
`goto` operand has its block argument's type, except that any reference may go to an `Object`
argument (JVM_DIALECT_004); an uninitialised object is used once, by `invokespecial_init`.
**Stack form** (`stack locals [T0, …]`): no block arguments; the locals table starts with receiver and
parameters; per block each op's operands are exactly the top of a simulated stack in operand order,
each result is used once, the stack is empty after the terminator, and fall-through successors are
the next block; `load`, `store`, `dup`, `pop` and the like exist only here.

Assignability needs no class hierarchy: equal types, any reference to `Object`, arrays element-wise,
module classes through their declared supers; `Object` goes only to `Object` ("insert a
jvm.checkcast"). Every rule has a negative case in `test/jvm/dialect/verifier-negative.mlir`; the
empty stack at every branch (JVM_CGEN_002) is a stack-form rule.

### 2.5 `jvm-peephole` and `jvm-stackify`

`jvm-peephole` rewrites on SSA form only what it proves locally (JVM_DIALECT_006): unbox of the
matching box, a `checkcast` to the operand's own type or `Object`, dead `Pure` ops and unused boxes.
Calls stay, since they may throw, except that a kernel call is retargeted to its twin when every
changed position cancels (JVM_KERN_005, [closures-and-calls.md](closures-and-calls.md)).

`jvm-stackify` takes SSA form to stack form and decides everything the emitter must not
(JVM_DIALECT_005). It keeps op order within a block. Constants, `ldc`s and ops the conversion marks
`jvm.remat` (wide-argument reads) are re-emitted at each use; an op marked `jvm.sink` (a projection
used once in its eco block, a field of an immutable object) is emitted at its use. A single-use value
on top of the stack in operand order stays there; a value several ops take first is `dup`ed. Every
other value and block argument gets a local of its type, shared by linear scan over CFG-liveness
intervals within one type. Phis are parallel copies (push all, store in reverse). The two hints let
the conversion state eco facts without stackify knowing eco. These measures keep methods under
64 KB without splitting (JVM_CGEN_005).

### 2.6 The emitter and the class-file library

`emitClass` (`JvmEmitter.h`) takes a verified class in stack form and makes one `CodeBuilder` call per
op, in block order (JVM_DIALECT_002). It decides only encoding: local forms (`wide`), `iconst_<n>`/
`bipush`/`sipush`/`ldc`/`ldc_w`, pool indices, branch relaxation (`goto_w`, an inverted conditional
over `goto_w`), switch padding, `max_stack`/`max_locals`, frames, the local prologue. The switch kind
is the IR's, chosen in the conversion by javac's cost model.

The class-file library (`ClassFile`, `CodeBuilder`, `JarWriter`) is C++20 without MLIR, LLVM or
exceptions; it writes class-file major version 71. Its method discipline (D6) makes frames trivial:
locals are declared and typed, a prologue stores a zero or `null` into every non-parameter local, and
the operand stack is empty at every label and branch. Every frame is then "all locals at their
declared types, empty stack" (one `full_frame`, then `same_frame`s), independent of liveness, at the
cost of the prologue stores. A frame at offset 0 would replace the implicit initial frame, so a `nop`
goes first. Errors never abort: the first is sticky and `finish()` returns it naming class and method.

### 2.7 JVM limits

| Limit | Handling |
|---|---|
| 65,535 code bytes per method | never split (JVM_CGEN_005); a method still over is an error naming it |
| HotSpot `HugeMethodLimit`, 8,000 bytes (no JIT above) | list templates outlined into helpers when inline they would exceed it (`--arm-budget`, JVM_CGEN_014) |
| pool indices 1..65,534 | functions partitioned into classes under an estimated 40,000 pool slots and 2,000 methods; an overflow is an emission error |
| `CONSTANT_Utf8` of 65,535 modified-UTF-8 bytes | longer literals loaded in pieces and concatenated; the type table in chunks (§5.3) |
| 255 parameter slots | a wide function takes one `Object[]` (JVM_CGEN_004); a wide kernel is an error |
| `<clinit>` size | literal initialisers split into `$lits<j>` helpers above 60,000 bytes (JVM_STR_005) |

### 2.8 How the design was reached

RB assigned each of phase 2's emission-time decisions a home (encoding to the emitter, scheduling and
locals to a pass, semantics to the conversion) and validated the design with a scratch mini-dialect
whose emitted classes ran under `-Xverify:all`.

The migration was proven in two steps (phase-3 F4). A **bridge** recorded the old lowering's builder
calls as stack-form ops and the emitter replayed them: byte-identical jars by construction, proving
dialect and emitter on every input. The conversion then replaced it; that cannot be byte-identical,
so its gate was equal symbol maps and member lists, every functional gate, the bootstrap fixed point
and a code-size budget. Bridge and direct lowering were deleted (JVM_CGEN_010). RB's planned
`jvm-assemble-classes` and `jvm-verify` passes proved unnecessary.

## 3. The eco → jvm conversion

### 3.1 Shape of the conversion

`convert-eco-to-jvm` (`JvmConversion.h`) is one module pass: symbol map, then classes, fields and
methods in class-file order (`EcoToJvmModule.cpp`), each function through the per-op conversions
(`EcoToJvm*.cpp`), then the eco ops are erased and `jvm.main_class` set.

The per-op conversions are not `DialectConversion` patterns, as RB had recommended. They write
against `MethodBuilder`/`ClassBuilder` (`JvmSsaBuilder.h`), the part of `CodeBuilder`'s API they use,
so each reads as its instruction sequence, and the builder turns that sequence into SSA form by
on-the-fly SSA construction (Braun et al.). This carried the tested phase-2 per-op code through the
switch-over with identical symbol maps (an approved deviation, plan `jvm-phase3-05-conversion.md`).

Each finished class is handed to the driver (`on_class`), which runs peephole, stackify, verify and
emit on it in its own thread pool, then erases it; only the eco module and the classes in flight
exist at once. The jar keeps the hand-off order, so output is independent of thread count
(JVM_CGEN_007).

### 3.2 Eco rewrites before the conversion (`EcoToJvmUncons.cpp`)

Uncons fusion (JVM_STR_007): a `String.uncons` read only through tag and payload becomes
`unconsChar`/`unconsRest`, and `uncons (dropLeft n s)` `charFrom`/`restFrom`. Tuple scrutinee
forwarding (JVM_CGEN_015): a boxed tuple built in an `scf.while` and only projected is replaced by
its operands, so `case (xs, ys)` loops become list-cursor walks.

### 3.3 Program layout and the symbol map

The symbol map (`JvmSymbols.cpp`) is the one derivation of every JVM signature (JVM_CGEN_001): every
`func.func` gets class, method and descriptor from its MLIR type before any body is converted.
Defined functions go, in module order, into `eco/program/P0, P1, …`, one public static method each,
named by the symbol with `~` and `. ; [ / < >` escaped as `~XX` (injective). A CAF gets a private
static field `<method>~caf`. `eco.call` checks its types against the callee's declaration, which the
native path does not. `--emit-map` writes `symbol TAB class.method TAB descriptor` plus flags.

Class order: program classes; closure classes (`eco/program/Fn`, capture layouts `fn/caps/Caps<RLE>`,
one per closure key `fn/<symbol>`, typed PAPs); shape classes in layout-key order, then `$H`
subclasses; the typed-equality class `Eq` when needed; `eco/program/G`; `eco/program/Main`, whose
`<clinit>` registers the shapes, then the type table (§5), and whose `main` calls `EcoMain.run` with a
handle to `@main`.

### 3.4 Functions and control flow (`EcoToJvmFunction.cpp`)

One function is one SSA-form `jvm.method`. A CAF thunk returns its field when set and stores its
result before returning; as natively, nothing guards re-entry. A wide function unboxes argument `i`
from its array at each use. `scf.while` is a backward branch, so tail recursion does not grow the
Java stack; regions become blocks, their terminators `goto`s to a continuation taking the results.

`eco.case` dispatch is the native one (JVM_CGEN_008). The key is the tag (`Rt.getTag`), an `i1`, or
an `int`/`chr` number. Natively a two-way case that `CaseToScfIfPattern` takes (every region yields,
no joinpoint ancestor, no nested string case) goes to region 1 iff the key equals `tags[1]`; every
other case takes the first matching region, else the last. They differ only for a key matching no
tag, so both are reproduced, the predicate shared through `Passes/EcoCaseDispatch.h`. Long keys are
compared with `lcmp`; other multi-way cases become `tableswitch`/`lookupswitch`; a `str` case tests
each pattern with `Rt.stringEq`.

### 3.5 The per-op conversions

| File | Rule |
|---|---|
| `EcoToJvmScalar.cpp` | constants, `eco.int/float/char/bool.*`, `arith.*`: one instruction where §1.4 allows, else an `Rt` helper |
| `EcoToJvmHeap.cpp` | narrow construct `new` + typed constructor, projection `checkcast` + `getfield` without boxing; wide layouts through `Rt.record`/`Rt.custom` and accessors; `Empty.INSTANCE`, `NullCons.of(tag)`, `Boolean.TRUE/FALSE`; `get_tag` as `Rt.getTag` or, for list tag tests, an identity or `instanceof Cons` test (JVM_CGEN_011); literals as class fields (JVM_STR_005); `eco.dbg` via `Rt.dbg`/`Rt.dbg2` |
| `EcoToJvmShapes.cpp` | a typed class per layout of 4 to 125 slots, `$H` for `hash_slot`; fixed runtime classes for 1 to 3 (JVM_SHAPE_003, [values-and-shapes.md](values-and-shapes.md)) |
| `EcoToJvmCall.cpp`, `EcoToJvmClosures.cpp` | direct calls via the map; the closure plan fixes closure classes and each site's form; unread creations are not emitted (JVM_CLOSURE_001..007) |
| `EcoToJvmList.cpp` | a template with a `callee` is an inline loop with typed heads and a typed builder, reading chunk views run by run; otherwise one `ListOps` call (JVM_LIST_002); `List.range` one runtime call (JVM_CGEN_013) |
| `EcoToJvmListCursor.cpp` | `scf.while` list walks carry a hidden index beside the node (JVM_CGEN_012) |
| `EcoToJvmEquality.cpp` | `eco.value.eq` with `type_id`: `Rt.stringEq`, a generated `Eq.eq$<id>`, or `Rt.valueEq` (JVM_EQ_002) |
| `EcoToJvmHash.cpp` | each hash op one call of a typed helper, bit-exact with the native walker (JVM_HASH_001) |
| `EcoToJvmString.cpp`, `EcoToJvmArray.cpp` | String, parser and JsArray templates with a `callee`: loops at the call site; otherwise a kernel or twin call (JVM_STR_008, JVM_ARRAY_001) |
| `EcoToJvmSpan.cpp` | the bytes encoder side only: a cursor is an `int`, each cursor class has one root whose array lives in a hidden local (JVM_SPAN_001); decoder ops are rejected |

Template outlining (JVM_CGEN_014): a function whose method would exceed the budget with templates
inline (measured after stackify on a copy) is converted again with them as private helpers, mapN and
filter_map first; if that does not fit either, it stays as it was. Details of lists, Strings and bytes
are in [strings-bytes-lists.md](strings-bytes-lists.md).

## 4. The kernel binding table

An `is_kernel` declaration binds through `kernelBindingRules` in `JvmSymbols.cpp` (JVM_KERN_001):

| Symbol | Java method |
|---|---|
| `Elm_Kernel_<Module>_<name>` | `eco.kernel.elm.<Module>.<name>` |
| `Eco_Kernel_<Module>_<name>` | `eco.kernel.<lib>.<Module>.<name>`: `eco` (eco/kernel), `system` (eco/system) or `experimental` (eco/experimental), one row per package listing its modules; a module in no row is an error |
| `Eco_System_registerManager_<Home>` | `eco.kernel.system.Managers.registerManager_<Home>` |

`<Module>` is the text up to the first underscore; typed suffixes (`_Int`) stay in the name. Another
prefix is a lowering error. The descriptor comes from the MLIR type as for any function (Bool is
`Object`): the compiler decides the convention and the kernel must match (KERN_006). A name that is a
Java reserved word, `_`, `true`, `false` or `null` gets `_` appended (`Eco_Kernel_MVar_new` →
`MVar.new_`), since Java source cannot declare it; contextual keywords are legal and kept. A kernel
over 255 parameter slots is an error.

A missing kernel, or one with another descriptor, is a `NoSuchMethodError` or `NoClassDefFoundError`
when first called, never a silent fallback. A kernel used as a function value gets a closure class
named by its MLIR symbol, so same-named kernels of the two packages cannot collide.
`test/scripts/jvm-check-kernel-abi.sh` carries its own copy of the table (a deliberate second
derivation), checks every symbol and signature of a census kernel TSV against `javap` of the runtime
jar, reporting unbound prefixes as UNBOUND, and checks the jar's kernel twin table.

## 5. The serialised type table

Writer `runtime/src/codegen/jvm/JvmTypeTable.cpp`; reader `eco.runtime.TypeTable`, used by the typed
printer behind `eco.dbg` and `Debug.toString` (JVM_DBG_001).

### 5.1 Why it exists

The heap records no Elm types, so the printer needs the module's `eco.type_table` to name
constructors and fields, find element types, and tell apart values sharing one representation (`()`,
`{}`, `[]`, `Nothing`, `""` are all `Empty.INSTANCE`). Natively the op becomes globals; on the JVM it
becomes one text payload that `Main.<clinit>` passes to `TypeTable.register(String[])`, since a few
`ldc` constants are far smaller than bytecode building arrays element by element.

### 5.2 Format

A mechanical transcription of the op's six attributes:

```
payload  = "ecotypetable 1" LF { section }
section  = name SP count LF { line LF }      ; exactly `count` lines
name     = "types" | "fields" | "ctors" | "func_args" | "strings" | "type_meta"
line     = [ int { SP int } ] | string        ; int = [ "-" ] digit { digit }
```

Each inner integer array of `types`, `fields`, `ctors`, `type_meta` is one line (the signed 64-bit
values, one space apart, no leading zeros; an empty array an empty line); `func_args` has one integer
per line; `strings` one string per line, `\` as `\\`, LF as `\n`, CR as `\r`, nothing else escaped.
Sections appear at most once, in any order (the writer uses the order above); an absent attribute is
left out and reads as empty, except that a missing `type_meta` makes the printer recognise Dict, Set
and Array by constructor name, as native does. An element of another shape is a lowering error, never
a placeholder; a malformed payload throws from `register`, failing class initialisation loudly.

### 5.3 Chunking and registration

A `CONSTANT_Utf8` holds 65,535 bytes of modified UTF-8, so the payload is split into chunks of at most
that (U+0000 counting two bytes, a supplementary character six) at code-point boundaries, not
necessarily line ends; the runtime concatenates before parsing. Without a type table the bare header
is registered. `register` runs in `Main.<clinit>` after the shape registrations, before any Elm code;
a second call replaces the table (tests use this).

### 5.4 What the runtime reads

`types` is indexed by position (kind 0 Primitive, 1 List, 2 Tuple, 3 Record, 4 Custom, 5 Function, 6
Polymorphic, 7 Wrapper and 9 Tagged as Custom, 8 Nullable; a too-short entry reads as native's zero
bytes); `fields` is `nameIndex typeId`; `ctors` is `tag nameIndex firstField fieldCount`, matched
against the object's tag (Dict nodes 65535); `type_meta` is `nameIndex builtin flags item...`. So
`6 1 3` in `types` is a List of type 3, and `65535 6 5 5` in `ctors` a five-field
`RBNode_elm_builtin` whose type, without `type_meta`, prints as `Dict.fromList [...]`.

The ids in `arg_type_ids` and `Debug.toString_typed`'s operand index `types` and are passed
unchanged, also for an unboxed Int, Float or Char: natively the LLVM lowering ORs the slot kind into
bits 31:30; the JVM boxes such an operand by its SSA type and the printer reads it through the typed
path. Self-tests: `test/jvm/selftest/runtime/TypeTableTest.java`, `PrinterTest.java`.

## 6. The `.mlir` fixture suites on the JVM

The hand-written fixtures of `test/codegen` and `test/span-codegen` give a scalar, heap, closure,
String and list conformance check finer than the E2E tests, with native `ecoc -emit=jit` output as
the oracle.

### 6.1 Kinds

**A, executable**: a `-emit=jit` RUN line; only JIT lines run (a `jit+ir` row names the IR lines
skipped). **B, verifier-negative**: every line `not`, rejected by the shared eco verifier; these only
check that `eco-jvmc` verifies after parsing and prints the diagnostic unchanged. **C, native IR
shape**: IR assertions, statepoint probes, and `not` fixtures only a native pass rejects (through
`eco-jvmc` they would fail for an unrelated reason and pass vacuously). **D, other**: round trips,
MAX graphs, the JVM's own suites (§6.5).

### 6.2 The research tiers and why the rest cannot run

The research (RC) found that at first every executable fixture stopped on module shape. Tier 1
(untyped `eco.dbg`, `@main` returning `i64` or nothing, `func.return`, `func.call`) and tier 2
(joinpoints, non-CAF globals, float and integer `arith`, `scf.for`, `eco.int.bitmap_index`,
invalid-UTF-8 literals, `eco.hash`) were built (§1.6). One fixture,
`case_char_high_codepoints_jit.mlir`, showed native and JVM dispatch disagreeing for a key matching no
tag; reproducing the native rule settled it (§3.4). Every executable fixture outside the groups below
runs and prints native's bytes, banner lines aside. Reasons for an `out` row:

| Reason | Why |
|---|---|
| `span` | cursor families or ops the JVM does not lower (§6.4) |
| `llvm-dialect` | hand-written `llvm.*` reading raw heap words and calling runtime C symbols |
| `native-repr` | `eco.allocate*`, `eco.is_constant`, `eco.constant.spare`: native layout and pointer bits |
| `native-flag`, `native-crash` | a native `ecoc` flag; `not --crash` expects a signal |
| `native-ir`, `late-rejection`, `native-probe` | kind C |
| `own-runner`, `dialect-runner`, `parse-print`, `not-eco` | kind D |
| `lowering-gap`, `divergence` | reserved; no fixture is out for either today |

### 6.3 The manifest and the runner

`test/jvm/fixtures-manifest.tsv` has one row per `.mlir` of `test/codegen`, `test/span-codegen`,
`test/jvm/lowering`, `test/jvm/dialect`, `test/max` (JVM_TEST_004): `suite`, `file`, `kind`,
`subkind`, `tier`, `status` (`run`/`out`), `reason`, `runs` (RUN lines run), `emits` (each line's
shape), `note`. A manifest was preferred to an in-file directive because the fixtures belong to the
native suite. The self-test fails on a missing, extra, duplicate, malformed or inconsistent row, so a
new fixture fails until classified.

`test/scripts/run-jvm-fixtures.js` (target `jvm-fixtures`, outside `check`/`full`) ports the native
harness: `jvm-fixtures/runlines.js` ports `parseRunLines` and `jvm-fixtures/checks.js`
`verifyPatternsOrdered`, word for word, with `XFAIL`/`UNSETENV` as natively. Kind A lowers once with
`eco-jvmc`, runs each JIT line as `java -Xverify:all -cp eco-runtime.jar:fixture.jar eco.program.Main`
with stdout and stderr on one descriptor, checks the exit status as lit does (`not`: non-zero, not a
signal; crashes exit 1 from `Rt.crash`) and the output in FileCheck order. Kind B requires
`eco-jvmc` to fail with the expected diagnostic. `--self-test` compiles `fixture-dump.cpp` against the
native harness and requires identical parses and verdicts on every file and on mutated outputs.

### 6.4 Span fixtures

They use `!eco.span.cursor<bytes|string|array, elem>` and the full span op set. Since phase 6 the
JVM lowers the bytes encoder side with an `int` cursor, which is what the profile's bytes fusion
emits; the fixtures also need the string and array families and the decoder side, which would take a
cursor model for them (buffer, position, end), explicit-endian scalar access, the native UTF-8 helpers
with their U+FFFD rules, and native failure semantics for `require`. Fixtures that test cursors across
a forced collection call the GC through `llvm.call` and stay out regardless.

### 6.5 The JVM's own suites

`test/jvm/lowering/` (`jvm-lowering-test`): programs with `// CHECK:`, `// EXIT:`, `// ERROR:`,
`// MAP:` and `// LOWER-FLAGS:` directives, each lowered twice with the jars compared, run under
`-Xverify:all`, and rerun without kernel twins and without uncons fusion. `test/jvm/dialect/`
(`jvm-dialect-test`): round trips, verifier negatives, `javap` encoding checks, stackify, peephole
and the conversion's SSA form. `test/jvm/classfile/` (`jvm-classfile-test`): the class-file library
alone, including jar reproducibility and every documented error.

## 7. The driver

### 7.1 `eco-jvmc`

```
eco-jvmc <in.mlir> -o <out> [--emit=jar|classes|eco-mlir|jvm-mlir|jvm-stack-mlir]
         [--classes-dir d] [--main-class Name] [--emit-map f] [--class-path cp]
         [--bundle-runtime eco-runtime.jar] [--kernel-twins F|none] [--method-stats]
```

It parses and verifies an eco module (bytecode or text) and writes a deterministic jar, run as
`java -cp eco-runtime.jar:out.jar eco.program.Main`. Errors go to stderr as `eco-jvmc: <message>`
with exit status 1, and no output is written. `eco-mlir`, `jvm-mlir` and
`jvm-stack-mlir` print the module after the eco rewrites, after the conversion and peephole, and after
stackify. A module of `jvm.class` ops is jvm input and starts at `jvm-peephole` (stack-form methods
pass through), so stackify and emitter are testable from hand-written files. `--kernel-twins` names
the twin table (default: the bundled runtime's). Hidden test options: `--literal-split-bytes`,
`--arm-budget`.

### 7.2 In-process lowering

Everything but `eco-jvmc.cpp` is the static library `EcoJvmDriverStatic` (no LLVM lowering), with
`lowerFileToJar(JarJob, JarJobReport)`. The unified `eco` links it whole-archive;
`EcoJvmNativeAPI.cpp` defines `eco_jvm_lower_to_jar` over a weak stand-in. `eco make --output=x.jar`
compiles under the JVM profile (JVM_DRIVER_001) and lowers the MLIR in process, in every host, always
bundling the runtime jar: the argument, else `ECO_JVM_RUNTIME_JAR`, else `jvm/eco-runtime.jar` found by
`eco::config::resolveFile`.

### 7.3 The jar

`JarWriter` writes STORED entries: the manifest first (`Main-Class`, then `Class-Path` if given), the
rest sorted by name, every timestamp 1980-01-01 00:00:00, CRC-32 in the local headers, no extra
fields: same input, same bytes (JVM_CGEN_007). There is no `Enable-Native-Access`: the kernels make
no native calls (JVM_IO_003, JVM_IO_004). `--bundle-runtime` copies every entry of a stored runtime
jar except its manifest and directories (a compressed entry or duplicate name is an error), so
`java -jar out.jar` runs alone and the jar stays deterministic.
