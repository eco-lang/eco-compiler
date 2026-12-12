# JVM Backend

The JVM backend runs Eco programs on a Java virtual machine. It starts from the same eco-dialect bytecode that the native back end reads, converts it with a C++ tool, `eco-jvmc`, into a second MLIR dialect, `jvm`, that models JVM bytecode one instruction per operation, writes Java class files from that, and runs the result on a small Java runtime and a Java port of the elm/core kernels. It exists to show that the compiler's output describes an Elm program completely enough for a second, very different target: one with no tagged words, no raw heap memory under the program's control and a garbage collector Eco does not write. Since phase 2 it is a complete target: every kernel package Eco ships (elm/*, eco/kernel, eco/system, eco/experimental) has a Java port, the whole E2E tier and the executable `.mlir` fixtures run on it, and it is both a standalone tool beside `eco` and an output kind of `eco make`: a `.jar` output compiles under the profile the compiler embeds and hands the bytecode to the same lowering, which bundles the runtime into one runnable jar (JVM_DRIVER_001). The compiler itself runs on it (see the bootstrap below).

## What it is and what it is not

The backend has four parts. A compiler configuration profile makes the compiler emit only the operations a JVM can represent. The lowering, in `runtime/src/codegen/jvm/`, parses and verifies a module with the eco dialect, converts it to the `jvm` dialect and writes one jar. A Java runtime, `eco.runtime`, holds the value classes, closures, equality, comparison, the debug printer and the program entry. And the Java kernels implement every kernel function the compiler calls: `eco.kernel.elm` for the elm/* packages, `eco.kernel.eco` for eco/kernel, eco/system and eco/experimental, `eco.kernel.platform` for the scheduler, effect managers, ports and flags, and `eco.kernel.io` for the service machinery of the system kernels (errors, handle tables, libc calls, streams, files, processes, sockets, TLS, HTTP and WebSocket). Generated code and the runtime jar run together with `java -cp eco-runtime.jar:program.jar eco.program.Main`.

The pieces are deliberately not a second compiler. The front end, the type checker, monomorphization, the global optimizer and MLIR generation are the native path's, unchanged, and run in the same process that builds native programs. Only the configuration differs. The backend is also not a translation to Java source: the lowering writes bytecode, which keeps it one step from the dialect and lets it control the JVM's verifier rules exactly.

What is out of scope says as much about the design as what is in. Native output kinds from a JVM-hosted compiler, the span and cursor model (so elm/bytes decoding is not fused on the JVM), performance work and packaging for Windows and macOS are not supported. Behaviour the JVM cannot reproduce is written down rather than approximated silently (JVM_E8_001, the table below). A program that reaches something missing fails visibly: the lowering rejects a kernel prefix it has no binding rule for, and a kernel function the Java side lacks is a link error when the call first runs, never a silent fallback.

## The governing ideas, carried to a second target

[THEORY.md](../../../THEORY.md) says the compiler decides every cross-operation fact once and the back end transcribes it, that one dialect is the only thing that crosses from Elm to C++, and that a value's forms are four independent models linked only by numbered rules. The JVM backend keeps all three, and each one shapes a part of it.

### The compiler decides, the backend transcribes

The JVM cannot hold a tag in the bits of a reference, so the native default configuration, which packs small constructors and `Maybe` into machine words, emits operations a JVM cannot lower. The tempting fix is a JVM-specific pass that undoes those decisions after the fact. That would be a second derivation of the representation, the exact thing the theory forbids. Instead the JVM path compiles with a named profile (`test/jvm/eco-jvm-profile.json`) that switches those decisions off in the compiler, where they are made. Every switch is ordinary compiler configuration and puts a token into the settings hash, so artifacts built for the JVM are never reused for a native build or the other way round.

The profile turns off the value-word representations (`repr.taggedUnions`, `repr.nullableMaybe`, `repr.nullableUser`, `repr.eraseWrappers`, `repr.eraseUnboxed`, `repr.sretCtors`), multi-result functions and their relatives (`sretResults`, `sretFresh`, `sretTailFuncs`, `psplitParams`), SSA aggregates (`aggPromote`), hashing (`hashIntrinsic`, `hashedSpine`), byte fusion (`bytesFusion.enabled`, and its decode side `bytesFusion.decode`), `kernelGcLeaf`, the JsArray callback templates (`arrayTemplates`), and the span sequences (`spanIntrinsics`). Under it the corpus contains no value-word operation, no multi-result function, no aggregate type and only one span operation, String length.

The JVM work added two switches to the compiler. Without `spanIntrinsics`, String and Array kernels compile to cursor loops over native string and array layouts (SPAN_020). Without `bytesFusion.decode`, every `Bytes.Decode.decode` stays an `Elm_Kernel_Bytes_decode` call instead of a fused decoder over `eco.span.cursor` (SPAN_021). Each defaults to on and adds its hash token only when off, so native builds and their cache keys are exactly as they were, which was proven by compiling span-heavy programs before and after each edit and comparing the bytes.

One switch stays on for a semantic reason. Eco's `List.map` calls its callback first element first, the reverse of elm/core's definition through `foldr`, and `Debug.log` inside a callback makes that order visible. The compiler gives that order only through its `eco.list.*` template operations, which it emits only with `list.chunks` on. So the profile keeps `list.chunks`, and the JVM lowers each template over plain cons lists, reproducing the native expansion's callback order rather than its chunked memory layout (JVM_LIST_001). A template whose callee the compiler names is expanded inline with a direct, typed call, as natively; the others call a runtime loop that applies the closure (JVM_LIST_002). The lowering ignores the attribute that marks a program as chunk-aware.

A third switch exists for the JVM's heap classes. `projectionLayouts` makes every record, constructor and tuple projection carry the slot kinds of the object it reads, the `layout` attribute (JVM_CGEN_009). A construction states its layout through its operand types, but a projection has no operand that does, and the JVM's per-layout classes need it at both ends. The compiler already computes the layout at every projection, so it writes it down rather than leaving the backend to reconstruct it. The switch is off by default and adds its hash token only when on, and the native lowering ignores the attribute.

### One dialect

The lowering is C++ beside the native back end, not Java, so that the MLIR bytecode has exactly one reader. MLIR bytecode is not a stable interchange format outside MLIR's own libraries, and a second reader written in Java would drift from the dialect. `eco-jvmc` links the eco dialect, its verifiers and MLIR's parser, and nothing of the LLVM lowering. The cost of that choice is a hand-written class-file writer, which is small because the JVM specification pins the format exactly and the JVM's own verifier checks every class the writer produces.

The eco dialect is still the only thing that crosses from Elm to C++. Inside the backend, since phase 3, JVM bytecode is an MLIR dialect of its own, `jvm`, so that the lowering is a sequence of passes over inspectable IR rather than one function that writes bytes. It is the native back end's structure carried over: eco is converted into a lower dialect, passes rewrite that, and a final step only encodes. The JVM is a stack machine, so the dialect has two forms of one op set, described under Lowering below.

The lowering accepts a fixed set of operations and rejects every other one with an error that names the operation, the function and, where one is known, the profile switch that removes it (JVM_CGEN_003). A lowering that skipped an unknown operation would produce a program that runs and does something else, and nothing would notice.

### Two representations instead of four

Natively a value has an ABI form, an SSA form, a heap form and a logical form, and the bugs the theory warns about come from one phase inferring one form from another. The JVM collapses the four to two, and names them so that nobody infers either from the other (JVM_REP_001): the form inside a method and at calls, and the heap form.

| Elm value | In a method and at calls | In a record, constructor, tuple or list-cell slot | In a closure slot, array, boxed slot or kernel `Object` parameter |
|---|---|---|---|
| Int | `long` | `long` field (slot letter J) | `java.lang.Long` |
| Float | `double` | `double` field (D) | `java.lang.Double` |
| Char | `int` (code point) | `int` field (C) | `eco.runtime.ElmChar` |
| Bool | `int` 0 or 1 for an `i1` | `Object` field (O) holding `Boolean.TRUE` or `Boolean.FALSE` | `Boolean.TRUE` or `Boolean.FALSE` |
| record, custom value, tuple, list | `java.lang.Object` | `Object` (O) | the object itself: an instance of its layout's class (below) |
| String, function, JsArray, kernel values | `java.lang.Object` | `Object` (O) | `String` (`Empty` when empty), `Closure`, `Object[]`, the kernel's class |

The SSA and ABI models coincide because a JVM method's parameters are just its first locals. The heap form is typed by layout (JVM_REP_004). A layout is the ordered list of slot kinds the compiler already computes (`Types.elm`): boxed, Int, Float or Char, the same kinds as `slot_kinds` and `unboxed_bitmap` natively, and a Bool is boxed here as it is natively. Each record or constructor layout of up to 125 slots that the program builds or reads gets one generated class, with a `long`, `double` or `int` field for each unboxed slot. Tuples and list cells use fixed families in the runtime: four cell classes by head kind, 16 pair classes and 64 triple classes. Classes are keyed by layout, not by type: `Just 5`, `Ok 5` and a one-field record of an Int share a kind list but not a prefix, so `Just 5` and `Ok 5` are one class (`C:J`) and the record another (`R:J`). Keying by type would multiply the classes without making any field access cheaper.

This does not reintroduce an inference from the native heap model. The backend never reads `slot_kinds`: a construction's layout is its operand types, and a projection's is the `layout` attribute the compiler writes under the JVM profile (JVM_CGEN_009). Both are facts the compiler decided, transcribed. What the JVM adds is a rule of its own for values built in Java, where no static type is at hand: kernels build every shape through one factory, `Shapes`, which picks the class from the runtime classes of the values, `Long` for Int, `Double` for Float, `ElmChar` for Char and anything else boxed (JVM_SHAPE_001). That is sound because a `Long`, `Double` or `ElmChar` only ever stands for a value whose static type is Int, Float or Char (JVM_SHAPE_002), so a kernel-built value lands in the class compiled code expects for its static layout. A typed site in compiled code is then strict: a `checkcast` to the layout's class and a `getfield`, with no slow path, and a `ClassCastException` there would be a soundness bug, not a case to handle.

The logical model keeps the native identities where they are observable. One `Empty` object stands for `()`, `{}`, `[]`, `Nothing` and `""`, as the native word `0x6` does, and no zero-length string, empty record or zero-field constructor object ever exists beside it (JVM_REP_002). A nullary constructor is one interned object per tag. Bool objects are only the two canonical `Boolean` constants (JVM_REP_003). `eco.get_tag` returns native's numbers. A JsArray is a plain `Object[]`, and the empty JsArray is a zero-length array, not `Empty`, because natively an empty array is a heap object too (JVM_REP_005).

### What replaces the collector's concerns

Much of the native back end exists for Eco's moving collector: statepoints, a separate address space for heap pointers, fencing of integers derived from pointers, leaf stamps and nursery capacity checks. None of it applies on the JVM, whose collector finds roots in typed stack frames on its own. What remains of the theory's first idea is the property the collector depended on, and the JVM backend keeps it: objects are immutable once published. Value classes, the generated shape classes included, have only final fields. The single exception is a closure's captured slots, which are wired for self-capture and mutually recursive groups inside the operation that creates them, before anything else can see the closure (JVM_CLOSURE_001). Arrays from the kernel are copied, never written after return.

The JVM's own type checker takes the place of the statepoint discipline as the thing the code generator must satisfy. Every class carries stack-map frames, and the verifier rejects a method whose frames disagree with its code. The lowering satisfies it by construction rather than by analysis, as described under control flow below.

## Lowering

The lowering is a pipeline of MLIR passes, and the order is the design: every signature is fixed before any body is converted, and every decision about instructions is made before the class file is written.

```
eco module ─convert-eco-to-jvm─▶ jvm.class ops, SSA form
           ─per class: jvm-peephole ─▶ jvm-stackify ─▶ verify ─▶ emitter─▶ class files ─▶ jar
```

The conversion first builds a symbol map. Every function gets its class, method name and JVM descriptor from its MLIR function type alone, and every call, closure entry and memo field later resolves through that map, so each signature has exactly one derivation (JVM_CGEN_001). Defined functions are placed in module order into classes `eco/program/P0`, `P1` and so on, each class under an estimated budget of constant-pool entries and methods; the largest constant pool of the compiler and the corpus uses under a tenth of the limit, and an overflow would be an error naming the class. Method names are the MLIR symbols with the characters the JVM forbids escaped injectively. A direct call checks its operand and result types against the callee's declaration, a check the native lowering does not make, because on the JVM a mismatch would otherwise surface as a verifier error far from its cause.

The conversion then creates the classes, fields and methods in their final order and converts each function into one static method in the dialect's SSA form (JVM_CGEN_010). A pass, not the emitter, decides everything after that: `jvm-peephole` removes box/unbox pairs, redundant casts and dead pure operations (JVM_DIALECT_006), and `jvm-stackify` decides what travels on the operand stack and what goes through a local. Only then is the class encoded. For a jar the classes stream: each class leaves the module as soon as the conversion finishes it and runs through the per-class steps on a thread pool, so only the eco module and the classes in flight exist at once, and the jar keeps the conversion's order, so the bytes do not depend on the thread count (JVM_CGEN_007). `eco-jvmc --emit=jvm-mlir` and `--emit=jvm-stack-mlir` print the two forms, and a `jvm`-dialect module is accepted as input.

### The `jvm` dialect and its two forms

Classes, fields and methods are operations (`jvm.class`, a symbol table whose member order is class-file order, `jvm.field`, `jvm.method`), and every JVM instruction is one operation, the simple ones generated from one instruction table. Types are the builtin integers and floats, `!jvm.ref<"C">`, `!jvm.array<T>` and `!jvm.uninit<"C">` for an object before its constructor ran (JVM_DIALECT_001).

A method is in one of two forms of the same operations. **SSA form** is free SSA with block arguments: values reach a join only as operands of `jvm.goto`, with exactly the block argument's type or, for a reference, `Object` (JVM_DIALECT_004), and an uninitialised object is used exactly once, by its constructor call. The conversion writes this form and the peepholes work on it. **Stack form** is the same operations in operand-stack order, as LLVM's WebAssembly back end stackifies SSA: explicit `jvm.load`, `store`, `dup` and `pop`, a locals table, no block arguments, each value used once from the top of a simulated stack, and an empty stack at every block end. Each form has its own verifier rules, and each rule has a negative fixture.

`jvm-stackify` takes one form to the other without reordering operations (JVM_DIALECT_005). It keeps a single-use value on the stack when it is on top where it is used, re-emits constants and other cheap values marked by the conversion at each use, emits a projection used once at that use, eliminates block arguments by parallel copies into locals, and gives every other value a local of its own SSA type, shared by a linear scan between values whose live ranges do not overlap.

The emitter is one-to-one on stack form: each operation is one call of the class-file writer's `CodeBuilder`, and the emitter decides encodings only, such as short or wide forms, constant-pool indices, branch offsets and their relaxation, switch padding, `max_stack` and stack-map frames (JVM_DIALECT_002). Which instructions exist and in what order is the IR's. The verifier checks every member reference whose owner is a class of the module and trusts the runtime, the kernels and the JDK, whose classes the JVM's own verifier checks when the program runs (JVM_DIALECT_003).

The dialect replaced a direct lowering, the first design, which wrote class files while it walked the eco operations. Phase 3 first put a recorder of stack-form operations under that lowering and proved, on 2,390 inputs, that the jars it emitted were byte-identical to the direct ones, then rewrote the lowering as the conversion and compared it structurally (equal symbol maps and member lists, 90% of the code size), and then deleted the direct path. `design_docs/jvm-backend/phase3-report.md` has the numbers.

### Heap shapes

Before converting any function, the conversion collects every narrow layout of the module, from the operand types of each construction and the `layout` attribute of each projection, so a layout the program only reads, a value a kernel built, has its class too. Each layout key (`R:` or `C:` and one letter per slot, `O`, `J`, `D` or `C`) gets one class, `eco/program/shapes/Record<RLE>` or `Custom<RLE>`, with typed final fields, a typed constructor, a factory method that takes boxed slots, and the accessors generic code uses. The main class's static initialiser registers every class with `Shapes.register` before anything else runs (JVM_SHAPE_003). The compiler has 122 such classes; an E2E test registers a median of one and at most 27.

A construction is then `new` and the typed constructor, and a projection a `checkcast` and a `getfield` at the slot's type, so no Int, Float or Char is boxed on its way into or out of a heap object. Tuples and list cells are built and read the same way through the fixed families. A layout wider than 125 slots, the bound below which a typed constructor always fits the JVM's 255 parameter slots, gets no class: it is a generic object with boxed slots, built through the runtime and read through the accessors, as is a projection without a `layout` attribute in a hand-written fixture. The generic object is also what the factory returns for a layout the program never names, and no typed site ever casts it, because a typed site exists only for layouts the program names.

Generic code, the printer, equality, comparison, hashing, the port and flags codecs and the kernels, reads shapes only through an accessor API on the abstract bases (`tag`, `arity`, `kind`, `get` and the typed getters) and compares by kind, never by class, so a generic and a typed instance of one value are equal, hash equal and print the same. A guard script checks the compiled Java classes for any field or constructor reference outside the shape classes and the factory (JVM_SHAPE_004).

### Closures and calls

A function value is one runtime class, `Closure`, holding a method handle to a generated generic entry of type `(Object[]) -> Object`, its stage arity and the values applied so far. For every function used as a closure the lowering emits that entry, which unboxes each slot to the target's parameter type, calls the typed static method and boxes the result: the JVM counterpart of the native typed closure wrapper. Every application, in generated code and in the kernels, goes through one generic `Closure.apply`, which handles under-, exact and over-saturation from the closure alone. The compiler's call hints (`remaining_arity`, the fast-evaluator and capture-ABI attributes, the stage hint) are not read. Generic apply is always correct, and a fast path that trusted an attribute the runtime does not check would be a second place deciding how a call is made. The cost is allocation: the argument and slot arrays of closure application are about a quarter of what the compiler allocates on the JVM, which makes the calling convention the next phase's subject, not this one's.

The one place that calls a function directly instead of applying a closure is a list template whose callee the compiler names: the template is a loop that calls that function with `invokestatic` and its values at their own types, and collects typed results in a typed buffer, as the native expansion does (JVM_LIST_002).

Native code interns a closure that captures nothing, so two references to the same top-level function are the same object, and that identity is observable through equality's identity fast path. The JVM keeps it: a capture-free closure of arity at most 20 is one object per target per program, made on first use and cached in a static field (JVM_CLOSURE_002).

A function whose parameters need more than the JVM's 255 slots takes one `Object[]` of boxed arguments instead (JVM_CGEN_004). Memoized top-level values (CAFs) keep their value in a private static field beside their method: the method returns the field when it is set and otherwise computes, stores and returns it (JVM_CGEN_006).

### Control flow and the frame discipline

Compiler output has single-block function bodies whose control flow is nested regions: `eco.case`, `scf.while` and `scf.if`. Compiler output has no jumps or join points. Hand-written fixtures do, so the lowering also takes `eco.joinpoint` and `eco.jump` with the native general meaning (the continuation runs first, a jump is a parallel move into the body's arguments and a branch) and `scf.for`; a function with several blocks or a `cf` operation is still an error. The conversion turns each region into SSA-form blocks. A case dispatches on the constructor tag through a table or lookup switch, on an `i1` directly, on an Int by comparison, and on a String by string equality against its patterns. Which region a key that matches no tag reaches is decided as the native lowering decides it: a two-region case that `EcoControlFlowToSCF` turns into an `scf.if` takes region 1 only on a match and region 0 otherwise, every other case falls to its last region (JVM_CGEN_008). The rule that tells the two apart is one header, `Passes/EcoCaseDispatch.h`, shared by the native pass and the conversion, so they cannot drift. A while loop becomes a backward branch, so Elm's tail recursion does not grow the Java stack.

The JVM verifier needs a stack-map frame at every branch target, describing the type of every local and every operand-stack slot there. Computing frames from liveness is where class-file writers usually go wrong. The backend avoids the problem with one discipline, which each stage holds up (JVM_CGEN_002). Stack form has an empty operand stack at every block end, which its verifier checks. `jvm-stackify` gives each local one type for the whole method, the SSA type of the values it holds, and a block argument has exactly one type by the goto rule. The class-file writer initialises every local in a prologue at method entry and rejects a label or branch with values on the stack. So every frame is the same, all declared locals at their declared types and an empty stack, and the writer emits it without any analysis.

Non-tail recursion is the remaining stack hazard. The program runs on a dedicated thread created with a large stack, 1 GiB by default and set by the `eco.stack.mb` system property, and an overflow ends the program with a message and its own exit status rather than a Java stack trace.

### Classes and limits

The JVM caps a method's code at 65,535 bytes, a class's constant pool at 65,535 entries and a method's parameters at 255 slots. Classes are partitioned under a budget, as above. Methods are never split: `jvm-stackify` keeps them small with local measures, all of which preserve the code's meaning (JVM_CGEN_005). Constants are re-emitted at each use rather than stored in a local, since they are pure and interned. A projection used once in its block is emitted at that use. A value used once, where it is on top of the stack, stays there instead of going through a local. The largest method in the test corpus is about 52 KB, and the largest in the compiler about 23 KB. A method that still exceeds the limit is an error naming the function: one test, a 22,000-element list literal outside the native runner's suites, needs 198 KB, and splitting would be the next step if a real program needs it.

The output is deterministic. Classes and constants are produced in an order fixed by the module, the per-class passes depend only on their class, and the jar writer stores entries uncompressed, in sorted order, with a fixed timestamp, so the same module always gives the same bytes, on any number of threads (JVM_CGEN_007). The fixture tests lower every program twice and compare the jars.

### Typed debug output

Natively `Debug.log` and `Debug.toString` consult the program's type table, which the compiler emits as one `eco.type_table` operation, to name constructors and record fields and to tell apart values that share a representation. The JVM printer needs the same table, and the lowering transcribes it rather than interprets it: the six attributes of the operation are written in order as a small text payload, and the main class's static initialiser hands it to the runtime before any Elm code runs (JVM_DBG_001). Interpretation lives in one place, the Java printer, which is a port of the native printer, so the output is the native output byte for byte. Float text follows JavaScript's `Number.prototype.toString`, as native does, by a hand-written formatter. The type ids on `Debug.log` reach the printer as the compiler wrote them, and a raw Int, Float or Char operand arrives boxed, so the printer knows its kind from its class.

### Kernels

A kernel call binds mechanically, by one table in `JvmSymbols.cpp`: `Elm_Kernel_<Module>_<name>` is the static method `<name>` of class `eco.kernel.elm.<Module>`, `Eco_Kernel_<Module>_<name>` the method of `eco.kernel.eco.<Module>` (the eco/kernel, eco/system and eco/experimental module names are disjoint, so one package serves all three), and `Eco_System_registerManager_<Home>` the method `registerManager_<Home>` of `eco.kernel.eco.Managers`. A name that is a Java reserved word gets `_` appended (`Eco_Kernel_MVar_new` is `MVar.new_`, the only one). The descriptor comes from the declaration's MLIR type by the same rule as every other descriptor, and any other prefix is a lowering error (JVM_KERN_001). The compiler alone decides how a kernel is called (KERN_006), and the Java kernel matches it. Nothing translates between them, so a mismatch shows up as a `NoSuchMethodError` the first time the call runs, which the runner reports as its own failure class. `test/scripts/jvm-check-kernel-abi.sh` carries the same table and checks a census of declarations against the built classes, and the E2E runner writes a kernel census of everything the selected programs declare: for the e2e and stress tiers that is 373 declarations, 205 elm and 168 eco, all resolved.

The rule that shapes every kernel is exactness (JVM_KERN_002). A Java kernel is a port of its C++ file, function by function with the C++ cited, not of the JavaScript original and not of the nearest JDK call, because the C++ is what Eco's tests define as correct and because compiler output depends on some kernels bit for bit. Where Java's built-ins differ the kernel carries its own code. In elm/core that is Float printing, integer division and modulus by zero, `String.trim` and `words` whitespace, the `String.toInt` and `toFloat` grammars, case mapping by eco's own Unicode tables, stable sorting, IEEE Float equality and the order `compare` puts on NaN. In phase 2 the same rule produced:

- **A regex engine.** elm/regex is a port of the vendored SRELL 4.140 the native kernel uses, over UTF-16 units, checked against expectations the native engine printed. It never uses `java.util.regex`, whose flavour differs (JVM_KERN_003).
- **Bit-exact hashes.** eco/kernel's String hashes and eco's value hash walk a JVM value as the native walker reads the same value's heap form, so they give native's numbers for the same representation (JVM_KERN_004). The compiler keys its caches and hash maps on them.
- **Native error values.** One `Errno` mapping reconstructs an errno from a Java exception and gives glibc's names and texts and node-style file messages (JVM_IO_001). Directory listings are sorted in byte order (JVM_IO_002).
- **Protocol code by hand.** The HTTP client is our own HTTP/1.1 client that behaves as the libcurl easy handle the native kernels configure, never `java.net.http` (JVM_IO_009). The HTTP server's request parser, HTTP/2 session and HPACK are ports of the llhttp and nghttp2 behaviour native relies on (JVM_IO_010). TLS is JSSE's `SSLEngine` reporting OpenSSL's error codes (JVM_IO_008), and WebSocket is a line-by-line port of the native protocol (JVM_IO_011).
- **Native representation where it is observable.** The empty Bytes is `Empty`, as natively, and Bytes are immutable `ElmBytes` that slices share (JVM_REP_007). A `Json.Value` uses native's reserved constructor tags, so the printers and equality see native's shapes (JVM_REP_008).

The runtime does not know the kernels. No class of `eco.runtime` refers to a kernel class. A kernel value that needs runtime cooperation installs a hook from its own static initialiser: `StructuralValue` and `Structural.registerCustomEquality` for equality (Bytes, Json values), `TypedWrapper` and `DebugRender` for the printers (JVM_REP_006). This keeps the value model, equality, the printer and the entry complete and testable without any kernel, as the native runtime is without its kernel libraries.

The JDK is the only library (E7). The FFM API calls libc only where a test pins POSIX behaviour the JDK does not offer, in two classes: `eco.kernel.io.Posix` (`posix_spawn` with a new session and native signal dispositions, `waitid`, pipes, `poll`, `statx`) and `Terminal.Native` (`isatty`, the window size, `termios`). Both stay off unless the launch granted native access, because the JDK otherwise prints a warning into the program's output, and each has a documented JDK fallback (JVM_IO_003, JVM_IO_004). Signal handling goes through `sun.misc.Signal`, reached by reflection, the one internal JDK API in the kernels and a stated exception to the rule: the JDK has no supported signal API.

### The scheduler, services, managers and ports

`Platform.worker` programs need Elm's scheduler: processes, the run queue, effect managers, timers and the rule for when a program is finished. The JVM scheduler, `eco.kernel.platform.EventLoop`, is a step-for-step port of the native one, so that `Debug.log` output from tasks comes out in the native order (JVM_SCHED_001). It runs everything on one thread, the eco thread, and keeps the theory's single mutator. Timers need no thread: the loop keeps them in a queue ordered by deadline and sleeps until the earliest one when there is nothing to run.

The system kernels block, and blocking work cannot run on the eco thread. Their rule is the native one, restated for Java (JVM_SCHED_002): service threads (virtual threads from `runOnService`, the socket reactor, the WebSocket protocol thread, the HTTP client worker, stream readers and writers, child-process collectors, the file watcher) handle plain Java data only. They hand a result back with `EventLoop.post`, and the eco thread builds the Elm value when it runs the posted code. So no Elm value is ever shared between threads, and nothing in the scheduler but its inbox and holds needs a lock. Sockets follow native's reactor model: one reactor thread owns every socket and listens for input only while someone waits for it (JVM_IO_007).

A program ends when it has nothing left to do, which the scheduler decides by holds, as natively (JVM_SCHED_003). A hold is a token that a pending timer, a parked asynchronous task, a service call, a queued port payload or an open server, watcher, child or reader keeps, and releases exactly once. The loop returns when the run queue is empty, nothing is posted and no hold is live. An exit kernel ends the process at once, whatever holds remain, after flushing output and running the exit hooks.

Effect managers are all Java, as natively they are all C++: the compiler compiles no Elm `onEffects`. Their order matters because it orders their output. Natively the manager table is a libstdc++ `unordered_map`, and dispatch iterates it, so the JVM simulates that container's iteration order exactly (`NativeHashOrder`) and registers managers in native's order: Time, Http and Task first, then the program's ports and eco/system managers (JVM_SCHED_004). The libc++ order of the `release` preset is not modelled. Each eco/system manager has a fixed owner class that provides it from its static initialiser, and a missing one stops the program with a message rather than doing nothing (JVM_SCHED_005). Subscriptions are re-evaluated after every update and dispatched with that update's commands (JVM_SCHED_006).

Ports are managers too (JVM_PORT_001). Values cross as the program's own values, with the port's type id, as natively, and a host is a Java class named on the command line. `PortJson` converts a value to JSON and back by the type table, as the native test driver does, with its refusal texts. It refuses, by a message, what the JVM cannot yet build from JSON (Dict, Set, Array) or cannot carry (Bytes, Dynamic). Flags arrive as JSON in a system property or a file and are built by the flags type (JVM_PORT_002).

The process exits with the code the program recorded, 0 by default, 1 after a crash or `Debug.todo`, 2 after a stack overflow, 3 after any other uncaught Java exception, and 134 after a refused flags value or a port registration error, native's `abort`. `design_docs/jvm-backend/platform.md` is the API for kernel authors.

## The test gates

The JVM backend is tested by running the same whole-program corpus the native runners use, with the same directives ([program-tests.md](../verification/program-tests.md)), plus the hand-written `.mlir` fixtures.

**The E2E tiers.** A manifest, `test/jvm/manifest.tsv`, lists every test with its suite and tier, taken from the suites the native harness registers rather than from what the JVM can do. Tier `e2e` is the 22 suites the native `test` binary runs: 1,919 tests, 1,689 that run a program and 230 `COMPILE-ERROR` tests. Tier `stress` is `stress-elm` (115), run with one fixed flags record at reduced size. Tier `out` (136) is the suites no native runner runs (`elm-bugs`, `elm-bug-fixes`, the `conformance` scripts), with that reason. Phase 1's gates G1 (961 `Html.text` programs) and G2 (78 workers) are subsets of tier `e2e`. The runner, `test/scripts/run-jvm-e2e.js`, compiles each test under the profile in a shadow tree, lowers it, runs it and matches its directives. Its directive reader is a second reader of the one grammar, ported from `test/CheckPatterns.hpp` and rejecting any directive it does not know (JVM_TEST_001). Every program runs with `-Xverify:all`, so a bad class fails the test, with native access granted, and with the serial collector, which keeps the heap near the live data as the native collector does (JVM_TEST_003). The runner also starts the HTTP, HTTPS and proxy test server, reserves a test port and attaches the Java port hosts.

On 2026-12-13 tier `e2e` passes 1,913 of 1,919 and skips 6, and tier `stress` passes 115 of 115. Five of the skips are `-- SKIP-JVM: <reason>` lines, which only the JVM runner reads and which need a reason and approval (JVM_TEST_002): three `test/eco-divergence` port tests pin native heap behaviour (buffers lent by the host and released after collection, a moving collector inside a direct build, the native stack walk past a frame without unwind information), and `HashIdentityTest` and `HashIdentityGenericTest` pin the hashes of values in the native default representation, which the JVM profile turns off (JVM_KERN_004). The sixth is a `-- JS-ONLY:` compile-error test, skipped as natively.

**The `.mlir` fixtures.** `test/jvm/fixtures-manifest.tsv` has one row for every one of the 522 `.mlir` files under `test/codegen`, `test/span-codegen`, `test/jvm/lowering` and `test/max`, and its self-test fails on an unclassified file (JVM_TEST_004). `test/scripts/run-jvm-fixtures.js` ports the native harness's RUN-line handling and ordered FileCheck matcher. 235 fixtures run on the JVM and pass: 198 executable fixtures, each printing what native `ecoc -emit=jit` prints, and 37 verifier-negative fixtures, which `eco-jvmc` rejects with the shared verifier's diagnostic. The other 287 cannot run on the JVM, each for a recorded reason: 190 are native by construction (IR-shape assertions, hand-written `llvm.*`, native layout and pointer bits, native tool flags, the JVM's own lowering fixtures, MAX graphs, parse-print round trips), and 97 need the span and cursor model, which the JVM leaves out. `design_docs/jvm-backend/mlir-fixtures.md` has the breakdown. So the answer to "can the fixture suites pass on the JVM" is yes for every fixture that tests program behaviour without native memory.

Beside these, the class-file writer has a C++ test that writes classes exercising every instruction form and runs them under the verifier, the lowering has text-MLIR fixtures with expected output (`jvm-lowering-test`), and the runtime and kernels have Java self-tests (`jvm-selftest`, about 11,700 lines), including oracle tests whose expectations the native code printed (the regex corpus, the manager order). None of the JVM gates is part of `full` or `check` by default. `-DECO_FULL_JVM=ON` adds the E2E tier and the jar driver tests to `full`.

## `eco make --output=x.jar`

A `.jar` output name is never a native executable (JVM_DRIVER_001). The build's configuration is the user's file, environment and command line, then the profile the compiler embeds (`Config.jvmProfile`, equal to `test/jvm/eco-jvm-profile.json`, checked by a test), forced before the settings hash, with a warning for each key the configuration file set the other way. Jar builds use their own build directory, so native and jar builds do not invalidate each other. The MLIR is handed to `Eco.NativeDriver.lowerToJar`, which every host implements with the same lowering: the native `eco` in process, the JavaScript-hosted and the JVM-hosted compilers by running `eco-jvmc` (E9). All three find `eco-jvmc` and `eco-runtime.jar` by one lookup. The jar is self-contained and deterministic: the lowering copies the stored runtime jar's entries into it, and the manifest names `eco.program.Main` and grants native access.

The three hosts give the same jar. The JavaScript-hosted compiler is tested by `run-jar-output-tests`: build, run with `java -jar`, a missing runtime and the configuration warning. A native compiler linked like `eco-quick` from the stage-1 MLIR passed `check-eco-jar-output.sh` and wrote jars byte-identical to the node host's; a full-bootstrap `eco` has not been checked yet. The JVM-hosted compiler builds itself as a jar in the bootstrap below, equal to the jar `eco-jvmc` writes. The default MLIR and the default settings hash were byte-identical to the pre-edit compiler's on 30 tests. Not done: an install rule that puts `eco-runtime.jar` at `lib/eco-runtime/jvm/` in a bundle, and an E2E runner mode that compiles through `eco make` rather than `eco-jvmc`.

## The compiler on the JVM

The strongest test of the backend is the compiler itself: about 59,000 functions that use bytes, json, regex, time, eco/kernel and the eco/system file, process and stream kernels, and whose output must not depend on where it runs. The bootstrap chain compiles the compiler under the JVM profile with the JavaScript-hosted compiler (M1), lowers it to a jar, lets that jar compile a smoke set of tests and requires each output to equal the JavaScript-hosted compiler's byte for byte, then lets the jar compile the compiler again (M2, and a second jar) and requires M1 to equal M2 and the two jars to be identical. Determinism on the JVM rests on the exactness rules above: bit-exact hashes, Float text, byte-ordered directory listings and native Dict order.

The fixed point holds (JVM_BOOT_001). On the final sources, the JavaScript-hosted compiler produced M1 (14.6 MB of bytecode) in 9:14 with 11.6 GiB peak memory. The jar on JDK 27 (`-Xmx14g -Xss16m -XX:-DontCompileHugeMethods`, default collector) produced M2 in 5:33 with 12.4 GiB, so it is faster than the JavaScript host. M2 equals M1, and the jar lowered from M2 equals the first. The JVM-hosted compiler's own `make --output=eco-compiler-3.jar` gives the same jar again, which also checks the driver's JVM host. The smoke set (38 tests, under the default configuration, the profile and `--output=.jar`) gave 114 of 114 byte-identical outputs between the two hosts. No determinism bug turned up: the exactness rules were enough, and no Java change was needed. The compiler calls 134 kernels, and all resolve with their descriptors.

## Documented differences from native

Some behaviour cannot be reproduced on the JVM, or is reproduced only approximately. Each such behaviour has a JVM value written down at the code that produces it, and is collected here (JVM_E8_001). Every entry satisfies the directives of the tests in the target, except where the table says a test is skipped. Unless the table says otherwise, no test pins the native value. Paths are relative to `jvm/kernel/src/eco/kernel/` unless they start with `jvm/` or `runtime/`.

**Runtime and lowering**

| Area | JVM | Native | Where |
|---|---|---|---|
| Stack overflow | exit 2 with a message naming `-Deco.stack.mb` (default 1 GiB stack) | stack depth of the native stack, different message | `jvm/runtime/src/eco/runtime/EcoMain.java` |
| Internal errors | a Java exception escaping the runtime or a kernel: exit 3 and a Java stack trace | assertion or signal | `EcoMain.java` |
| `JsArray.unsafeGet` out of range | exception, exit 3 | assertion failure | `elm/JsArray.java` |
| NaN equality | a Float in a container is compared by IEEE `==`, so two references to one NaN are unequal | a boxed Float is compared by identity first | `jvm/runtime/src/eco/runtime/Structural.java` |
| Transcendental Float functions | `java.lang.Math` (`sin`, `cos`, `atan`, `log`, ...), may differ in the last bit; `tan` as `sin/cos` and `pow`'s special cases copied as natively | C library | `elm/Basics.java`, `jvm/runtime/src/eco/runtime/Rt.java` |
| `String.toFloat` | hand-written grammar matching `strtod` on the conformance cases; other edge cases may differ | `strtod` | `elm/String.java` |
| Closure identity | two lambdas with identical bodies are different objects | LLVM may merge them, so `==` can be True | lowering (JVM_CLOSURE_002) |
| Sort comparator calls | the `List.sortBy`/`sortWith` kernels are a stable merge sort: same result, different comparator call sequence (the `eco.list.sort_with` template copies native exactly) | `std::stable_sort` | `elm/List.java` |
| Process ids | `<process:N>` numbered in the JVM's spawn order | native spawn order | `platform/ElmProcess.java` |
| Timers | a due timer is delivered in the same loop pass, possibly one pass earlier | handed back by the timer thread on a later pass | `platform/EventLoop.java` |
| `arith.divsi`/`remsi` by zero (hand-written MLIR only) | `ArithmeticException`, exit 3; `MIN / -1` wraps | undefined, SIGFPE on x86-64 | `runtime/src/codegen/jvm/JvmOpsScalar.cpp` |
| `arith.fptosi` out of range, shifts by at least the width (hand-written MLIR only) | saturates (NaN gives 0), shift amount masked | poison | `JvmOpsScalar.cpp` |

**Platform: managers, ports, flags**

| Area | JVM | Native | Where |
|---|---|---|---|
| Manager dispatch order | libstdc++ `unordered_map` order, simulated | the same for the `build` preset; the `release` preset links libc++, whose order is not modelled | `platform/NativeHashOrder.java` (test: `jvm/test/eco/kernel/platform/NativeHashOrderTest.java`) |
| Unsupported flags | Array, `Json.Value`, Bytes and Dynamic flags are refused (exit 134) with a JVM message | built by the host | `platform/Flags.java` |
| Port JSON conversion | `fromJson` refuses Dict, Set and Array ("a value of a type the JVM cannot yet build from JSON") and Dynamic ("a value of a type JSON cannot describe"); `toJson` writes `null` for Bytes and Dynamic | the test driver builds Dict, Set, Array and reads Dynamic as `{type, value}` | `platform/PortJson.java` |
| A `Json.Value` port payload holding an integral Float | rendered `1`, read back as the Int Value 1 | kept a Float | `elm/json/PortBridge.java` |
| Host-lent Bytes, stale reads in a direct build, stack walk without unwind info | none of these exist on the JVM | HEAP_097, `ECO_VALUE_STALE`, HEAP_096 | skipped: `PortBytesLentTest`, `PortDirectBuildNamedTest`, `PortDirectBuildNoCfiTest` |
| Value hashes of default-representation values | hashed in the JVM profile's representation (no tagged unions, no nullable `Maybe`) | default representation | `eco/ValueHash.java`; skipped: `HashIdentityTest`, `HashIdentityGenericTest` |

**elm/* kernels**

| Area | JVM | Native | Where |
|---|---|---|---|
| Bytes encoding over 2 GiB | a width from about 2^31 to 4 GiB is refused (message, exit 134) naming the JVM's 2 GiB limit | encodes up to 4 GiB | `elm/bytes/Encoder.java` |
| `Regex.infinity` | -1, the kernels' "no limit" | a double returned through an `i64` ABI, read as garbage that happens to mean "no limit" | `elm/Regex.java` |
| Regex `reorder_piece` | the pattern `(?:foo|foobar)baz` (SRELL's branch-optimisation bug) compiles and matches | compilation never finishes | `elm/regex/Compiler.java` (pinned by `RegexTest`) |
| Regex search at the end of the subject | follows the x86-64 (SSE4.2) search, which also tries the final position | a build without SSE4.2 (arm) does not, visible when the budget runs out | `elm/regex/Matcher.java` |
| `Time.every` start order | intervals with the same delay started by one dispatch start in first-subscription order | `unordered_map<double, ...>` order | `elm/time/TimeManager.java` |
| POSIX `TZ` without DST rules | glibc's built-in `M3.2.0,M11.1.0` | glibc first tries the `posixrules` file | `elm/time/PosixTz.java` |

**eco/kernel and eco/system kernels**

| Area | JVM | Native | Where |
|---|---|---|---|
| GC report | major collection calls `System.gc()`, minor does nothing; times are the request's, RSS from `VmRSS`, old-generation figures from the JVM heap, every other field 0 | the eco heap's figures | `eco/GC.java` |
| Crash backtrace | always `Backtrace (0 frames):` | frames on a glibc build (0 on musl) | `eco/Crash.java` |
| `applicationPath`, `argv` | the program's jar (`-Deco.application.path`, else the `java -jar` jar or `sun.java.command`, else the `java` executable); argv is that path and the program's arguments | `/proc/self/exe` and the C argv | `eco/System.java` |
| errno texts | glibc 2.36's names and texts always | a static-musl binary prints musl's | `io/Errno.java` |
| Child processes without native access | `ProcessBuilder`: no new session for a detached child, death by signal n reported as exit 128+n | `posix_spawn` with a new session, the real wait status | `io/proc/Child.java`, `io/proc/ChildJobs.java` |
| Signals | when a kernel passes a signal on to its previous effect (`Signals.chainToPrevious`, used by `Terminal`), INT, TERM and HUP end the process with status 128+n through the exit path (exit hooks run); SIGQUIT and the JVM's own signals cannot be listened to | the process dies by the signal (a shell reports the same status) | `io/Signals.java` |
| Terminal without native access | `isatty` from `/proc/self/fd`, size and raw mode through `stty` | `ioctl`, `termios` | `eco/Terminal.java` |
| `fstat`, `fchmod`, `fchown`, `futimes` | act on the path the handle was opened with, so after a rename or unlink on what the path names then | act on the descriptor | `io/fs/FsOps.java` |
| `st_blksize`, `st_blocks`, birth time without native access | estimated (4096, size in 512-byte units), birth time from the JDK | `statx` | `io/fs/FsOps.java` |
| Reads over about 2 GiB | fail as `EIO` / `std::bad_alloc` at the JVM array limit | the same error only on a real allocation failure | `io/fs/FsOps.java` |
| File watching | poll mode only: snapshots every second, events up to a second late, changes within a second coalesced | inotify | `io/fs/WatchService.java` |
| Unix socket peer pid | exact only when the peer is this process, else 0 | `SO_PEERCRED` | `io/net/UnixPeers.java` |
| `IPV6_V6ONLY` | ignored: an IPv6 listener or UDP socket is always dual-stack | honoured | `io/net/NetOps.java` |
| Unix listener file mode | set just after `listen` | before | `io/net/NetOps.java` |
| DNS lookup errors | every resolver failure is `ENOTFOUND` | `EAI_AGAIN` and others told apart | `io/net/NetOps.java` |
| Multicast default interface | emulated: the first interface that is up, supports multicast, is not loopback and has an address of the family, else loopback | the kernel's choice | `io/net/UdpHandler.java` |
| TLS local errors | JSSE failures mapped to OpenSSL reasons where unambiguous, otherwise "handshake failure"; message texts differ from OpenSSL's | OpenSSL's reasons and texts | `io/net/TlsTransport.java`, `io/ws/WsTls.java` |
| HTTP client | HTTP/1.1 only (no h2), no brotli or zstd, no connection reuse across redirects, only http and https, no SOCKS or HTTPS proxies, a request body is sent completely before a response is read | libcurl | `io/httpclient/CurlEasy.java`, `io/httpclient/ContentDecoder.java`, `io/httpclient/ProxyEnv.java` |
| HTTP/2 server HPACK | the encoder writes literals without indexing (indexed only for a full static match), so header block bytes differ; decoded headers are equal | nghttp2's encoder | `io/http/Hpack.java` |
| WebSocket permessage-deflate | a window below 15 bits deflates Huffman-only, so the bytes differ (still valid) | zlib with that window | `io/ws/WsDeflate.java` |
| WebSocket over HTTP/2, client | protocol error texts name this client's checks | `nghttp2_strerror` texts | `io/ws/Http2Client.java` |

**Not yet written down in the code.** These were reported during phase 2 but have no comment at the code yet, so their exact JVM behaviour is unconfirmed: HTTP client name resolution is a blocking `InetAddress.getAllByName` that the transfer timeouts do not bound (`io/httpclient/CurlEasy.java`); compressed streams use the JDK's zlib, whose version may give different compressed bytes than native's (output chunks are 64 KiB as natively, `io/stream/Codec.java`); the HTTP server's header byte limit counts bytes with its own accounting, so a request exactly at the limit may be judged differently (`io/http/Http1Protocol.java`); TLS 1.3 session tickets follow JSSE; an untyped `eco.dbg` of an `i1` (hand-written MLIR only) prints the boxed `Boolean`, where native prints the word. Each should get its comment and its row above.

## Changing the JVM backend

A change fits when the compiler still decides and the JVM side still transcribes, when the two JVM representation models stay separate and explicit, and when everything new is checked by the verifier and the gate.

### Examples of changes that fit the theory
- Removing an operation the JVM cannot lower by a compiler switch in the profile, with the switch's default left native-neutral and its hash token added only when off. `spanIntrinsics` is built this way.
- Supporting a new operation with one lowering in the op group it belongs to and a fixture under `test/jvm/lowering/`, keeping the error for anything still unsupported.
- A new kernel as a Java method whose descriptor follows from its MLIR declaration, ported from the C++ kernel with file and line cited, with a self-test, and checked by the kernel ABI script and the runner's kernel census.
- A new eco/system manager as an owner class that calls `Managers.provide` from its static initialiser, its blocking work on a service thread that posts plain values back.
- A JVM value for a behaviour the JVM cannot have, written at the code that produces it and in the documented-differences table, with a `SKIP-JVM` proposal only where a test pins the native value.
- A faster call path, such as calling a closure target directly, taken only where the closure's own fields prove it correct, with generic `Closure.apply` as the fallback.
- Specialized unboxed heap classes, introduced as a new, explicitly named heap rule (a new representation row), not by reading the native layout attributes.

### Examples of changes that would break the theory
- A JVM-side pass that undoes a native representation decision, such as decoding tagged words. That is a second derivation of the representation; turn the decision off in the compiler instead.
- Skipping or stubbing an unsupported operation so that more programs lower. The program then runs and computes something else.
- Working out a kernel's descriptor from its name or its Java signature. The compiler decides it; derive the descriptor from the MLIR declaration and fix the Java side.
- Branching with values on the operand stack, or leaving a local uninitialised at entry, to save a few bytes. The uniform frame is what makes stack maps correct without liveness analysis.
- Creating a second `Empty`-like object, a zero-length string beside `Empty`, or a `new Boolean`. Identity and equality depend on there being one.
- Writing a field of a published object, or touching Elm values from a second thread. Values are immutable and the program has one mutator, here as natively.
- Adding `-- SKIP-JVM:` or weakening a directive to make a test pass. A skip is only for behaviour the JVM cannot have, needs a stated reason and approval, and is listed in the user docs; anything else is a bug to fix.
- Reaching for the nearest JDK facility (`java.util.regex`, `java.net.http`, `DirectoryStream` order, `Throwable.getMessage` as an error text) in a kernel. The C++ kernel is the specification; carry its behaviour in Java.
- Building an Elm value on a service thread, or making the loop's exit depend on anything but holds.
- A JDK call that silently approximates a native behaviour. Port it, or document it in the code and in the table above.

## References

Parent: [backend.md](backend.md). Siblings: [eco-dialect.md](eco-dialect.md), [lowering-passes.md](lowering-passes.md), [native-drivers.md](native-drivers.md).

Code:

- `runtime/src/codegen/jvm/README.md`: the class-file library and the lowering, file by file.
- `runtime/src/codegen/jvm/ClassFile.{h,cpp}`, `CodeBuilder.{h,cpp}`, `JarWriter.{h,cpp}`: the class-file and jar writer and its frame discipline.
- `runtime/src/codegen/jvm/eco-jvmc.cpp`, `JvmLowering.cpp`, `JvmSymbols.cpp`, `JvmTypes.cpp`, `JvmFunction.cpp`, `JvmOpsScalar.cpp`, `JvmOpsHeap.cpp`, `JvmOpsCall.cpp`, `JvmOpsList.cpp`, `JvmTypeTable.cpp`: the driver, symbol map, representation, bodies and op groups.
- `jvm/runtime/src/eco/runtime/`: `Rt`, `Closure`, `Structural`, `Printer`, `TypeTable`, `JsNumber`, `ListOps`, `EcoMain` and the value classes.
- `jvm/kernel/src/eco/kernel/elm/` (and `bytes`, `json`, `regex`, `time`, `http`, `html` below it): the elm/* kernels.
- `jvm/kernel/src/eco/kernel/eco/`: the eco/kernel, eco/system and eco/experimental kernels and the eco/system manager hooks (`Managers`).
- `jvm/kernel/src/eco/kernel/platform/`: the event loop, tasks, effect managers (`NativeHashOrder`), subscriptions, ports, `PortJson`, flags.
- `jvm/kernel/src/eco/kernel/io/`: `Errno`, `HandleTable`, `Posix`, `Signals`, and the `stream`, `fs`, `proc`, `net`, `http`, `httpclient` and `ws` packages.
- `test/jvm/eco-jvm-profile.json`, `test/jvm/manifest.tsv`, `test/scripts/jvm-compile-corpus.sh`: the profile, the gate manifest and the corpus compile.
- `test/scripts/run-jvm-e2e.js`, `test/scripts/jvm-e2e/`, `jvm/test/hosts/`: the E2E runner, its directive reader and the port hosts.
- `test/scripts/run-jvm-fixtures.js`, `test/scripts/jvm-fixtures/`, `test/jvm/fixtures-manifest.tsv`: the `.mlir` fixture runner and manifest.
- `jvm/bootstrap/CMakeLists.txt`, `test/scripts/jvm-bootstrap.sh`, `test/scripts/jvm-bootstrap-smoke.sh`: the self-build on the JVM.
- `test/jvm/classfile/`, `test/jvm/lowering/`, `jvm/test/`, `test/scripts/jvm-check-kernel-abi.sh`: the writer, lowering, runtime and kernel tests and the kernel ABI check.
- `cmake/EcoJdk.cmake`, `jvm/CMakeLists.txt`, `deps/versions.env` (`JDK_*`): the pinned JDK 27 and the `jvm-*` targets.
- `compiler/src/Compiler/Config.elm` (`spanIntrinsics`, `bytesFusion.decode`, `jvmProfile`), `compiler/src/Compiler/GenerateMlir/Expr.elm` (`gateIntrinsic`, `spanIntrinsic`, the decode-fusion gate): the compiler switches the profile needs and the embedded profile.

Invariants (`design_docs/invariants.csv`):

- JVM_REP_001 to JVM_REP_005: the two models, `Empty`, Bool objects, boxed heap fields, JsArray.
- JVM_CLOSURE_001, JVM_CLOSURE_002: generic apply, immutability, interned capture-free closures.
- JVM_CGEN_001 to JVM_CGEN_007: symbol map, frames, unsupported operations, wide functions, method size, CAF memo, determinism.
- JVM_CGEN_008: `eco.case` dispatch and join points as native.
- JVM_LIST_001, JVM_KERN_001, JVM_PROFILE_001, JVM_DRIVER_001, JVM_DBG_001, JVM_SCHED_001, JVM_TEST_001: list templates, kernel binding, the profile, `eco make --output=x.jar`, debug output, the scheduler, the runner's directive reader.
- JVM_KERN_002 to JVM_KERN_004: kernel exactness, regex, hashes.
- JVM_SCHED_002 to JVM_SCHED_006, JVM_PORT_001, JVM_PORT_002: service threads, holds, manager order, eco/system managers, subscriptions, ports, flags.
- JVM_REP_006 to JVM_REP_008: runtime hooks, Bytes, Json values.
- JVM_IO_001 to JVM_IO_011: errno, directory order, FFM and signals, native access, handle tables, streams, the socket reactor, TLS, the HTTP client, the HTTP server, WebSocket.
- JVM_BOOT_001: the fixed point on the JVM.
- JVM_TEST_002 to JVM_TEST_004, JVM_E8_001: `SKIP-JVM`, the runner's JVM options, the fixtures manifest, documented differences.
- SPAN_020, SPAN_021: the `spanIntrinsics` and `bytesFusion.decode` switches are native-neutral at their defaults.
- KERN_006, CGEN_068, HEAP_033, SPAN_014, SPAN_015, HEAP_007: the native rules these follow.

Design documents and plans:

- `design_docs/jvm-backend/profile.md`, `census.md`, `type-table-format.md`: the profile's measurements, the operation census and the type-table payload.
- `design_docs/jvm-backend/platform.md`: the scheduler, service, manager and port API for kernel authors. `ws-transport-contract.md`, `net-connection-api.md`: the WebSocket transport and socket connection contracts. `mlir-fixtures.md`: the fixture manifest and the answer to whether the `.mlir` suites pass on the JVM. `phase2-report.md`: the phase-2 summary.
- `design_docs/jvm-backend/research2/`: the phase-2 research (kernels, E2E suites, fixtures, driver and bootstrap).
- `design_docs/jvm-backend/research/`: the research behind the plans (dialect, test corpus, kernels, hand-off).
- `plans/jvm-backend-00-master.md` and its sub-plans 01 to 08 (phase 1), `plans/jvm-phase2-00-master.md` and its sub-plans 01 to 10 (phase 2).
- `docs/jvm-backend.md`: how to build and run a program on the JVM.
