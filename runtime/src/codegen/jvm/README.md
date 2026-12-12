# runtime/src/codegen/jvm — JVM backend, C++ side

Plans: `plans/jvm-backend-00-master.md` (D1, D6, D7), `plans/jvm-backend-04-classfile.md`
(this library), `plans/jvm-backend-05-lowering.md` (its consumer, `eco-jvmc`).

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
[--class-path cp] [--bundle-runtime eco-runtime.jar] [--method-stats]` parses an eco-dialect module (bytecode or text) with the eco,
func, arith and scf dialects (verified), lowers it and writes a deterministic jar. Run it with
`java -Xverify:all -cp eco-runtime.jar:out.jar eco.program.Main`. Errors are
`eco-jvmc: <message> in @<function>`; every unsupported op, type or attribute is one (with the
profile switch that removes the op, where known), nothing is skipped. CMake targets: `EcoJvmDriverStatic`, a static library of everything
but `eco-jvmc.cpp` (EcoDialect + MLIR IR/Parser/Func/Arith/SCF, no LLVM lowering), which the unified
`eco` links whole-archive (`compiler/CMakeLists.txt` `eco_apply_unified_link`); and `eco-jvmc` over
it. Neither is in ALL.

The manifest always ends with `Enable-Native-Access: ALL-UNNAMED`, so `java -jar` grants the kernels
that call libc through the FFM API (`eco.kernel.io.Posix`) native access with no warning; with `-cp`
the manifest does not apply and the launcher passes `--enable-native-access=ALL-UNNAMED`.
`--bundle-runtime` copies every entry of a STORED runtime jar (the `jvm-runtime` target builds
`eco-runtime.jar` with `jar --no-compress`) into the program jar, dropping its manifest and directory
entries; a compressed entry or a name the program already has is an error. The result is still
sorted and timestamped by `JarWriter`, so it is deterministic. `eco make --output=x.jar` runs this
path in every host (docs/jvm-backend.md, JVM_DRIVER_001).

| File | Contents |
|---|---|
| `eco-jvmc.cpp` | the tool: a thin main over `lowerFileToJar` |
| `EcoJvmDriver.{h,cpp}` | `JarJob`, `lowerFileToJar`: parse and verify a file, lower, write the jar (manifest Main-Class, Class-Path, `Enable-Native-Access: ALL-UNNAMED`), bundle a stored runtime jar |
| `EcoJvmNativeAPI.cpp` | `eco_jvm_lower_to_jar` (`../EcoNativeAPI.h`), the in-process driver of `eco make --output=x.jar` in the unified `eco`; finds the runtime jar (`ECO_JVM_RUNTIME_JAR`, then `eco::config::resolveFile` of `jvm/eco-runtime.jar`) |
| `JvmLowering.{h,cpp}` | module level: top-level ops, partition retry on constant-pool overflow, kernel entry class, main class |
| `JvmSymbols.{h,cpp}` | symbol map (pass 1): kernel binding, class partition, method names, wide functions, CAF fields, closure entries |
| `JvmTypes.{h,cpp}` | `SsaKind` (D4), descriptors, runtime class names |
| `JvmFunction.{h,cpp}` | one function -> one static method: local allocation, forwarding, control flow (`eco.case`, `scf.while`, `scf.for`, `scf.if`, `eco.joinpoint`/`eco.jump`), globals, closure entries |
| `JvmOpsScalar.cpp` | constants, `eco.int/float/char/bool.*`, `arith.*` |
| `JvmOpsHeap.cpp` | construct/project/box/aggregates, strings (invalid UTF-8 literals as native stores them), lists, `eco.dbg` (typed and untyped) |
| `JvmOpsCall.cpp` | `eco.call` (direct, and indirect = saturated `Closure.apply`), `func.call`, `eco.papCreate`, `eco.papCreateGroup`, `eco.papExtend` |
| `JvmOpsList.cpp` | the `eco.list.*` templates (one `eco.runtime.ListOps` call each; `filter_map` inline), `eco.project.closure` |
| `JvmTypeTable.cpp` | `eco.type_table` -> payload of `design_docs/jvm-backend/type-table-format.md` |

Program layout: defined functions in classes `eco/program/P0, P1, ...` (module order, budgeted by
estimated constant-pool slots and method count; a pool overflow halves the budget and redoes the
partition), one public static method each, named by the MLIR symbol with `~` and `. ; [ / < >`
escaped as `~XX`. A function with more than 255 parameter slots takes one `Object[]` of boxed
arguments. Kernels bind through one table (`kernelBindingRules` in `JvmSymbols.cpp`, phase-2 E1;
`test/scripts/jvm-check-kernel-abi.sh` carries a copy), with the descriptor of their MLIR declaration:

| Symbol | Java method |
|---|---|
| `Elm_Kernel_<Module>_<name>` | `eco.kernel.elm.<Module>.<name>` |
| `Eco_Kernel_<Module>_<name>` | `eco.kernel.eco.<Module>.<name>` (eco/kernel, eco/system and eco/experimental: their module names are disjoint) |
| `Eco_System_registerManager_<Home>` | `eco.kernel.eco.Managers.registerManager_<Home>()Object` (`<Home>` is the module with `.` as `_`) |

`<Module>` is the text up to the first underscore; typed suffixes (`_Int`, ...) stay in the name. A
name that is a Java reserved word, `_` or one of `true`, `false`, `null` gets `_` appended
(`Eco_Kernel_MVar_new` -> `MVar.new_`; it is the only one among all known kernel symbols); contextual
keywords (`var`, `yield`, `record`) are left alone. Any other prefix is a lowering error. A CAF thunk caches its value in a private static field `<m>~caf` beside it. A closure
target gets `<m>~entry(Object[])Object` (unbox each slot to the parameter type, call, box the
result); kernel targets get theirs in `eco/program/K`, named `<class below eco/kernel/>~k~<name>` escaped
(`elm~2FBasics~k~identity~entry`); a capture-free closure of arity <= 20 is one
shared object made by `<m>~clo()` (HEAP_033). `eco/program/Main`: `<clinit>` registers the type
table, `main(String[])` calls `EcoMain.run` with a handle to `@main`.

Beyond compiler output, the lowering accepts the shapes of the hand-written `.mlir` fixtures
(`test/codegen`, `test/span-codegen`; sub-plan 07 runs them): an `@main` returning a primitive or
nothing (ignored, as natively), `func.return`/`func.call`, modules without `eco.type_table`, untyped
`eco.dbg` (one `[eco.dbg] ` line per operand through `Rt.dbgUntyped`, as `eco_dbg_print*`), non-CAF
`eco.global` (public static fields of `eco/program/G`, null at start; an `initializer` is ignored as
natively), indirect `eco.call`, `scf.for`, float and integer `arith.*` ops, `eco.hash` (every kind through
`eco.kernel.eco.ValueHash`, the one Java port of the native value-hash walker; never compiler output
under the profile), and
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

Code size (the 64 KB method limit): constants are re-emitted at each use; a projection with one use
in the same block is emitted at that use; a single-use value consumed first by the next op stays on
the operand stack; locals are shared between values whose live ranges do not overlap (linear scan);
a wide function's arguments are read from its array at each use; `eco.dbg` of two operands calls
`Rt.dbg2`. The largest method in the corpus is about 55 KB.

Tests: `cmake --build build --target jvm-lowering-test` runs the fixtures of `test/jvm/lowering/`
(`run-lowering-tests.sh`: lower twice and compare the jars, check `// MAP:` lines against the
symbol map, run with `-Xverify:all`, compare the output). `case-dispatch`, `joinpoints` and
`fixture-shapes` carry native `ecoc -emit=jit` output as their expectation. `test/scripts/jvm-lower-corpus.sh [--run]` sweeps the G1 corpus.

## Tests

`cmake --build build --target jvm-classfile-test` builds `eco-jvm-classfile-test`
(`test/jvm/classfile/ClassFileTest.cpp`) and runs it with the pinned JDK. It writes classes to
`build/runtime/src/codegen/jvm/classfile-test/classes/`, runs each with `java -Xverify:all`
comparing standard output, runs `javap -v -p -c` on each (kept as `*.javap` beside them),
builds jars and runs them with `-cp` and `-jar`, checks reproducibility and CRCs (through
`ZipCheck.java` and `JarInputStream`), and checks the documented errors.
