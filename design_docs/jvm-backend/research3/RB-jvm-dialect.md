# RB: a `jvm` MLIR dialect for the JVM backend (groundwork and design)

Research report for the JVM phase-3 master planner, 2026-12-12. Read-only on the repository; the
scratch experiment lives in `/tmp/jvm3/rb/` (deletable; the essential text is reproduced below).

## 0. Summary of the recommendations

* **Level: one op set, two forms (option iii, done inside one dialect).** Every JVM instruction is
  one `jvm.*` op whose operands and results are SSA values. A method is in **SSA form** (free SSA,
  block arguments as phis, parameters as entry-block arguments, no locals) or in **stack form**
  (the method carries `stack` and a `locals` table; every value is used exactly once, by an op
  that pops it from the top of the simulated operand stack in operand order; locals are explicit
  `jvm.load`/`jvm.store` ops; `jvm.dup`/`jvm.pop` are explicit; no block arguments; the stack is
  empty at every block end; a fall-through or not-taken successor is the next block). Stack form
  is "stackified SSA", as LLVM's WebAssembly backend uses: still printable, parsable, verifiable
  MLIR, with the MLIR type checker still working, but **one op = one instruction**.
* **What "1:1" means.** The emitter takes stack form only and makes exactly one `CodeBuilder`
  call per op, in block order. It decides only encoding: short/normal/`wide` local forms,
  `iconst_n`/`bipush`/`sipush`/`ldc`/`ldc_w`, the `lconst` 16-bit idiom (`bipush`+`i2l`), branch
  relaxation (`goto_w`, inverted conditional over `goto_w`), switch padding, constant-pool
  indices, `max_stack`/`max_locals`, StackMapTable frames, the lead `nop` when a frame would land
  at offset 0, and the default-initialising prologue implied by the `locals` table (the frame
  contract, JVM_CGEN_002). `jvm.fallthrough` encodes to nothing.
* **Pipeline (final).** `eco+arith+scf+func` → (module pass) symbol map + `convert-eco-to-jvm`
  (DialectConversion, one function at a time in parallel, inside the still-existing `func.func`)
  → `jvm-assemble-classes` (creates `jvm.class`/`jvm.field`/`jvm.method`, moves bodies, adds CAF
  fields, closure entries, interned closures, `K`, `G`, `Main` with the type table) → jvm→jvm
  peepholes (SSA form) → `jvm-stackify` (scheduling, rematerialisation, phi elimination, local
  allocation, layout) → `jvm-verify` → emitter → jar.
* **Migration bridge with a byte-identical gate.** Before any conversion pattern is written,
  replace `CodeBuilder` in the existing lowering by a facade with the same API that *builds
  stack-form ops* (`JvmStackBuilder`), and `ClassWriter` by a facade that builds
  `jvm.class`/`jvm.field`/`jvm.method`. The emitter replays the identical `CodeBuilder`/`ClassWriter`
  call sequence, so the constant-pool order, method order, local numbering, forwarding and switch
  selection are unchanged **by construction**: requiring byte-identical jars for the whole corpus
  and the compiler at that step is realistic and is the right gate. The later SSA conversion +
  stackifier cannot reasonably be byte-identical; its gate is mechanical but weaker (identical
  symbol map and `javap -p` member lists, every functional gate, code-size budget).
* **The scratch experiment** (a 42-op mini `jvm` dialect against `/opt/llvm-mlir`, LLVM 24.0.0git,
  the build's `MLIR_DIR`) proved: module → class → field/method symbol nesting with nested
  `@"owner"::@member` references checked against in-module definitions and trusted for external
  classes; ops generated from one TableGen spec list with `foreach` + `!dag`; branches with block
  arguments, `tableswitch`/`lookupswitch` with variadic successors and i32 keys;
  `new`/`dup`/`invokespecial <init>` in stack form; a ~60-line stack-form verifier; and an
  emitter on the repository's `CodeBuilder` whose output runs under `java -Xverify:all`. 5.0 M
  stack-form ops: build 1.03 s, verify 0.20 s, emit 0.20 s, 628 MB RSS.

## 1. Inventory of what the current lowering emits

### 1.1 Entry points and call sites

Counted by `/tmp/jvm3/rb/count-entry-points.sh` (greps `\b(cb|ib)\.<m>\(` in
`runtime/src/codegen/jvm/Jvm*.cpp`, `\bcw\.<m>\(`, and `\bjar\.<m>\(` in `EcoJvmDriver.cpp`).
These are static call sites; several sit in table loops (13 one-instruction binary ops through
one `cb.op` site, `JvmOpsScalar.cpp:45-51`; 30 helper calls through one `invokeStatic` site,
`JvmOpsScalar.cpp:64-95`; 8 `Rt` calls, `JvmOpsHeap.cpp` `RtCalls`; 6 `ListOps` callbacks,
`JvmOpsList.cpp`).

| CodeBuilder entry | sites | | CodeBuilder entry | sites |
|---|---|---|---|---|
| ctor (5: `<clinit>`, `main`, function, `~entry`, `~clo`) | 5 | | `goTo` | 13 |
| `param` | 5 | | `ifZero` | 23 |
| `newLocal` | 6 | | `ifICmp` | 6 |
| `newLabel` | 22 | | `ifNull` / `ifNonNull` | 1 / 1 |
| `bind` | 22 | | `intSwitch` | 1 |
| `reachable` | 2 | | `returnValue` | 7 |
| `iconst` | 35 | | `athrow` | 3 |
| `lconst` | 16 | | `getStatic` / `putStatic` | 9 / 3 |
| `dconst` | 2 | | `getField` | 6 |
| `ldcString` | 4 | | `invokeStatic` | 49 |
| `ldcMethodHandle` | 4 | | `invokeVirtual` (`String.concat`) | 1 |
| `load` / `store` | 12 / 6 | | `checkcast` / `instanceOf` | 6 / 1 |
| `op(Op)` (41 distinct `Op`s) | 61 | | `anewarray` / `newArray` (long) | 4 / 1 |
| `dup` | 6 | | `hasError` / `error` / `finish` | 1 / 1 / 5 |

Never called by the lowering (but provided and tested by `jvm-classfile-test`): `thisLocal`,
`fconst`, `aconstNull`, `ldcClass`, `ldcMethodType`, `iinc`, `pop`, `pop2`, `dup2`, `dupX1`,
`swap`, `ifACmp`, `tableSwitch`/`lookupSwitch` directly (only via `intSwitch`), `putField`,
`invokeSpecial`, `invokeInterface`, `newObject`.

ClassWriter: ctor 4 (`JvmLowering.cpp:39,142,159,188`), `setSourceFile("eco-program")` 4,
`addField` 3 (CAF field `JvmLowering.cpp:45`, globals `:162`, interned closure `JvmFunction.cpp:1321`),
`addMethod` 5, `finish` 4. JarWriter (`EcoJvmDriver.cpp:129-160`): `setMainClass`, `setClassPath`,
`setManifestAttribute("Enable-Native-Access","ALL-UNNAMED")`, `addClass`, `addEntry` (runtime
bundling), `writeFile`, `writeToDirectory`, plus `readStoredJar` and `writeFileAtomically` (map).

### 1.2 JVM instructions actually produced

* Constants: `iconst_m1..5`, `bipush`, `sipush`, `ldc`/`ldc_w` (Integer, String, MethodHandle),
  `lconst_0/1`, `bipush`/`sipush`+`i2l` (16-bit longs, `CodeBuilder.cpp:486`), `ldc2_w` (Long,
  Double), `dconst_0/1`; `aconst_null`, `fconst_0` only in prologues. No float (`f32`) anywhere.
* Locals: `iload/lload/dload/aload` and `*store` in `_n`, normal and `wide` forms; prologue zero
  stores (`CodeBuilder.cpp:1166-1189`).
* Arithmetic/logic/conversion (the 41 `Op`s): `iadd isub imul idiv irem ineg ishl ishr iushr iand
  ior ixor`, `ladd lsub lmul ldiv lrem lneg lshl lshr lushr land lor lxor`, `dadd dsub dmul ddiv
  drem dneg`, `i2l i2d l2i l2d d2l`, `lcmp dcmpl dcmpg`, `aaload aastore lastore`.
* Stack: `dup` only.
* Control: `goto`/`goto_w`, `ifeq..ifle`, `if_icmpeq..if_icmple`, `ifnull`, `ifnonnull`,
  `tableswitch`, `lookupswitch`, `ireturn lreturn dreturn areturn return`, `athrow`, `nop` (lead).
* Objects: `getstatic putstatic getfield`, `invokestatic`, `invokevirtual`, `checkcast`,
  `instanceof`, `anewarray`, `newarray long`. No `new`, no `invokespecial`, no `putfield`, no
  `invokeinterface`, no `invokedynamic`, no exception tables.

### 1.3 Module-level structures

* **Program classes** `eco/program/P0, P1, …` (`JvmSymbols.cpp:300-329`): access
  `public final super` (ClassWriter default, `ClassFile.h:316`), super `java/lang/Object`,
  `SourceFile "eco-program"`. Defined functions are placed in module order under an estimated
  budget `16 + 5·ops + 8·entry + 4·caf` constant-pool slots (40,000) and 2,000 methods per class
  (`JvmSymbols.cpp:306`); a real pool overflow halves the budget and redoes everything, at most 6
  times (`JvmLowering.cpp:117-139`). The compiler's jar today: 151 classes, 86,169 methods,
  7.86 MB of code, largest method 23,712 bytes, largest constant pool 5,674 entries (measured
  from `build/compiler/build-jvm/bin/eco-compiler.jar`): the estimate is ~7x conservative, so
  the overflow retry never fires in practice.
* **Per defined function, in this member order** (it fixes the constant-pool order):
  `private static Object <m>~caf` if a CAF (`JvmLowering.cpp:45`); the method `public static
  <m><desc>` (name escaped `~XX`, `JvmSymbols.cpp` `sanitizeMethodName`; descriptor from the
  MLIR type, `([Ljava/lang/Object;)R` when parameters need more than 255 slots, `JvmSymbols.cpp:47`);
  if a closure target, `public static <m>~entry([Ljava/lang/Object;)Ljava/lang/Object;` (unbox
  each slot, call, box, `JvmFunction.cpp:1262-1316`); if interned (no captures, no self captures,
  arity ≤ 20), `private static Object <m>~clo0` then `public static <m>~clo()Ljava/lang/Object;`
  (lazy `Closure.create`, `JvmFunction.cpp:1317-1344`).
* **CAF memo prologue** in the thunk: `getstatic ~caf; ifnull L; getstatic ~caf; areturn; L:`
  and `dup; putstatic ~caf` before the return (`JvmFunction.cpp:668-675, 722-725`).
* **`eco/program/K`**: kernel closure entries `<class below eco/kernel/>~k~<name>~entry` (and
  `~clo`/`~clo0`), `JvmSymbols.cpp:330-343`, `JvmLowering.cpp:141-155`.
* **`eco/program/G`**: `public static Object` per non-CAF `eco.global` (`JvmLowering.cpp:158-172`).
* **`eco/program/Main`**: `static <clinit>()V` builds `String[]` of ≤65,535-byte chunks of the
  type-table payload (`JvmTypeTable.cpp`, `type-table-format.md`) and calls
  `eco/runtime/TypeTable.register([Ljava/lang/String;)V`; `public static main([Ljava/lang/String;)V`
  does `ldc MethodHandle(invokestatic @main)`, `aload_0`,
  `invokestatic eco/runtime/EcoMain.run(MethodHandle,String[])V` (`JvmLowering.cpp:186-232`).
* **Kernel binding** (`JvmSymbols.cpp:65-145`): `Elm_Kernel_<M>_<n>` → `eco/kernel/elm/<M>.<n>`,
  `Eco_Kernel_<M>_<n>` → `eco/kernel/eco/<M>.<n>`, `Eco_System_registerManager_<H>` →
  `eco/kernel/eco/Managers.registerManager_<H>`, reserved words get `_`.
* **Runtime classes referenced**: `eco/runtime/{Rt, Closure, Custom, Record, Cons, Tuple2,
  Tuple3, Empty, EcoMain, TypeTable, ListOps}`, `eco/kernel/eco/ValueHash`, `java/lang/{Math,
  Long, Integer, Double, Boolean, String}`, `java/util/ArrayList` (a frame type of
  `eco.list.filter_map`'s builder local, `JvmOpsList.cpp` `lowerFilterMap`).
* **Symbol map** (`--emit-map`, `JvmSymbols.cpp:346-370`): `symbol TAB class.method TAB desc`
  plus `kernel`, `wide`, `caf=`, `entry=`, `intern=` flags.
* **Jar** (`EcoJvmDriver.cpp:129-160`, `JarWriter`): STORED, manifest first (`Main-Class`,
  optional `Class-Path`, `Enable-Native-Access: ALL-UNNAMED`), entries sorted, 1980 timestamps;
  `--bundle-runtime` copies a stored runtime jar's entries.

### 1.4 Constant-pool insertion order (what byte identity has to reproduce)

`ClassWriter` ctor interns `this` and `super` (`ClassFile.cpp:453-458`); `setSourceFile`
interns the file name (`:504`); `addField` interns name and descriptor (`:466-479`); a method's
body interns as each instruction is emitted, then `finish()` interns `Code`, `StackMapTable` and
the frame classes (`CodeBuilder.cpp:1146-1380`); `addMethod` interns nothing (`:481`);
`ClassWriter::finish` interns every method's name and descriptor in method order and then
`SourceFile` (`ClassFile.cpp:506-515`). Because `ldc` vs `ldc_w` depends on the index being
≤ 255, **the order changes code bytes, not just the pool**.

### 1.5 Emission-time decisions and where they belong

(a) eco→jvm conversion, (b) jvm→jvm pass, (c) emitter. "Bridge" is the facade path of §3.

| Decision (today) | Where today | Final design | Bridge |
|---|---|---|---|
| Constants re-emitted at each use (`isRemat`, `JvmFunction.cpp:289-307`; `emitConstant`, `JvmOpsHeap.cpp:123`) | lowering | (b) `jvm-stackify` rematerialises `ConstantLike` ops per use | unchanged code |
| Single-use value carried on the stack when its user is the next emitting op and pushes it first (`computeForwarding`, `endsWithPop`, `firstPushedOperand`, `JvmFunction.cpp:223-346`) | lowering | (b) stackify scheduling (general tree stackification) | unchanged |
| Projection with one use in its block emitted at the use (`sunk`) | lowering | (b) stackify sinks single-use pure op chains | unchanged |
| Locals shared by linear scan over pre-order positions with loop extension and while/for result aliasing (`allocateLocals`, `JvmFunction.cpp:357-560`) | lowering | (b) stackify local allocation on CFG liveness | unchanged |
| `i1` materialised by branches (`condToBool`, `JvmFunction.cpp:140-150`; cmpf `twoTests`) | lowering | (a) conversion builds the diamond with a block argument; (b) a peephole threads "branch on a just-materialised bool" | unchanged |
| Switch selection by javac's cost model (`intSwitch`, `CodeBuilder.cpp:831-860`), duplicate-tag elision (`JvmFunction.cpp:1073-1082`) | builder | (a) conversion, via the same helper moved out of `CodeBuilder` | `jvm.tableswitch`/`jvm.lookupswitch` chosen by the facade with the same helper |
| Case dispatch rule (`loweredAsScfIf`, `JvmFunction.cpp:955-979`; `lowerCase` `:983-1098`) | lowering | (a) conversion; predicate shared with `EcoControlFlowToSCF` (§2.7) | unchanged |
| Wide-function arguments read from the array at each use (`push`, `JvmFunction.cpp:66-70`) | lowering | (a) conversion reads once at entry; (b) stackify treats `aaload param; unbox` as rematerialisable to keep the code-size property | unchanged |
| CAF memo prologue/epilogue | lowering | (a) | unchanged |
| `eco.dbg` with two operands via `Rt.dbg2` (code size) | lowering | (a) | unchanged |
| String literals split at 65,535 modified-UTF-8 bytes and `concat`ed | lowering | (a); `jvm.ldc_string` verifier rejects a longer literal | unchanged |
| Class partition and pool-overflow retry | symbol map + driver | (a) structure pass; retry stays in the driver until the emitter reports exact pool use (§5 R5) | unchanged |
| Type-table payload | module lowering | (a) `jvm-assemble-classes` writes `Main.<clinit>` | unchanged |
| Long-branch relaxation, frames, `max_stack`/`max_locals`, pool indices, short/`wide` forms, `ldc_w`, lead `nop` | builder | (c) | (c) |
| Default-initialising prologue (`CodeBuilder.cpp:1166-1189`) | builder | (c), implied by the `locals` table (§2.6) | (c) |

## 2. The dialect design

### 2.1 Level of the instruction ops

| | (i) SSA only | (ii) literal stack machine | (iii) SSA form + stack form of one op set (**recommended**) |
|---|---|---|---|
| eco→jvm conversion | natural DialectConversion patterns | must schedule itself (no SSA values to map) | natural patterns (SSA form) |
| optimisation passes | natural | every pass re-simulates the stack | natural on SSA form |
| who allocates locals / schedules | the emitter | the conversion | a pass (`jvm-stackify`), testable alone |
| emitter | codegen (not 1:1) | 1:1 | 1:1 |
| MLIR type checking | yes | no (ops have no operands) | yes in both forms |
| fixtures can pin local numbering and order | no | yes | yes (stack form) |

Option (ii) throws away what MLIR is for: ops without operands have no def-use chains, no
operand types, no generic verification, and the printed form is an untyped list. Option (i)
makes the emitter the place where locals, scheduling, rematerialisation and phi elimination are
decided, so the emitter is a code generator and "1:1" is false. Option (iii) as two separate
dialects would duplicate ~150 op definitions; as **one op set with a per-method form flag** it
costs one unit attribute and a ~60-line verifier (proved in the scratch, §2.10).

Stack form rules (all checked by the `jvm.method` region verifier when `stack` is set):

1. No block has arguments; the entry block's "parameters" are locals `0..n-1` of the `locals`
   table, in descriptor order (receiver first for an instance method).
2. In each block, simulating a stack of SSA values: each op's operands are exactly the top
   `n` entries in operand order (popped), each result is pushed, and every result has exactly one
   use (so it is popped exactly once). The terminator leaves the stack empty.
3. `jvm.fallthrough ^next` and the not-taken successor of a conditional branch must be the next
   block in region order. Region order is layout order.
4. `jvm.load`/`jvm.store` name a local index of the `locals` table; a load's type equals the
   local's; a store's value type equals it, or the local is `!jvm.ref<"java/lang/Object">` and
   the value is any reference (the uniform frame of JVM_CGEN_002: a local has one type for the
   whole method).
5. `jvm.dup`, `jvm.pop`, `jvm.load`, `jvm.store`, `jvm.fallthrough` appear only in stack form;
   block arguments and `jvm.goto` operands only in SSA form.

Categories (long/double take two stack slots) need no special handling in the rules because
values, not slots, are simulated; the emitter's `CodeBuilder` still checks slot categories.

### 2.2 Types

* `i32`, `i64`, `f32`, `f64` (builtin) are int, long, float, double. There is no `i1`: Bool in
  SSA is an int 0/1 (JVM `boolean` is int). Byte/char/short/boolean exist only in descriptors.
* `!jvm.ref<"internal/Name">` (a class instance), `!jvm.array<T>` (T any jvm type, so
  `!jvm.array<!jvm.ref<"java/lang/Object">>` is `[Ljava/lang/Object;`), `!jvm.uninit<"Name">`
  (the result of `new` before its `<init>`; also the receiver of an instance `<init>` before its
  super call). Null is `jvm.aconst_null : !jvm.ref<…>` of any reference type.
* **Descriptors stay strings** (`StrAttr`), parsed by the existing `parseMethodDescriptor` /
  `parseFieldDescriptor` (`ClassFile.h:156-159`), because the class file stores exactly that text
  and builtin types cannot distinguish `Z/B/C/S/I`. Verifiers check descriptor/operand agreement:
  computational kind strictly; for references, the class must be equal unless the descriptor
  class is `java/lang/Object` (the only supertype known without a hierarchy; in-module classes
  can add their declared `super`); otherwise the diagnostic says "insert a `jvm.checkcast`". This
  matches what the lowering already does (checkcast before every `getfield`, `JvmOpsHeap.cpp`
  `emitProjection`) and is what per-layout classes need (typed receivers).
* **Type conversion during eco→jvm** (DialectConversion `TypeConverter`): `i64→i64`, `f64→f64`,
  `i32→i32`, `i1→i32`, `!eco.value` and every eco aggregate → `!jvm.ref<"java/lang/Object">`
  (D4: SSA aggregates are heap objects on the JVM). Every conversion is a pure retyping, never
  code (boxing is explicit `eco.box`/`eco.unbox`), so the `unrealized_conversion_cast`s the
  framework inserts between converted and not-yet-converted ops always cancel; the pass runs with
  `applyFullConversion` per function and no materialisation callback that emits JVM code, so any
  surviving cast is a bug that fails the pass. Region-carrying patterns call
  `convertRegionTypes` for block arguments (scf.while, joinpoint bodies). At this LLVM commit
  `ConversionConfig::allowPatternRollback = false` (one-shot conversion,
  `DialectConversion.h:1463`) is available and recommended for speed, since no pattern needs
  rollback.

### 2.3 Module structure

```mlir
module attributes {jvm.main_class = "eco/program/Main"} {
  jvm.class @"eco/program/P0" extends "java/lang/Object" access 49 source "eco-program" {
    jvm.field @"f~caf" : "Ljava/lang/Object;" access 10
    jvm.method @f "()Ljava/lang/Object;" access 9 { ... }            // SSA form
    jvm.method @"f~entry" "([Ljava/lang/Object;)Ljava/lang/Object;" access 9 stack
        locals [!jvm.array<!jvm.ref<"java/lang/Object">>] { ... }     // stack form
  }
  jvm.class @"eco/program/Main" extends "java/lang/Object" access 49 source "eco-program" {
    jvm.method @"<clinit>" "()V" access 8 { ... }
    jvm.method @main "([Ljava/lang/String;)V" access 9 { ... }
  }
}
```

* `jvm.class`: `Symbol, SymbolName, SymbolVisibility, SymbolTable, SingleBlock, NoTerminator,
  IsolatedFromAbove`; properties `sym_name` (internal name), `super_name`, `access`,
  `interfaces`, `source_file`. Member order in the body **is** the class-file order (fields and
  methods) and the emission order (constant-pool order).
* `jvm.field`: `sym_name`, `descriptor`, `access`; per-layout classes add typed instance fields
  (`"J"`, `"D"`, `"I"`, `"Ljava/lang/Object;"`), so this already covers them.
* `jvm.method`: `IsolatedFromAbove` (so method passes run in parallel), `sym_name`,
  `descriptor`, `access`, `stack` (unit), `locals` (`TypeArrayAttr`, stack form), discardable
  `eco.origin = @f` (the MLIR function, for diagnostics and `--emit-map`). An abstract/native
  method has an empty region. `<clinit>` must be `static ()V`; `<init>` non-static, result `V`.
  Symbol = JVM name, so a class cannot overload by descriptor; Eco never generates overloads,
  and external overloads (`Closure.apply`/`apply1`) are not symbols in the module.
* **References are nested symbol refs** `@"owner"::@member` plus the descriptor attribute.
  `verifySymbolUses` resolves the owner **from the module** (`SymbolTableCollection::lookupSymbolIn(module, root)`);
  the default `lookupNearestSymbolFrom` would search the enclosing `jvm.class` (it is a symbol
  table) and fail. If the owner is a `jvm.class` in the module, the member must exist, be a field
  or method as the op requires, have the same descriptor and the right staticness; an owner not
  in the module (`eco/runtime/*`, `eco/kernel/*`, the JDK) is trusted: a mismatch there is the
  JVM's `NoSuchMethodError`, which is today's contract too (JVM_KERN_001, checked by
  `jvm-check-kernel-abi.sh`).
* Constants: `jvm.iconst/lconst/fconst/dconst` (value attr; the encoder picks the form),
  `jvm.aconst_null`, `jvm.ldc_string` (UTF-8 `StrAttr`, verifier: ≤ 65,535 modified-UTF-8 bytes),
  `jvm.ldc_class`, `jvm.ldc_mh <kind> @owner::@m "desc"` (kind enum, `itf` unit attr),
  `jvm.ldc_mt "desc"`.
* Jar-level facts: `jvm.main_class` as a module attribute (it is decided by the structure pass
  and checked: the class must exist with `public static main([Ljava/lang/String;)V`). Class-Path,
  `Enable-Native-Access` and runtime bundling stay `JarJob` options: they describe packaging, and
  a file path in the IR would make the IR depend on the machine.

### 2.4 Verifier rules per op

| Op family | Rules |
|---|---|
| table-generated simple ops (arith, conversions, compares, array load/store, `arraylength`) | operand and result types fixed by the spec row (ODS); array ops: element type of `!jvm.array<T>` agrees with the opcode (C++) |
| `iconst/lconst/fconst/dconst` | attribute type equals result type |
| `ldc_*` | string length limit; method-handle kind vs `itf`; symbol check |
| `load/store/dup/pop/fallthrough` | stack form only (§2.1 rules) |
| `getstatic/putstatic/getfield/putfield` | descriptor parses; value kind agrees; receiver is `!jvm.ref<owner>` (checkcast first); symbol check incl. static vs instance |
| `invokestatic/virtual/special/interface` | descriptor parses; operand count = params (+ receiver); kinds/classes agree; result present iff not `V`; symbol check; `invokeinterface` owner is not an in-module class |
| `new` | result `!jvm.uninit<C>` |
| `invokespecial_init` | receiver `!jvm.uninit<C>`; ctor `@C::@"<init>"` returning `V`, or `@Super::@"<init>"` when the receiver is the `this` of an `<init>` of C; result `!jvm.ref<C>`; SSA form: the uninit value has exactly one use; stack form: optional `keep` operand (the `dup`ed copy) of the same type |
| `checkcast` | operand any reference; result class/array type gives the constant |
| `instanceof` | result i32 |
| `anewarray/newarray` | length i32; result array type |
| `goto` | SSA form: operand types = successor block-argument types (`BranchOpInterface`) |
| `if <cond>`, `if_icmp`, `if_acmp`, `ifnull`, `ifnonnull` | no successor operands (values reach joins only through `goto`); stack form: not-taken = next block |
| `tableswitch` | key i32; `low + n - 1` fits i32; ≥ 1 target; no successor operands |
| `lookupswitch` | key i32; `DenseI32ArrayAttr` keys strictly increasing, one per target |
| `return` | operand kind agrees with the enclosing method's descriptor result (none for `V`) |
| `athrow` | operand a reference |
| `jvm.method` | descriptor parses; SSA form: entry-block arguments = receiver + parameters with agreeing kinds; stack form: no block arguments, `locals` starts with the parameters' types, all stack rules |
| `jvm.class` | super/interfaces non-empty internal names; members unique (SymbolTable) |

Putting conditional-branch operands only on `goto` keeps phi elimination trivial and needs no
critical-edge splitting: every phi copy sits before a `goto`.

### 2.5 Invariants that become dialect rules, and phi lowering

* "Empty operand stack at every branch target" (D6, JVM_CGEN_002) becomes stack-form rule 2
  (empty at every block end) plus rule 1 (no block arguments), checked by the MLIR verifier.
* "Every local initialised at entry" becomes the `locals` table contract: the emitter writes the
  prologue for every non-parameter local (as `CodeBuilder` does today); a local has one type
  (rule 4). Alternative: make the prologue explicit ops written by `jvm-stackify` and give
  `CodeBuilder` an explicit-prologue mode. Recommendation: keep it implied; it is as mechanical
  as the frames and it keeps every stack-form fixture free of boilerplate.
* "Control does not fall off the end / every referenced label bound" is structural in MLIR
  (every block has a terminator; successors are blocks).
* Phis: `jvm-stackify` gives every block argument a local; for `jvm.goto ^b(%v1..%vn)` it pushes
  the n values and then stores them in reverse order, a parallel move, exactly as `storeParallel`
  does for `eco.jump` today (`JvmFunction.cpp:749-764`); a copy whose value already lives in the
  target local is dropped. Entry-block arguments become the parameter locals.

### 2.6 Control flow: where structure becomes a CFG

* **`eco.case`, `eco.joinpoint`/`eco.jump`, `scf.if`, `scf.while`, `scf.for`, `eco.list.filter_map`
  and `eco.expect` are converted directly to jvm blocks by their own conversion patterns** (split
  the block at the op, inline the regions before the continuation block, which takes the results
  as block arguments; terminators become `jvm.goto ^cont(...)`). Inlining region by region in
  order gives the same layout the lowering emits today (dispatch, region 0, region 1, …, end;
  while: head, before, after, exit).
* **Reuse of upstream `SCFToControlFlow`** for `scf.*` is possible (`scf→cf`, then `cf.br`→
  `jvm.goto` and `cf.cond_br`→`jvm.if ne` plus edge blocks for its operands) but not worth it:
  the three patterns are small (today ~150 lines), they would need trampolines because jvm
  conditionals carry no operands, and owning them keeps layout under our control. Optional
  `cf`→`jvm` patterns can later admit hand-written `cf` fixtures (today an error).
* **`EcoControlFlowToSCF` is not reusable as a pre-pass.** It would turn cases into
  `scf.index_switch` over `index` (with `arith.index_cast`), rewrite string cases into
  `eco.value.eq` chains and loop-shaped joinpoints into `scf.while` (which the JVM deliberately
  does not reproduce, `JvmFunction.cpp:814-819`), and it runs in a native-tuned position; the JVM
  must reproduce the *native* dispatch rule for a key matching no tag (JVM_CGEN_008), which the
  lowering does by evaluating the pass's applicability predicate (`loweredAsScfIf`,
  `JvmFunction.cpp:955-979`) without running it. Recommendation: move that predicate into a
  header shared with `EcoControlFlowToSCF.cpp` `CaseToScfIfPattern` so the two cannot drift; keep
  the JVM pattern for `eco.case`.
* No `cf` dialect stage is needed: eco/scf go straight to jvm terminators.

### 2.7 The pass pipeline

```
parse + verify (eco, func, arith, scf; or jvm)                        EcoJvmDriver
jvm-build-symbols      module analysis: SymbolMap (today's buildSymbolMap, unchanged)
convert-eco-to-jvm     module pass; per func.func IN PLACE, parallelFor over functions,
                       applyFullConversion: eco/arith/scf ops -> jvm SSA ops; eco.call ->
                       jvm.invokestatic @"<class>"::@<method> from the immutable SymbolMap;
                       runtime calls -> jvm.invokestatic @"eco/runtime/Rt"::@... ; func type -> converted
jvm-assemble-classes   module pass: jvm.class P0.. (partition from the map), CAF fields, move each
                       body into a jvm.method (Region::takeBody), closure entries, ~clo/~clo0,
                       K, G, Main <clinit> (type table) and main(String[]); erase func.func
jvm-peephole           (SSA, per method) box/unbox cancellation, dead pure ops, bool-diamond threading
jvm-stackify           (per method) rematerialise constants, schedule single-use trees, sink pure
                       chains, phi elimination, local allocation, block layout -> stack form
jvm-verify             mlir::verify (stack rules); also after every pass with --jvm-verify-each
emit                   per class, in parallel across classes: ClassWriter + CodeBuilder replay
jar                    JarWriter (unchanged)
```

Two ordering facts matter. (1) Bodies are converted while still inside `func.func`: if eco ops
were moved into a `jvm.method` first, eco's own `verifySymbolUses` (`EcoOps.cpp:70-80, 105-114`,
`lookupNearestSymbolFrom<func::FuncOp>`) would search the enclosing `jvm.class` and fail any
verification between passes. During conversion a `jvm.invokestatic @"eco/program/P3"::@g` names
a class that does not exist yet, which the "external owner is trusted" rule accepts; after
assembly the same reference is fully checked. (2) The conversion needs the symbol map for every
call; a nested function pass may not read sibling functions while they are rewritten, so it is
one module pass that builds the map and then converts functions with `parallelFor`, as
`EcoControlFlowToSCF` already does (`EcoControlFlowToSCF.cpp:1203-1234`).

`eco-jvmc` stages: `--emit=jar` (default) | `classes` | `jvm-mlir` (after assembly, SSA form) |
`jvm-stack-mlir` (after stackify); `-o -` prints MLIR to stdout. **Input**: a module whose
top level holds `jvm.class` ops is jvm input: SSA-form methods are stackified, stack-form ones
emitted as they are, so the emitter and the stackifier are each testable from hand-written
files; a mix of `func.func` and `jvm.class` is an error. Add `mlir::registerPassManagerCLOptions`
(`--mlir-print-ir-after-all`, `--mlir-timing`) and, during migration, `--jvm-path=bridge|ssa`.
`--emit-map` is computed from `eco.origin` and the member attributes, so it also works for the
SSA path.

### 2.8 TableGen organisation

The ~110 operand-free instructions (arithmetic, shifts, logic, conversions, compares, array
loads/stores, `arraylength`, `nop`) come from **one spec list** that gives mnemonic, C++ name,
opcode, operand types and result types; ODS builds operands with `!dag` and a `foreach` defines
the ops (validated). The same spec row feeds the emitter (`static cbOp()` returns the
`eco::jvm::Op` the builder emits, through the `SimpleInsn` op interface, so the emitter has one
line for all of them) and the verifier (ODS type constraints). `CodeBuilder` keeps its own
operand-type table as a second check; a unit test walks every `SimpleInsn` op and asserts that
`CodeBuilder` accepts it with the spec's types, so the two tables cannot drift. A custom
`mlir-tblgen` backend is not needed. The ~35 ops with inline operands, symbols or successors are
hand-written. 42 ops generate 13,084 lines of `JvmOps.cpp.inc` (≈310 per op); 150 ops ≈ 47k
lines, so use `add_sharded_ops`/`-op-shard-count=4` (available, `AddMLIR.cmake:158-170`).

Skeleton and representative ops (validated in the scratch except where marked):

```tablegen
def Jvm_Dialect : Dialect {
  let name = "jvm";
  let cppNamespace = "::eco::jvm::ir";
  let useDefaultTypePrinterParser = 1;
}
def Jvm_RefType : Jvm_Type<"Ref", "ref"> {
  let parameters = (ins StringRefParameter<"internal class name">:$className);
  let assemblyFormat = "`<` $className `>`";
}
def Jvm_ArrayType  : Jvm_Type<"Array", "array">   { let parameters = (ins "::mlir::Type":$elementType);
                                                    let assemblyFormat = "`<` $elementType `>`"; }
def Jvm_UninitType : Jvm_Type<"Uninit", "uninit"> { let parameters = (ins StringRefParameter<"">:$className);
                                                    let assemblyFormat = "`<` $className `>`"; }

// ---- one table for the operand-free instructions ----
def Jvm_SimpleInsnInterface : OpInterface<"SimpleInsn"> {
  let methods = [StaticInterfaceMethod<"", "::eco::jvm::Op", "cbOp", (ins)>,
                 StaticInterfaceMethod<"", "unsigned", "opcode", (ins)>];
}
class InsnSpec<string mnem, string cppName, int opc, list<Type> ins, list<Type> outs> {
  string Mnem = mnem; string Cpp = cppName; int Opcode = opc; list<Type> Ins = ins; list<Type> Outs = outs;
}
class Jvm_SimpleInsn<InsnSpec s> : Jvm_Op<s.Mnem, [Pure, Jvm_SimpleInsnInterface]> {
  let arguments = !dag(ins,  s.Ins,  !foreach(i, !range(!size(s.Ins)),  "x" # i));
  let results   = !dag(outs, s.Outs, !foreach(i, !range(!size(s.Outs)), "r" # i));
  let assemblyFormat = "operands attr-dict";
  let extraClassDeclaration = "static ::eco::jvm::Op cbOp() { return ::eco::jvm::Op::" # s.Cpp # "; }\n"
                              "static unsigned opcode() { return " # s.Opcode # "; }";
}
defvar SimpleInsns = [
  InsnSpec<"ladd", "LAdd", 0x61, [I64, I64], [I64]>,     // (1) arithmetic
  InsnSpec<"lshl", "LShl", 0x79, [I64, I32], [I64]>,
  InsnSpec<"i2l",  "I2L",  0x85, [I32],      [I64]>,
  InsnSpec<"lcmp", "LCmp", 0x94, [I64, I64], [I32]>,
  // ... ~110 rows
];
foreach s = SimpleInsns in def Jvm_ # s.Cpp # Op : Jvm_SimpleInsn<s>;   // -> class LAddOp, ...

// (2) getfield
def Jvm_GetFieldOp : Jvm_Op<"getfield", [DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let arguments = (ins Jvm_RefType:$object, SymbolRefAttr:$field, StrAttr:$descriptor);
  let results = (outs Jvm_Value:$r);
  let assemblyFormat = "$object `,` $field $descriptor attr-dict `:` type($object) `->` type($r)";
  let hasVerifier = 1;
}
// (3) invokestatic with a symbol reference (invokevirtual/special/interface share the class)
class Jvm_InvokeOp<string mnem> : Jvm_Op<mnem, [DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let arguments = (ins SymbolRefAttr:$callee, StrAttr:$descriptor, Variadic<Jvm_Value>:$args,
                       UnitAttr:$itf);                                   // itf: not in the scratch
  let results = (outs Optional<Jvm_Value>:$r);
  let assemblyFormat = "$callee `(` $args `)` $descriptor attr-dict `:` functional-type($args, $r)";
  let hasVerifier = 1;
}
def Jvm_InvokeStaticOp : Jvm_InvokeOp<"invokestatic">;
// (4) new + invokespecial <init>
def Jvm_NewOp : Jvm_Op<"new"> {
  let results = (outs Jvm_UninitType:$r);
  let assemblyFormat = "attr-dict `:` qualified(type($r))";
}
def Jvm_InvokeSpecialInitOp : Jvm_Op<"invokespecial_init", [AttrSizedOperandSegments,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  // SSA: `%o = jvm.invokespecial_init %u(%a) @C::@"<init>" "(J)V"`. Stack: `keep %u1, %u2(...)`:
  // %u1 is the dup'ed copy below the receiver; %o replaces it on the stack (invokespecial's effect).
  let arguments = (ins Optional<Jvm_UninitType>:$kept, Jvm_UninitType:$receiver,
                       Variadic<Jvm_Value>:$args, SymbolRefAttr:$ctor, StrAttr:$descriptor);
  let results = (outs Jvm_RefType:$r);
  let assemblyFormat = [{ (`keep` $kept^ `,`)? $receiver `(` $args `)` $ctor $descriptor attr-dict
      `:` (`keep` type($kept)^ `,`)? type($receiver) (`,` type($args)^)? `->` type($r) }];
  let hasVerifier = 1;
}
// (5) checkcast
def Jvm_CheckCastOp : Jvm_Op<"checkcast"> {
  let arguments = (ins Jvm_AnyRef:$x);
  let results = (outs Jvm_AnyRef:$r);
  let assemblyFormat = "$x attr-dict `:` type($x) `->` type($r)";
}
// (6) a conditional branch
def Jvm_Cond : I32EnumAttr<"Cond", "", [I32EnumAttrCase<"eq",0>, I32EnumAttrCase<"ne",1>,
    I32EnumAttrCase<"lt",2>, I32EnumAttrCase<"ge",3>, I32EnumAttrCase<"gt",4>, I32EnumAttrCase<"le",5>]>;
def Jvm_IfICmpOp : Jvm_Op<"if_icmp", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let arguments = (ins Jvm_Cond:$cond, I32:$lhs, I32:$rhs);
  let successors = (successor AnySuccessor:$taken, AnySuccessor:$notTaken);
  let assemblyFormat = "$cond $lhs `,` $rhs `,` $taken `,` $notTaken attr-dict";
}
// (7) tableswitch / lookupswitch
def Jvm_TableSwitchOp : Jvm_Op<"tableswitch", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let arguments = (ins I32:$key, I32Attr:$low);
  let successors = (successor AnySuccessor:$defaultDest, VariadicSuccessor<AnySuccessor>:$targets);
  let assemblyFormat = "$key `low` $low `default` $defaultDest `[` $targets `]` attr-dict";
  let hasVerifier = 1;
}
def Jvm_LookupSwitchOp : Jvm_Op<"lookupswitch", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let arguments = (ins I32:$key, DenseI32ArrayAttr:$keys);
  let successors = (successor AnySuccessor:$defaultDest, VariadicSuccessor<AnySuccessor>:$targets);
  let assemblyFormat = "$key `keys` $keys `default` $defaultDest `[` $targets `]` attr-dict";
  let hasVerifier = 1;
}
// (8) constants
def Jvm_LConstOp : Jvm_Op<"lconst", [Pure, ConstantLike]> {
  let arguments = (ins I64Attr:$value);  let results = (outs I64:$r);
  let assemblyFormat = "$value attr-dict";
}
def Jvm_LdcStringOp : Jvm_Op<"ldc_string", [Pure]> {
  let arguments = (ins StrAttr:$value);  let results = (outs Jvm_RefType:$r);
  let assemblyFormat = "$value attr-dict `:` type($r)";
}
// stack-form only
def Jvm_LoadOp  : Jvm_Op<"load">  { let arguments = (ins I32Attr:$local); let results = (outs Jvm_Value:$r);
                                    let assemblyFormat = "$local attr-dict `:` type($r)"; }
def Jvm_StoreOp : Jvm_Op<"store"> { let arguments = (ins Jvm_Value:$value, I32Attr:$local);
                                    let assemblyFormat = "$value `,` $local attr-dict `:` type($value)"; }
def Jvm_FallthroughOp : Jvm_Op<"fallthrough", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let successors = (successor AnySuccessor:$dest);  let assemblyFormat = "$dest attr-dict";
}

// ---- structure ----
def Jvm_ClassOp : Jvm_Op<"class", [Symbol, SymbolName, SymbolVisibility, SymbolTable, NoTerminator,
                                   SingleBlock, NoRegionArguments, IsolatedFromAbove]> {
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$super_name, I32Attr:$access,
                       DefaultValuedAttr<StrArrayAttr, "{}">:$interfaces, OptionalAttr<StrAttr>:$source_file);
  let regions = (region SizedRegion<1>:$body);
  let assemblyFormat = [{ ($sym_visibility^)? $sym_name `extends` $super_name `access` $access
      (`implements` $interfaces^)? (`source` $source_file^)? attr-dict-with-keyword $body }];
}
def Jvm_FieldOp : Jvm_Op<"field", [Symbol, SymbolName, SymbolVisibility, HasParent<"ClassOp">]> {
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$descriptor, I32Attr:$access);
  let assemblyFormat = "($sym_visibility^)? $sym_name `:` $descriptor `access` $access attr-dict";
  let hasVerifier = 1;
}
def Jvm_MethodOp : Jvm_Op<"method", [Symbol, SymbolName, SymbolVisibility, HasParent<"ClassOp">,
                                     IsolatedFromAbove]> {
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$descriptor, I32Attr:$access, UnitAttr:$stack,
                       OptionalAttr<TypeArrayAttr>:$locals);
  let regions = (region AnyRegion:$body);
  let assemblyFormat = [{ ($sym_visibility^)? $sym_name $descriptor `access` $access
      (`stack` $stack^)? (`locals` $locals^)? attr-dict-with-keyword $body }];
  let hasVerifier = 1;  let hasRegionVerifier = 1;
}
```

Access flags as a raw `I32Attr` keep the dump short; a `BitEnumAttr` (`public|static|final`) is
nicer to read and costs nothing at run time; either is fine (recommend the bit enum for the
production dialect).

### 2.9 The scratch experiment and LLVM-24 pitfalls

`/tmp/jvm3/rb/`: `JvmMini.td` (42 ops: 13 table-generated, structure, constants, locals, fields,
invokes, new/init, checkcast, goto/fallthrough/if/if_icmp/tableswitch/lookupswitch, return,
athrow), `JvmMini.cpp` (dialect, verifiers, symbol checks, stack-form verifier, a stack-form
emitter on the repo's `ClassFile.cpp`/`CodeBuilder.cpp` compiled read-only, a benchmark),
`build.sh` (mlir-tblgen + clang++-14 `-std=c++20`, links MLIRParser/AsmParser/BytecodeReader/IR/
Support/interfaces/LLVMSupport), `t/stack.mlir`, `t/ssa.mlir`, `t/neg/*.mlir`.

Results:

* `t/stack.mlir` (class `rb/Main`: static field, `add(JJ)J`, a loop `sum(I)J` with a backward
  `if_icmp`, `main` with `getstatic System.out`, `invokestatic` of in-module methods, `putstatic`,
  `new StringBuilder; dup; invokespecial <init>` via `keep`, `invokevirtual append/toString`, a
  store of a String into an Object local, `checkcast`, `tableswitch low 54`, `lookupswitch` with
  keys `[-2147483648, 55, 2147483647]`, fall-through blocks): parsed, verified, printed, reparsed
  and **printed identically**; emitted one `CodeBuilder` call per op; `java -Xverify:all -cp
  t/classes rb.Main` printed `42`, `sum(10)=55`, `tableswitch hit 55`, `lookupswitch hit 55`,
  exit 0. `javap -c` of `sum` shows exactly the ops plus the implied prologue
  (`iconst_0; istore_1; lconst_0; lstore_2`).
* `t/ssa.mlir` (SSA form: entry-block parameters, `lcmp` + `if_icmp` diamond joining through
  `jvm.goto ^join(%a : i64)`, a getstatic of an in-module CAF field, calls to in-module and
  external (`eco/runtime/Rt`) methods, `ldc_mh`, `checkcast` + `getfield` on `eco/runtime/Cons`,
  `tableswitch`): verified and round-tripped.
* Negative cases, each with the intended diagnostic: wrong descriptor at a use (`argument 1 has
  type 'i64', the descriptor says I`), use descriptor differing from the in-module definition
  (`@P::@g has descriptor (J)J, the use says (J)I`), missing member (`class "eco/program/P0" has
  no member "nope"`), static/instance mismatch, `getfield` receiver of another class (`insert a
  jvm.checkcast`), Object passed for a String parameter (same hint), phi type mismatch
  (BranchOpInterface), stack form: swapped operands (`operand 0 is not at its place on the
  operand stack`), value used twice, value left on the stack, not-taken successor not next,
  load type differing from the local table.
* Benchmark (`jvm-mini --bench 1000`, one thread for building): 1,000 stack-form methods,
  4,997,000 ops: build 1.03 s, `mlir::verify` 0.20 s, emit through `CodeBuilder` 0.20 s,
  peak RSS 628 MB (~125 bytes per op).

Pitfalls at this LLVM commit (24.0.0git):

1. **The `Symbol` trait no longer supplies the name/visibility accessors.** An op with only
   `Symbol` fails to compile (`no member named 'getNameAttr'`). Add the new native traits
   `SymbolName` and `SymbolVisibility` and an `OptionalAttr<StrAttr>:$sym_visibility`, as
   `func.func` does (`FuncOps.td:256-258`; `SymbolTable.h:452-500`).
2. **Strict properties** (already noted in `Ops.td:44-47`): a custom assembly format names every
   inherent attribute; `attr-dict` prints only discardable ones.
3. **Nested symbol references resolve from the nearest symbol table** — inside a `jvm.class` that
   is the class. Resolve `@owner::@member` explicitly from the module
   (`SymbolTableCollection::lookupSymbolIn(module, ref.getRootReference())`). Symbol names with
   `/`, `<`, `>`, `~` print and parse fine as quoted `@"..."`.
4. A `TypeDef`-constrained result/operand printed with `type($x)` is printed in the stripped
   form (`jvm.new : <"java/lang/StringBuilder">`), which reparses but reads badly; use
   `qualified(type($x))` in formats.
5. An `Optional` operand needs its type in the format (not inferrable) — `(`keep` type($kept)^ `,`)?`.
6. `DenseI32ArrayAttr` in a property format prints and parses as `[a, b, c]` (not `array<i32: …>`);
   it carries the full i32 range, which is what JVM switch keys need (64-bit tags never reach a
   JVM switch: `lowerCase` compares long keys with `lcmp`, `JvmFunction.cpp:1032-1042`).
7. Ops are built with the static `Op::create(builder, loc, …)`; ops whose result type is
   buildable still need the type argument in some generated builders (`LConstOp::create(b, loc,
   b.getI64Type(), attr)`).
8. ODS has no `StrAttrOf`-style enum of strings; use `I32EnumAttr` (needs `-gen-enum-decls/defs`).
9. Variadic successors without successor operands need no `VariadicOfVariadic`; giving switches
   successor operands (as `cf.switch` does) would require `VariadicOfVariadic` +
   `case_operand_segments` and a custom printer: one more reason to keep operands on `goto` only.

## 3. Migration strategy

### 3.1 Can the dialect pipeline be byte-identical?

Byte identity needs, for every class: the same member order (fields interleaved with methods
exactly as added, §1.3), the same constant-pool insertion order (§1.4), the same instruction
sequence (forwarding, sinking, rematerialisation, `condToBool` shapes, the case dispatch
sequences, the switch choice, duplicate-tag elision), the same local declaration order and slot
sharing (the linear scan's interval order and tie-breaks, `JvmFunction.cpp:526-559`), and the
same unreachable-code and label pattern (frames).

* **Through the bridge: yes, realistic, and it should be the gate.** `JvmStackBuilder` offers
  `CodeBuilder`'s API (`newLocal`, `newLabel`, `bind`, `reachable`, `iconst`, …) and keeps a
  stack of SSA values: an instruction pops its operands from it and pushes its results, `newLocal`
  appends to the method's `locals`, a label is a block, `bind` appends the block (with a
  `jvm.fallthrough` from a reachable predecessor), a branch ends the block and opens the next,
  and `reachable()` mirrors `CodeBuilder.cpp:707-709`. A `ClassWriter` facade creates
  `jvm.class`/`jvm.field`/`jvm.method` in call order. The seven `Jvm*.cpp` files change their
  builder type and little else. The emitter replays the same `CodeBuilder`/`ClassWriter` calls in
  the same order (a bound-but-unreferenced label emits no bytes and no frame, so binding every
  block is harmless; code after an unconditional transfer still gets its `FramePoint`), so every
  byte follows. What can differ: internal-error messages that `CodeBuilder` raised mid-lowering
  (`cb.hasError()` at `JvmFunction.cpp:572`) now surface at emission with the method name; no
  passing program is affected.
* **Through the SSA conversion + stackifier: not realistically.** Today's decisions are defined on
  eco-op boundaries (`endsWithPop`/`firstPushedOperand` name eco ops; positions are eco pre-order
  numbers; aliases are defined by scf result/argument pairs). After conversion those boundaries
  are gone; reproducing them would mean carrying eco-op markers through conversion and writing a
  "compat" stackifier with the old heuristics, which would freeze the very code the new
  architecture is meant to improve. The right criterion there is mechanical but weaker:
  1. identical `--emit-map` symbol map and identical `javap -p -constants`-free member listing
     (classes, fields, methods, descriptors, flags) for the corpus and the compiler;
  2. every functional gate (below) passes, and the bootstrap fixed point holds;
  3. size budget: total code bytes per program ≤ 102% of the bridge's, no method over 60,000
     bytes, compiler jar code ≤ 102%;
  4. a differential report (per-method normalised `javap -c` diff counts, bridge vs SSA) is
     produced and reviewed, not gated.

### 3.2 Step order and size

| Step | Content | New/changed lines (est.) | Gate |
|---|---|---|---|
| 1 | Dialect (TD + C++ verifiers, types, symbol checks, stack verifier), emitter (stack form → `ClassWriter`/`CodeBuilder`), `eco-jvmc` jvm input + `--emit=classes`; `test/jvm/dialect/` fixtures | TD ~700, C++ ~1,300, emitter ~450, driver ~200 | new fixtures: round trip, negative verifier, emit + `-Xverify:all` run; `jvm-classfile-test` |
| 2 | Bridge: `JvmStackBuilder` + class facade; lowering produces stack-form jvm, `--emit=jvm-stack-mlir`; delete direct `CodeBuilder` use from the lowering | facade ~550; `Jvm*.cpp` ~150 mechanical edits | **byte-identical** jars for all corpus programs, the compiler's MLIR, `test/jvm/lowering`, the 235 fixtures; all existing gates |
| (2b) | Per-layout classes may land here on the bridge (new/`<init>`/putfield are already `CodeBuilder` calls) if the schedule needs them before step 5 | — | behavioural gates |
| 3 | SSA path, straight-line: type converter, `convert-eco-to-jvm` patterns for scalar, heap, call, list ops (`--jvm-path=ssa`), plus a first `jvm-stackify` (remat, tree scheduling, local allocation by CFG liveness, layout) | patterns ~2,200 (today's op files are 1,538), stackify ~900 | conversion fixtures (`--emit=jvm-mlir`), stackify fixtures, programs without region ops run |
| 4 | Control flow: `eco.case` (both dispatch rules), joinpoint/jump, scf.if/while/for, filter_map, expect, CAF prologue; phi elimination | ~700 | `case-dispatch`, `joinpoints`, `control` fixtures; E2E tier on `--jvm-path=ssa` |
| 5 | `jvm-assemble-classes` (partition, CAF/intern fields, entries, K, G, Main/type table) on the SSA path; switch the default to SSA; delete the bridge and `FunctionLowerer` | ~600 (reuses `JvmSymbols.cpp`, `JvmTypeTable.cpp`) | §3.1 weaker criterion on corpus + compiler; bootstrap fixed point |
| 6 | Optimisations: box/unbox cancellation, bool-diamond threading, dead pure ops, better scheduling | ~400 | size/perf measurements; all gates |

Total new code ≈ 8–9k lines; removed ≈ 2.9k (`JvmFunction.cpp` 1,347 + the op files once the
conversion replaces them). The class-file library (`ClassFile`/`CodeBuilder`/`JarWriter`,
2,328 lines) stays as the emitter's encoder.

**Build time.** One new TableGen target (`JvmOpsIncGen`) and ~47k generated lines; the scratch
TU with 42 ops, verifiers and emitter compiled in ~12 s at `-O1`; sharding the op definitions
4 ways keeps each TU near that. `EcoJvmDriverStatic` gains `MLIRPass`, `MLIRTransformUtils`
(DialectConversion), `MLIRControlFlowInterfaces`, `MLIRSideEffectInterfaces`; the unified `eco`
already links them for the native pipeline, so only `eco-jvmc`'s link grows.

**Lowering time for the compiler** (59k functions, ~900k eco ops, ~4.4 M instructions from the
7.86 MB of code; today ~4 s). Bridge: building ~4.5 M stack ops costs ~1 s single-threaded
(scratch: ~200 ns/op), verification ~0.2 s, emission ≈ today's `CodeBuilder` work: expect
4–5.5 s, back to ~4 s if classes are lowered and emitted in parallel (classes are independent).
Memory: +~550 MB if the whole stack-form module is kept; stream (emit and erase each class) in
`--emit=jar` mode. SSA path: DialectConversion costs a few µs per converted op (estimate, not
measured): ~2–4 s CPU for the conversion and ~1 s for stackify, run per function/method in
parallel on 12 cores; expect ≤ 6 s wall. Measure in step 3 with `--mlir-timing`.

## 4. Test strategy

* **New `test/jvm/dialect/`** with a small runner `run-jvm-dialect-tests.js` reusing
  `test/scripts/jvm-fixtures/checks.js` (the ordered FileCheck port: CHECK, -NOT, -DAG, -SAME,
  -NEXT, -LABEL) and a RUN grammar extended from `runlines.js` with `%eco-jvmc`:
  * `// RUN: %eco-jvmc %s --emit=jvm-mlir | %FileCheck %s` — conversion fixtures (eco in, SSA jvm
    out): one per op group, the dispatch rules, the CAF prologue, wide functions, closures;
  * `// RUN: %eco-jvmc %s --emit=jvm-stack-mlir | %FileCheck %s` — stackify fixtures (jvm SSA in,
    stack form out: local numbering, remat, phi copies, layout);
  * `// RUN: %eco-jvmc %s --emit=classes | %java` with `// CHECK:` output — emitter fixtures
    from hand-written stack form, run with `-Xverify:all` (the scratch `t/stack.mlir` is the
    first one), plus `javap -c` FileCheck for encoding choices (`ldc_w` past index 255, `goto_w`
    relaxation, `wide` loads, `tableswitch` padding, lead `nop`);
  * `// RUN: not %eco-jvmc %s | %FileCheck %s` — verifier negatives (the `t/neg` set and every
    rule of §2.4).
  Register them in `test/jvm/fixtures-manifest.tsv` (JVM_TEST_004 requires a row per fixture
  directory it covers, or extend its scope).
* **Regression gates, in order of cost:** `jvm-classfile-test` (encoder unchanged);
  `jvm-lowering-test` (16 fixtures; it already lowers twice and compares jars, checks `// MAP:`);
  `run-jvm-fixtures.js` (235 run rows: 198 executable, 37 verifier-negative); the E2E tiers
  (`e2e` 1,913/1,919 passing, `stress` 115/115); `jvm-bootstrap` (M1 = M2 and identical jars).
* **The step-2 byte-identity gate** is a script, not a runner change: for every
  `build/test-jvm/corpus/jvm/**/<Test>.mlir` program (≈1,800; the directory also holds `.gen.mlir`
  and `.ecoc.mlir` siblings, 5,577 files) and for the compiler's MLIR, run the old `eco-jvmc`
  (a saved copy) and the new one and `cmp` the jars; report the first differing class and
  `javap -c -p` diff. Keep it as `test/scripts/jvm-compare-lowerings.sh old new` for the SSA
  step, where it reports instead of gating.

## 5. Risks and open questions

| # | Risk / question | Recommendation |
|---|---|---|
| R1 | Is the bridge (step 2) acceptable given that the final architecture is conversion passes? | Yes: it gives a byte-identical proof of the dialect and emitter on the whole corpus before anything behavioural changes, and it unblocks per-layout classes early. Delete it in step 5. |
| R2 | Per-layout classes: land on the bridge (2b) or wait for the SSA path (after 5)? | If they are the phase's main deliverable, land them on the bridge right after step 2 and port them in step 3/4; otherwise after step 5, where typed references and `checkcast` placement are natural conversion patterns. |
| R3 | Stackifier quality: code size and the 64 KB limit (corpus max ~55 KB per README; compiler max 23.7 KB) | Gate on max method ≤ 60,000 bytes and total ≤ 102%; keep remat of constants and wide-argument reads; let stackify sink pure chains like today's projection sinking. |
| R4 | DialectConversion speed/memory on the 900k-op module | One-shot conversion (`allowPatternRollback=false`), per-function `parallelFor`, stream emission per class; measure in step 3. |
| R5 | Pool-overflow retry needs a full re-lowering | Keep the driver retry (never fires today: max pool 5,674 vs 65,534); later let the emitter report exact pool use and split classes with a jvm→jvm pass that moves methods and rewrites symbol uses. |
| R6 | Reference-class strictness may be too strict for runtime-returned subtypes (e.g. `Rt.cons` returns `Cons`, stored in Object) | Kind check strict, class check "equal or Object", plus declared supers of in-module classes; anything else needs an explicit `checkcast` (which the JVM verifier would demand anyway). |
| R7 | `new`/`<init>` modelling (uninitialised values) | `!jvm.uninit<C>` + `jvm.invokespecial_init` (validated, incl. `keep` in stack form); allow the super-constructor form only on `this` in `<init>`. |
| R8 | One op set, two forms: misuse (a `jvm.load` in SSA form) | Each stack-only op checks its parent method's form in its verifier (cheap); the pipeline verifies after stackify. |
| R9 | Invariants to update | JVM_CGEN_002 (bodies are CFGs in the jvm dialect; the uniform-frame rule becomes stack-form rules 1–4), JVM_CGEN_005 (the measures move to `jvm-stackify`), JVM_CGEN_007 (determinism includes pass order and `parallelFor` merging), plus a new JVM_CGEN rule for "stack form is one instruction per op". |
| R10 | `loweredAsScfIf` duplication with `EcoControlFlowToSCF` | Move the predicate to a shared header in this phase (a native-side refactor with no behaviour change). |
| R11 | Exceptions/`invokedynamic` | Not needed (none emitted today); the dialect leaves room (`jvm.method` attributes for an exception table, `jvm.invokedynamic` with a bootstrap symbol) but should not build them speculatively. |
| R12 | LLVM churn (Symbol trait split, strict properties, `create` builders) | Pin to the repo's LLVM like the eco dialect; the scratch build script is a 30-second canary for the next LLVM bump. |
| Q1 | Prologue explicit or implied? | Implied by `locals` (emitter), as today; revisit only if a fixture needs to pin it. |
| Q2 | Should stack form be a stable fixture format? | Yes for the emitter and stackify fixtures; the bridge's output is exactly stack form, so `--emit=jvm-stack-mlir` dumps of today's lowering become reference material. |
| Q3 | Dialect C++ namespace and location | `eco::jvm::ir`, files under `runtime/src/codegen/jvm/{dialect,conversion,transforms,emit}/`; `EcoJvmClassFile` stays MLIR-free. |
