# JVM Backend

The JVM backend runs Eco programs on a Java virtual machine. It starts from the same eco-dialect bytecode that the native back end reads, lowers it directly to Java class files with a C++ tool, `eco-jvmc`, and runs the result on a small Java runtime and a Java port of the elm/core kernels. It exists to show that the compiler's output describes an Elm program completely enough for a second, very different target: one with no tagged words, no unboxed heap slots under the program's control and a garbage collector Eco does not write. Today it covers programs that use only elm/core (plus the `Html.text` stub every test's `main` calls) and `Platform.worker` programs without ports, and it is a standalone tool beside `eco`, not yet an output kind of `eco make`.

## What it is and what it is not

The backend has four parts. A compiler configuration profile makes the compiler emit only the operations a JVM can represent. The lowering, in `runtime/src/codegen/jvm/`, parses and verifies a module with the eco dialect and writes one jar. A Java runtime, `eco.runtime`, holds the value classes, closures, equality, comparison, the debug printer and the program entry. And a Java kernel, `eco.kernel.elm` with the scheduler in `eco.kernel.platform`, implements the elm/core kernel functions the compiler calls. Generated code and the runtime jar run together with `java -cp eco-runtime.jar:program.jar eco.program.Main`.

The pieces are deliberately not a second compiler. The front end, the type checker, monomorphization, the global optimizer and MLIR generation are the native path's, unchanged, and run in the same process that builds native programs. Only the configuration differs. The backend is also not a translation to Java source: the lowering writes bytecode, which keeps it one step from the dialect and lets it control the JVM's verifier rules exactly.

What is out of scope says as much about the design as what is in. Ports, elm/json, elm/bytes, eco/system, the rest of elm/html, the bootstrap, performance work and packaging for Windows and macOS are not supported. A program that needs one of them fails visibly: the lowering rejects any kernel that is not an `Elm_Kernel_*` kernel, and an `Elm_Kernel_*` function the Java side lacks, elm/json's for example, is a link error when the call first runs, never a silent fallback.

## The governing ideas, carried to a second target

[THEORY.md](../../../THEORY.md) says the compiler decides every cross-operation fact once and the back end transcribes it, that one dialect is the only thing that crosses from Elm to C++, and that a value's forms are four independent models linked only by numbered rules. The JVM backend keeps all three, and each one shapes a part of it.

### The compiler decides, the backend transcribes

The JVM cannot hold a tag in the bits of a reference, so the native default configuration, which packs small constructors and `Maybe` into machine words, emits operations a JVM cannot lower. The tempting fix is a JVM-specific pass that undoes those decisions after the fact. That would be a second derivation of the representation, the exact thing the theory forbids. Instead the JVM path compiles with a named profile (`test/jvm/eco-jvm-profile.json`) that switches those decisions off in the compiler, where they are made. Every switch is ordinary compiler configuration and puts a token into the settings hash, so artifacts built for the JVM are never reused for a native build or the other way round.

The profile turns off the value-word representations (`repr.taggedUnions`, `repr.nullableMaybe`, `repr.nullableUser`, `repr.eraseWrappers`, `repr.eraseUnboxed`, `repr.sretCtors`), multi-result functions and their relatives (`sretResults`, `sretFresh`, `sretTailFuncs`, `psplitParams`), SSA aggregates (`aggPromote`), hashing (`hashIntrinsic`, `hashedSpine`), byte fusion, `kernelGcLeaf`, the JsArray callback templates (`arrayTemplates`), and the span sequences (`spanIntrinsics`). Under it the corpus contains no value-word operation, no multi-result function, no aggregate type and only one span operation, String length.

`spanIntrinsics` is the one switch the JVM work added to the compiler. Without it, String and Array kernels compile to cursor loops over native string and array layouts. Its default is on, and it adds its hash token only when off, so native builds and their cache keys are exactly as they were (SPAN_020).

One switch stays on for a semantic reason. Eco's `List.map` calls its callback first element first, the reverse of elm/core's definition through `foldr`, and `Debug.log` inside a callback makes that order visible. The compiler gives that order only through its `eco.list.*` template operations, which it emits only with `list.chunks` on. So the profile keeps `list.chunks`, and the JVM lowers each template over plain cons lists, reproducing the native expansion's callback order rather than its chunked memory layout (JVM_LIST_001). The lowering ignores the attribute that marks a program as chunk-aware.

### One dialect

The lowering is C++ beside the native back end, not Java, so that the MLIR bytecode has exactly one reader. MLIR bytecode is not a stable interchange format outside MLIR's own libraries, and a second reader written in Java would drift from the dialect. `eco-jvmc` links the eco dialect, its verifiers and MLIR's parser, and nothing of the LLVM lowering. The cost of that choice is a hand-written class-file writer, which is small because the JVM specification pins the format exactly and the JVM's own verifier checks every class the writer produces.

The lowering accepts a fixed set of operations and rejects every other one with an error that names the operation, the function and, where one is known, the profile switch that removes it (JVM_CGEN_003). A lowering that skipped an unknown operation would produce a program that runs and does something else, and nothing would notice.

### Two representations instead of four

Natively a value has an ABI form, an SSA form, a heap form and a logical form, and the bugs the theory warns about come from one phase inferring one form from another. The JVM collapses the four to two, and names them so that nobody infers either from the other (JVM_REP_001):

| Elm value | In a method and at calls | In a field, closure slot, array or kernel `Object` parameter |
|---|---|---|
| Int | `long` | `java.lang.Long` |
| Float | `double` | `java.lang.Double` |
| Char | `int` (code point) | `eco.runtime.ElmChar` |
| Bool | `int` 0 or 1 for an `i1` | `Boolean.TRUE` or `Boolean.FALSE` |
| everything else | `java.lang.Object` | `java.lang.Object` |

The SSA and ABI models coincide because a JVM method's parameters are just its first locals. The heap model is uniform: every field is boxed, so the layout attributes the compiler writes for the native heap (`slot_kinds`, `unboxed_bitmap`, `head_kind`) are never read, and a construct boxes each operand by its own SSA type while a projection unboxes to its own result type (JVM_REP_004). That is not an inference from the native heap model; it is a separate rule, and it is the only one. Specialized unboxed classes would be faster, and they are left for later because they would bring back a layout decision the JVM path does not need yet.

The logical model keeps the native identities where they are observable. One `Empty` object stands for `()`, `{}`, `[]`, `Nothing` and `""`, as the native word `0x6` does, and no zero-length string, empty record or zero-field constructor object ever exists beside it (JVM_REP_002). A nullary constructor is one interned object per tag. Bool objects are only the two canonical `Boolean` constants (JVM_REP_003). `eco.get_tag` returns native's numbers. A JsArray is a plain `Object[]`, and the empty JsArray is a zero-length array, not `Empty`, because natively an empty array is a heap object too (JVM_REP_005).

### What replaces the collector's concerns

Much of the native back end exists for Eco's moving collector: statepoints, a separate address space for heap pointers, fencing of integers derived from pointers, leaf stamps and nursery capacity checks. None of it applies on the JVM, whose collector finds roots in typed stack frames on its own. What remains of the theory's first idea is the property the collector depended on, and the JVM backend keeps it: objects are immutable once published. Value classes have only final fields. The single exception is a closure's captured slots, which are wired for self-capture and mutually recursive groups inside the operation that creates them, before anything else can see the closure (JVM_CLOSURE_001). Arrays from the kernel are copied, never written after return.

The JVM's own type checker takes the place of the statepoint discipline as the thing the code generator must satisfy. Every class carries stack-map frames, and the verifier rejects a method whose frames disagree with its code. The lowering satisfies it by construction rather than by analysis, as described under control flow below.

## Lowering

The lowering has two passes over a module, and the order is the design: every signature is fixed before any body is lowered.

The first pass builds a symbol map. Every function gets its class, method name and JVM descriptor from its MLIR function type alone, and every call, closure entry and memo field later resolves through that map, so each signature has exactly one derivation (JVM_CGEN_001). Defined functions are placed in module order into classes `eco/program/P0`, `P1` and so on, each class under an estimated budget of constant-pool entries and methods; if a class still overflows its constant pool, the budget is halved and the partition redone. Method names are the MLIR symbols with the characters the JVM forbids escaped injectively. A direct call checks its operand and result types against the callee's declaration, a check the native lowering does not make, because on the JVM a mismatch would otherwise surface as a verifier error far from its cause.

The second pass lowers each function to one static method. Operations are emitted in order: load the operands, compute, store the result. The lowering builds no expression trees; correctness came first. Three local measures keep large functions small enough, described under limits below.

### Closures and calls

A function value is one runtime class, `Closure`, holding a method handle to a generated generic entry of type `(Object[]) -> Object`, its stage arity and the values applied so far. For every function used as a closure the lowering emits that entry, which unboxes each slot to the target's parameter type, calls the typed static method and boxes the result: the JVM counterpart of the native typed closure wrapper. Every application, in generated code and in the kernels, goes through one generic `Closure.apply`, which handles under-, exact and over-saturation from the closure alone. The compiler's call hints (`remaining_arity`, the fast-evaluator and capture-ABI attributes, the stage hint) are not read. Generic apply is always correct, and a fast path that trusted an attribute the runtime does not check would be a second place deciding how a call is made.

Native code interns a closure that captures nothing, so two references to the same top-level function are the same object, and that identity is observable through equality's identity fast path. The JVM keeps it: a capture-free closure of arity at most 20 is one object per target per program, made on first use and cached in a static field (JVM_CLOSURE_002).

A function whose parameters need more than the JVM's 255 slots takes one `Object[]` of boxed arguments instead (JVM_CGEN_004). Memoized top-level values (CAFs) keep their value in a private static field beside their method: the method returns the field when it is set and otherwise computes, stores and returns it (JVM_CGEN_006).

### Control flow and the frame discipline

Compiler output has single-block function bodies whose control flow is nested regions: `eco.case`, `scf.while` and `scf.if`. There are no jumps or join points, and the lowering treats one as an error. Each region is lowered in place with labels. A case dispatches on the constructor tag through a table or lookup switch, on an `i1` directly, on an Int by comparison, and on a String by string equality against its patterns; its last region is the default. A while loop becomes a backward branch, so Elm's tail recursion does not grow the Java stack.

The JVM verifier needs a stack-map frame at every branch target, describing the type of every local and every operand-stack slot there. Computing frames from liveness is where class-file writers usually go wrong. The lowering avoids the problem with one discipline that the class-file writer enforces (JVM_CGEN_002). Every local is initialised in a prologue at method entry. The operand stack is empty at every label and every branch, and the writer rejects a violation. So every frame is the same: all declared locals at their declared types, and an empty stack. Locals are shared between values of the same type whose live ranges do not overlap, which keeps very large functions within the local-slot limits, and the frame stays uniform because a local holds one type for the whole method.

Non-tail recursion is the remaining stack hazard. The program runs on a dedicated thread created with a large stack, 1 GiB by default and set by the `eco.stack.mb` system property, and an overflow ends the program with a message and its own exit status rather than a Java stack trace.

### Classes and limits

The JVM caps a method's code at 65,535 bytes, a class's constant pool at 65,535 entries and a method's parameters at 255 slots. Classes are partitioned under a budget, as above. Methods are never split: the lowering instead keeps them small with local measures, all of which preserve the code's meaning (JVM_CGEN_005). Constants are re-emitted at each use rather than stored in a local, since they are pure and interned. A projection used once in its block is emitted at that use. A value used once, by the very next operation as its first operand, stays on the operand stack instead of going through a local. The largest method in the test corpus is about 55 KB. A method that still exceeds the limit is an error naming the function, and splitting would be the next step if a program needs it.

The output is deterministic. Classes and constants are produced in module order, and the jar writer stores entries uncompressed, in sorted order, with a fixed timestamp, so the same module always gives the same bytes (JVM_CGEN_007). The fixture tests lower every program twice and compare the jars.

### Typed debug output

Natively `Debug.log` and `Debug.toString` consult the program's type table, which the compiler emits as one `eco.type_table` operation, to name constructors and record fields and to tell apart values that share a representation. The JVM printer needs the same table, and the lowering transcribes it rather than interprets it: the six attributes of the operation are written in order as a small text payload, and the main class's static initialiser hands it to the runtime before any Elm code runs (JVM_DBG_001). Interpretation lives in one place, the Java printer, which is a port of the native printer, so the output is the native output byte for byte. Float text follows JavaScript's `Number.prototype.toString`, as native does, by a hand-written formatter. The type ids on `Debug.log` reach the printer as the compiler wrote them, and a raw Int, Float or Char operand arrives boxed, so the printer knows its kind from its class.

### Kernels

A kernel call binds mechanically: `Elm_Kernel_<Module>_<name>` is the static method `<name>` of class `eco.kernel.elm.<Module>`, and its descriptor comes from the declaration's MLIR type by the same rule as every other descriptor (JVM_KERN_001). The compiler alone decides how a kernel is called (KERN_006), and the Java kernel matches it. Nothing translates between them, so a mismatch shows up as a `NoSuchMethodError` the first time the call runs, which the runner reports as its own failure class. A script, `test/scripts/jvm-check-kernel-abi.sh`, derives the descriptors from the census of kernel declarations and checks them against the built classes, so most mismatches are caught without running a program.

The Java kernel is a port of the C++ kernels, not of elm/core's JavaScript, because the C++ is what Eco's tests define as correct. Where Java's built-ins differ from Elm's semantics the runtime carries its own code: Float printing, integer division and modulus by zero, `String.trim` and `words` whitespace, the `String.toInt` and `toFloat` grammars, case mapping by eco's own Unicode tables, stable sorting, IEEE Float equality and the total order `compare` puts on NaN. Higher-order kernels call Elm only through `Closure.apply`. `VirtualDom.text` is a stub that returns an opaque value; it exists only because every `Html.text` test's `main` calls it and discards the result.

### The scheduler

`Platform.worker` programs need Elm's scheduler: processes, the run queue, effect managers, timers and the rule for when a program is finished. The JVM scheduler is a step-for-step port of the native one, so that `Debug.log` output from tasks comes out in the native order (JVM_SCHED_001). Like native, it runs everything on one thread, the eco thread, and keeps the theory's single mutator. Unlike native, it needs no service thread for timers: the loop keeps pending timers in a queue ordered by deadline and sleeps until the earliest one when there is nothing to run. The program ends when the run queue is empty and no hold remains, natively's exit rule; in elm/core the only hold is a pending `Process.sleep`. The process exits with the code the program recorded, 0 by default, 1 after a crash or `Debug.todo`, 2 after a stack overflow and 3 after any other uncaught Java exception.

Workers take their flags by type, as native programs do since the compiler stopped generating JSON decoders for them: the JSON text arrives through the `eco.flags` or `eco.flags.file` system property, and the runtime builds the Elm value from the registered flags type. The runner passes a test's `-- FLAGS:` text in a file so that no locale-dependent argument decoding is involved.

## The test gate

The JVM backend is tested by running the same whole-program corpus the native runners use, with the same directives ([program-tests.md](../verification/program-tests.md)). A manifest, `test/jvm/manifest.tsv`, classifies every test from its freshly compiled MLIR: gate G1 is every `Html.text` program whose kernels are all elm/core (961 programs), gate G2 every `Platform.worker` program without ports whose kernels are all elm/core (78), and every excluded test carries its reason. The runner, `test/scripts/run-jvm-e2e.js`, compiles each test under the profile in a shadow tree, lowers it, runs it with `java -Xverify:all`, and matches its directives. Its directive reader is a second reader of the one grammar, ported from `test/CheckPatterns.hpp` and rejecting any directive it does not know (JVM_TEST_001). Both gates pass in full. The runner is its own target, `jvm-e2e`, and is not part of `full` or `check`.

Beside the gate, the class-file writer has a C++ test that writes classes exercising every instruction form and runs them under the verifier, the lowering has text-MLIR fixtures with expected output, and the runtime and kernel have small Java self-tests.

## Known differences from native that no test pins

The gate passes, but some behaviours differ from native, or may differ, in ways no test in the corpus observes. They are recorded here so that a future failure is recognised rather than rediscovered.

- **Transcendental functions.** `sin`, `cos`, `atan`, `log` and the other `Float` functions use `java.lang.Math`, which may differ from the C library's results in the last bit. `tan` is computed as `sin x / cos x` and `pow` follows C's special cases, as natively.
- **Closure identity.** A capture-free closure is interned per target on both sides, but natively LLVM may merge two functions with identical bodies, which makes two different lambdas the same object there and different objects on the JVM. `==` on such closures can therefore give different answers.
- **Sort comparator calls.** `List.sortWith` compiles to the `eco.list.sort_with` template, and the JVM copies the native template's sequence of comparator calls exactly (`ListOps.sortWith`). The kernel functions `List.sortBy` and `List.sortWith` (`eco.kernel.elm.List`), reached when a call does not compile to the template, use a stable merge sort whose comparator calls differ from the C++ kernel's `std::stable_sort`. The sorted result is the same; only a comparator with `Debug.log` in it, or an inconsistent one, can tell.
- **Process ids.** The ids a printed process shows (`<process:N>`) are numbered by the JVM scheduler in its own spawn order and are not guaranteed to equal native's.
- **Timers.** The loop delivers a timer whose deadline has passed in the same pass in which it drained the run queue. Natively the timer thread hands the timer back and it is delivered on a later pass, so a timer can fire one loop pass earlier on the JVM.
- **Flags errors.** A flags value that does not fit the program's flags type stops the program with a message whose wording is the JVM runtime's own, not native's.
- **Empty `Debug.log` label.** `Debug.log ""` prints the label as `<null>`, copied from the native printer. No test pins it.
- **NaN equality.** Every Float in a container is a boxed `Double` on the JVM, and equality compares such a field by IEEE `==`, as a raw native slot would be. Natively a Float that the layout boxes (for example where a type variable stands for it) is compared by identity first, so two references to one NaN can be equal natively and unequal on the JVM.
- **Out-of-range `JsArray.unsafeGet`.** Natively an index outside the array fails an assertion. On the JVM it throws, and the program ends with exit status 3 and a Java stack trace.
- **`String.toFloat`.** The grammar is hand-written to match the native parser over `strtod`; edge cases beyond those the conformance tests cover may differ.

## Changing the JVM backend

A change fits when the compiler still decides and the JVM side still transcribes, when the two JVM representation models stay separate and explicit, and when everything new is checked by the verifier and the gate.

### Examples of changes that fit the theory
- Removing an operation the JVM cannot lower by a compiler switch in the profile, with the switch's default left native-neutral and its hash token added only when off. `spanIntrinsics` is built this way.
- Supporting a new operation with one lowering in the op group it belongs to and a fixture under `test/jvm/lowering/`, keeping the error for anything still unsupported.
- A new elm/core kernel as a Java method whose descriptor follows from its MLIR declaration, ported from the C++ kernel, with a self-test, and checked by the kernel ABI script.
- A faster call path, such as calling a closure target directly, taken only where the closure's own fields prove it correct, with generic `Closure.apply` as the fallback.
- Specialized unboxed heap classes, introduced as a new, explicitly named heap rule (a new representation row), not by reading the native layout attributes.
- Making `eco make --output=x.jar` an output kind: a branch in the driver's output dispatch that selects the profile and hands the bytecode to the same lowering.

### Examples of changes that would break the theory
- A JVM-side pass that undoes a native representation decision, such as decoding tagged words. That is a second derivation of the representation; turn the decision off in the compiler instead.
- Skipping or stubbing an unsupported operation so that more programs lower. The program then runs and computes something else.
- Working out a kernel's descriptor from its name or its Java signature. The compiler decides it; derive the descriptor from the MLIR declaration and fix the Java side.
- Branching with values on the operand stack, or leaving a local uninitialised at entry, to save a few bytes. The uniform frame is what makes stack maps correct without liveness analysis.
- Creating a second `Empty`-like object, a zero-length string beside `Empty`, or a `new Boolean`. Identity and equality depend on there being one.
- Writing a field of a published object, or touching Elm values from a second thread. Values are immutable and the program has one mutator, here as natively.
- Adding `-- SKIP-JVM:` or weakening a directive to make a test pass. Fix the cause, or exclude the test in the manifest with a written reason.

## References

Parent: [backend.md](backend.md). Siblings: [eco-dialect.md](eco-dialect.md), [lowering-passes.md](lowering-passes.md), [native-drivers.md](native-drivers.md).

Code:

- `runtime/src/codegen/jvm/README.md`: the class-file library and the lowering, file by file.
- `runtime/src/codegen/jvm/ClassFile.{h,cpp}`, `CodeBuilder.{h,cpp}`, `JarWriter.{h,cpp}`: the class-file and jar writer and its frame discipline.
- `runtime/src/codegen/jvm/eco-jvmc.cpp`, `JvmLowering.cpp`, `JvmSymbols.cpp`, `JvmTypes.cpp`, `JvmFunction.cpp`, `JvmOpsScalar.cpp`, `JvmOpsHeap.cpp`, `JvmOpsCall.cpp`, `JvmOpsList.cpp`, `JvmTypeTable.cpp`: the driver, symbol map, representation, bodies and op groups.
- `jvm/runtime/src/eco/runtime/`: `Rt`, `Closure`, `Structural`, `Printer`, `TypeTable`, `JsNumber`, `ListOps`, `EcoMain` and the value classes.
- `jvm/kernel/src/eco/kernel/elm/`, `jvm/kernel/src/eco/kernel/platform/`: the elm/core kernel and the scheduler, effects and flags.
- `test/jvm/eco-jvm-profile.json`, `test/jvm/manifest.tsv`, `test/scripts/jvm-compile-corpus.sh`: the profile, the gate manifest and the corpus compile.
- `test/scripts/run-jvm-e2e.js`, `test/scripts/jvm-e2e/`: the runner and its directive reader.
- `test/jvm/classfile/`, `test/jvm/lowering/`, `jvm/test/`, `test/scripts/jvm-check-kernel-abi.sh`: the writer, lowering, runtime and kernel tests and the kernel ABI check.
- `cmake/EcoJdk.cmake`, `jvm/CMakeLists.txt`, `deps/versions.env` (`JDK_*`): the pinned JDK 27 and the `jvm-*` targets.
- `compiler/src/Compiler/Config.elm` (`spanIntrinsics`), `compiler/src/Compiler/GenerateMlir/Expr.elm` (`gateIntrinsic`, `spanIntrinsic`): the compiler switch the profile needs.

Invariants (`design_docs/invariants.csv`):

- JVM_REP_001 to JVM_REP_005: the two models, `Empty`, Bool objects, boxed heap fields, JsArray.
- JVM_CLOSURE_001, JVM_CLOSURE_002: generic apply, immutability, interned capture-free closures.
- JVM_CGEN_001 to JVM_CGEN_007: symbol map, frames, unsupported operations, wide functions, method size, CAF memo, determinism.
- JVM_LIST_001, JVM_KERN_001, JVM_PROFILE_001, JVM_DBG_001, JVM_SCHED_001, JVM_TEST_001: list templates, kernel binding, the profile, debug output, the scheduler, the runner's directive reader.
- SPAN_020: the `spanIntrinsics` switch is native-neutral at its default.
- KERN_006, CGEN_068, HEAP_033, SPAN_014, SPAN_015, HEAP_007: the native rules these follow.

Design documents and plans:

- `design_docs/jvm-backend/profile.md`, `census.md`, `type-table-format.md`: the profile's measurements, the operation census and the type-table payload.
- `design_docs/jvm-backend/research/`: the research behind the plans (dialect, test corpus, kernels, hand-off).
- `plans/jvm-backend-00-master.md` and its sub-plans 01 to 08.
- `docs/jvm-backend.md`: how to build and run a program on the JVM.
