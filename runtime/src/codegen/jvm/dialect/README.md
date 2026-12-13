# The `jvm` dialect and its emitter

JVM bytecode as an MLIR dialect (plans/jvm-phase3-00-master.md F1–F3; design and rationale in
design_docs/jvm-backend/research3/RB-jvm-dialect.md). Classes, fields and methods are ops; every
JVM instruction is one op; class files are written from it one builder call per op.

| File | What |
|---|---|
| `JvmDialect.td` | dialect, types, type constraints, enums, the `SimpleInsn` interface |
| `JvmOps.td` | every op: the instruction table, the hand-written instructions, `jvm.class/field/method` |
| `JvmDialect.h/.cpp` | registration, type verifiers, `jvm.main_class`, type/descriptor helpers, assignability |
| `JvmOps.cpp` | every verifier rule below |
| `JvmEmitter.h/.cpp` | stack-form `jvm.class` → class file (`emitClass`, `emitModule`) |
| `JvmPeephole.h/.cpp` | `jvm-peephole`: kernel twins, box/unbox pairs, redundant checkcasts, dead pure ops on SSA form (library `EcoJvmTransforms`) |
| `JvmStackify.h/.cpp` | `jvm-stackify`: SSA form → stack form (library `EcoJvmTransforms`) |
| `jvm-dialect-tool.cpp` | test driver: parse, verify, print, emit, `--peephole`, `--stackify`, `--check-insn-table`, `--list-ops`, `--bench` |
| `CMakeLists.txt` | `EcoJvmOpsIncGen`, `EcoJvmDialect`, `EcoJvmEmitter`, `EcoJvmTransforms`, `jvm-dialect-tool`, `jvm-dialect-test` |

The libraries link MLIR core and `EcoJvmClassFile` only (the descriptor parser and `CodeBuilder`'s
`Op` enum are shared with the class-file writer); they do not link the eco dialect. C++ namespace
`eco::jvm::ir`. Tests: `test/jvm/dialect/` (`cmake --build build --target jvm-dialect-test`).

## Types

| Type | Meaning |
|---|---|
| `i32`, `i64`, `f32`, `f64` | int (also boolean, byte, char, short values), long, float, double |
| `!jvm.ref<"java/lang/String">` | a reference whose static class is the named class (internal name) |
| `!jvm.array<T>` | an array; T a value type or one of the array-only element types `i1` (Z), `i8` (B), `ui16` (C), `i16` (S) |
| `!jvm.uninit<"C">` | the result of `jvm.new` (and the `this` of an `<init>`) before a constructor ran |

Descriptors stay strings (`"(JLjava/lang/Object;)V"`): the class file stores that text, and builtin
types cannot tell `Z` from `I`. A descriptor's value types: `Z B C S I` → `i32`, `J` → `i64`,
`F` → `f32`, `D` → `f64`, `L…;` → `!jvm.ref`, `[…` → `!jvm.array`.

## The two forms

A `jvm.method` is in one of two forms; the ops are the same.

**SSA form** (no `stack` keyword): free SSA. The entry block's arguments are the receiver (if any)
and the parameters, at exactly the descriptor's types; in an instance `<init>` of a class other
than `java/lang/Object` the receiver is `!jvm.uninit<C>` until its superclass (or own) constructor
runs. Values reach a join as block arguments through `jvm.goto` only; conditional branches and
switches carry no successor operands, so phi elimination needs no edge splitting. An
uninitialised object is used exactly once, by `jvm.invokespecial_init`, which yields it as
`!jvm.ref<C>`. Conversion and optimisation work here (sub-plan 05).

**Stack form** (`stack locals [T0, T1, …]`): stackified SSA, as LLVM's WebAssembly backend uses.
Every op is one instruction:

1. No block has arguments. `locals` lists every local's type in declaration order: the receiver
   (`!jvm.ref<C>`), the parameters at their descriptor types, then the other locals. Slots follow
   from the order (long and double take two).
2. In each block, simulating a stack of SSA values: each op's operands are exactly the top entries
   of the stack in operand order, and are popped; each result is pushed and used exactly once.
   The stack is empty after the terminator.
3. The successor a block falls through to — `jvm.fallthrough ^next`, the not-taken edge of a
   conditional branch — is the next block. Region order is layout order.
4. `jvm.load`/`jvm.store`/`jvm.iinc` name a local of the table; a load has the local's type (or
   `!jvm.uninit<C>` for local 0 in an `<init>`), a stored value is assignable to it.
5. `jvm.load`, `store`, `iinc`, `dup`, `dup2`, `dup_x1`, `swap`, `pop`, `pop2`, `fallthrough`
   exist only in stack form; block arguments and `jvm.goto` operands only in SSA form.
   `jvm.invokespecial_init` has a result exactly when it has a `keep` operand (the copy `dup` left
   below the receiver, which the initialised object replaces).

The non-parameter locals are default-initialised at entry by the emitter (0, 0L, 0.0f, 0.0, null),
so every frame is "all locals at their table types, empty stack" (JVM_CGEN_002).

A `jvm.goto` operand has its block argument's type exactly, except that any reference may be passed
to a `!jvm.ref<"java/lang/Object">` argument (assignable without knowing the hierarchy); anything
else needs an explicit `jvm.checkcast`.

### Hints for `jvm-stackify`

Two unit attributes, set by the eco → jvm conversion and dropped by `jvm-stackify`:

* `jvm.remat`: the value may be recomputed at each use instead of being kept (a constant defined
  where the source defines it; a wide function's argument read from its `Object[]`). Stackify
  re-emits the op (and its operands, which must be parameters or rematerialised) at every use.
  ConstantLike and `ldc` ops are rematerialised without the attribute.
* `jvm.sink`: the op may be evaluated at its only use, later than where it stands (a projection used
  once in its eco block: the field of an immutable object).

### `jvm-stackify`

`JvmStackify.h` (the pass `jvm-stackify`, per method, in parallel; it runs on a module or on one
`jvm.class`): ops keep their order within a
block, except rematerialised and sunk ones, which are emitted at their uses. A single-use value of
the same block stays on the operand stack when, at its use, it is the top of the stack in operand
order; a value used by several ops of its block as their first operand is kept and `dup`ed; an
operand that sits between stacked ones is pushed early when it exists by then (a local, a parameter,
a rematerialised value). Every other value, and every block argument, gets a local of its own type;
locals are shared by a linear scan over intervals from CFG liveness. A `jvm.goto` to a block with
arguments pushes its operands and stores them in reverse (a parallel copy, so a swap needs no
temporary); a goto to the next block becomes `jvm.fallthrough`; a conditional branch whose not-taken
successor is not the next block gets a block with a `jvm.goto` after it. `jvm.new` and its
`jvm.invokespecial_init` become `new; dup; arguments; invokespecial keep`.

## Op families

| Family | Ops | Notes |
|---|---|---|
| table (74) | `nop`; `iadd … lxor` (36); `i2l … i2s` (15); `lcmp fcmpl fcmpg dcmpl dcmpg`; `iaload … saload`, `iastore … sastore`; `arraylength` | from `SimpleInsns` in JvmOps.td; one row = mnemonic, CodeBuilder `Op`, opcode, operand and result types; `Pure` unless it can throw or touches memory |
| constants | `iconst lconst fconst dconst aconst_null ldc_string ldc_class ldc_mh ldc_mt` | `ldc_mh <kind> @O::@m "desc" [itf]` |
| locals, stack | `load store iinc dup dup2 dup_x1 swap pop pop2` | stack form only |
| fields | `getstatic putstatic getfield putfield` | `@"owner"::@name "desc"` |
| invokes | `invokestatic invokevirtual invokespecial invokeinterface invokespecial_init` | `itf` on static/special: an InterfaceMethodref |
| objects | `new checkcast instanceof anewarray newarray` | the class constant comes from the result or target type |
| control | `goto fallthrough if if_icmp if_acmp ifnull ifnonnull tableswitch lookupswitch return athrow` | `if <cond>` with `eq ne lt ge gt le` |
| structure | `jvm.class`, `jvm.field`, `jvm.method` | access flags as `public|static|final`; `jvm.main_class` on the module |

`jvm.class @"Name" extends "Super" access … [implements ["I", …]] [source "file"] { members }`: a
symbol table; its members are in class-file order (fields among fields, methods among methods)
and their interleaving is the emission order, hence the constant-pool order. A method or field is
a symbol named by its JVM name, so a class cannot overload a method by descriptor (Eco never
does; JDK overloads are referenced, not defined). An abstract or native method has an empty body.

## Verifier rules

Each rule has a negative case in `test/jvm/dialect/verifier-negative.mlir`.

* **Types**: internal names well formed; array element types as above.
* **Structure**: superclass and interfaces are internal names; an interface is abstract; a class
  holds only fields and methods; member names unique; field and method descriptors parse; an
  abstract or native method has no body, any other has one; `<clinit>` is `static ()V`, `<init>`
  an instance method returning `V`; `locals` only and always in stack form, starting with the
  receiver and parameters at their exact types, holding value types; `jvm.main_class` names a
  module class with `public static main([Ljava/lang/String;)V`.
* **Per op**: operand and result types of table ops (ODS), aaload's result is the element type,
  aastore's value assignable to it; field and invoke descriptors parse, operand counts match, each
  operand is assignable to its descriptor type, a result exists exactly when the descriptor
  returns a value and has exactly its type; receivers are assignable to the owner; a member
  reference is `@"owner"::@member`; `<init>` only through `invokespecial_init` (receiver, kept
  copy and result of one class; the constructor of that class, or the superclass's when the
  receiver is the `this` of an `<init>`); `ldc_string` is valid UTF-8 of at most 65,535 modified
  UTF-8 bytes; `ldc_mh` kinds match their descriptor and `itf`; `anewarray` makes reference
  arrays, `newarray` primitive ones; `if_acmp` only `eq`/`ne`; `tableswitch` has a target and
  `low + n - 1` fits i32; `lookupswitch` keys strictly increase, one per target; `return` matches
  the method's result; stack-only ops only in stack form.
* **Assignability** (operands, stores, returns): equal types; any reference to `java/lang/Object`;
  arrays to `Cloneable`/`Serializable` and element-wise; a module class to any class or interface
  reached through its declared superclasses and interfaces. A class outside the module has an
  unknown hierarchy and is trusted (the JVM's `-Xverify:all` checks it), except
  `java/lang/Object`, which is assignable only to itself: "insert a jvm.checkcast".
* **Member references**, resolved from the module (the nearest symbol table of an op in a method is
  its class): when the owner is a module class the member must exist there or, except a
  constructor, in a module superclass or interface, be a field or method as the op needs, and have
  the use's descriptor and staticness; `invokeinterface` names an interface, the others do not
  (unless `itf`). An owner outside the module (runtime, kernels, JDK) is trusted, as is a chain
  that leaves the module; one that reaches `java/lang/Object` trusts only Object's own methods.
* **SSA form** and **stack form**: the rules of the previous section; every op in a method is a
  jvm op.

## Emitter contract

`emitClass` (JvmEmitter.h) takes a verified `jvm.class` whose methods are in stack form (an
SSA-form method is an error: run `jvm-stackify`). It constructs `ClassWriter(name, super, access)`,
adds the interfaces in order, sets the SourceFile, then for each member in order calls
`addField`, `addAbstractMethod`, or builds the method with one `CodeBuilder` and `addMethod`.
**One op → one CodeBuilder call**, in block order:

| Op | Call | Op | Call |
|---|---|---|---|
| table op | `op(Op)` | `load`/`store`/`iinc` | `load`/`store`/`iinc(local)` |
| `iconst`/`lconst`/`fconst`/`dconst` | same name | `dup` | `dup()`, or `dup2()` on a long/double |
| `aconst_null` | `aconstNull` | `dup2`/`dup_x1`/`swap` | `dup2`/`dupX1`/`swap` |
| `ldc_string`/`ldc_class` | `ldcString`/`ldcClass` | `pop` | `pop()`, or `pop2()` on a long/double |
| `ldc_mh`/`ldc_mt` | `ldcMethodHandle`/`ldcMethodType` | `pop2` | `pop2` |
| `getstatic`… `putfield` | `getStatic`… `putField` | `new` | `newObject` |
| `invokestatic`… `invokeinterface` | `invokeStatic`… `invokeInterface` | `checkcast`/`instanceof` | same |
| `invokespecial_init` | `invokeSpecial(owner, "<init>", desc)` | `anewarray`/`newarray` | `anewarray`/`newArray` |
| `goto` | `goTo` | `if`/`if_icmp`/`if_acmp` | `ifZero`/`ifICmp`/`ifACmp` |
| `ifnull`/`ifnonnull` | same | `tableswitch`/`lookupswitch` | `tableSwitch`/`lookupSwitch` |
| `return` | `returnValue` | `athrow` | `athrow` |
| `fallthrough` | nothing | block start | `bind(label)` (no bytes, no frame unless branched to) |

Locals: the receiver and parameters are `thisLocal()`/`param(i)`; the other table entries are
declared with `newLocal` in table order before the first op. The emitter decides encoding only,
and every such decision is CodeBuilder's: short/normal/`wide` local forms; `iconst_<n>`, `bipush`,
`sipush`, `ldc`/`ldc_w`; the 16-bit `lconst` idiom; constant-pool indices; branch relaxation
(`goto_w`, an inverted conditional over `goto_w`); switch padding; `max_stack`/`max_locals`;
StackMapTable frames and the lead `nop`; the prologue of rule 1. Which instructions exist, their
order, the local each names, and the switch kind are the IR's. CodeBuilder's errors (a method
over 65,535 bytes, an `<init>` returning before its super call, a pool overflow) come back with
its text unchanged plus the op's location.

## The pipeline

```
eco module ──convert-eco-to-jvm (JvmConversion.h)──▶ jvm.class ops, SSA-form methods
           ──per class: jvm-peephole ──▶ jvm-stackify ──▶ verify ──▶ emitter──▶ class files ──▶ jar
```

This is the only path from eco to class files (`../README.md`, "Pipeline"). `convert-eco-to-jvm` is
a module pass that also creates the classes, fields and methods in class-file order: the planned
separate `jvm-assemble-classes` pass was not needed. `jvm-peephole` and `jvm-stackify` are generic
operation passes over the methods below the op they run on, so the driver runs them per class (a
`PassManager` anchored on `jvm.class`, one task per class in a thread pool of its own) as each
class is finished, and `jvm-dialect-tool --peephole --stackify` runs them on a whole module.

`jvm-peephole` (`JvmPeephole.h`), on SSA form: `Rt.unbox*(Rt.box*(x))` of a matching pair is `x`
(the pair goes when nothing else uses the box); a `checkcast` to its operand's own type or to
`java/lang/Object` is its operand (uses become typed more precisely, which stays assignable); dead
`Pure` ops, unused `Rt.box*` calls and the ops that only fed them are erased. Any other call stays,
used or not. The one call it rewrites is a kernel `invokestatic` with a row in the kernel twin table
(`eco-jvmc --kernel-twins`, or the `--bundle-runtime` jar's `META-INF/eco/kernel-twins.tsv`): it
becomes the twin whose changed positions are all cancellable (an `Rt.box*` argument of the twin's
kind, a result used only by the matching unbox, or a chained kernel call's result), and the box or
unbox goes (`design_docs/jvm-backend/kernel-twins.md` §4; fixture `test/jvm/dialect/kernel-twins.mlir`).

`eco-jvmc --emit=jvm-mlir` prints the SSA form after `jvm-peephole`, `--emit=jvm-stack-mlir` the
stack form; a jvm-dialect module given as input (either form) continues from `jvm-peephole`.

## Scale

`jvm-dialect-tool --bench=250` (test `scale.mlir`): 1,251,250 stack-form ops in 250 methods,
RelWithDebInfo build, one thread: build 0.6–0.8 s (~500–600 ns/op), verify 0.2–0.3 s, print
1.1–1.8 s (72 MB of text), parse and verify 2.8–4.5 s, emit 0.4–0.6 s; peak RSS 157 MB after
building, 700 MB with the printed text and the reparsed copy alive.
