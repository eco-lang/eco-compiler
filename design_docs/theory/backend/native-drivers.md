# Native Drivers

A lowered module is run, split, linked or embedded by a small set of drivers that sit on top of the one shared backend routine. The just-in-time (JIT) driver loads the module into the running process, which is how the tests and the developer tools execute programs. The ahead-of-time (AOT) driver, for an optimized build, cuts the module into partitions while it is still in MLIR, compiles each partition on its own thread through the shared routine, and links the objects with the bundled runtime into a binary that needs nothing installed on the host. The output kind follows the file name asked for: an object file, a static executable, or a shared library or Node addon that exposes the program to a C or Node host through a small embedding interface. The drivers choose what kind of code they want and what to do with it afterward; how heap pointers are tracked and how code is optimized is decided once, in the shared routine and the passes before it.

## Thin drivers over one routine

The parent document gives the reason all tools compile through one routine: separate copies of statepoint rewriting, target setup and frame-pointer handling drift apart, and programs then behave differently depending on which tool built them. The drivers are shaped by that rule. Each one fills in a job description, chooses one of two kinds of result (a printed module, or an object file on disk or in memory, the JIT's), and then runs, links or wraps the result. The choice of how many partitions to use is part of the shared routine too, so every driver splits the same way.

The split is the one step a driver takes before the shared routine rather than after it. The AOT driver partitions the module in MLIR and then runs the routine once per partition. Each partition must carry every fact that needs the whole program, because the thread compiling it never sees the other partitions.

## The drivers and what each is for

The four drivers differ in who calls them and what they do with the finished code.

- The product compiler calls the AOT driver as a library. The compiler is written in Elm and compiles itself, so for `eco make` to produce a native binary without spawning a second tool, the compiled compiler has to reach the lowering directly. It does so through a small C interface inside the one `eco` process, passing the module as a temporary MLIR bytecode file. Binaries that do not carry the backend get weak stand-ins for that interface that report failure, so every AOT binary links whether or not it contains the driver.
- The bootstrap compiler is a command-line program built on the same library. It can start from Elm source by way of the JavaScript-hosted front end, or start from an object file and only relink.
- The developer tool prints the module after any stage of the lowering, or runs it in the JIT. It can stop after the eco-level or the structured-control-flow layer of the pass list, as [lowering-passes.md](lowering-passes.md) describes.
- The test harness runs MLIR in the JIT inside the test process, so thousands of end-to-end tests pay nothing for starting a process or linking.

For AOT output, the kind of result follows the file extension. An object file stops after emission. A shared library or Node addon links the embedding entry. Any other name links a standalone executable with the entry stub. All of them share everything up to emission and differ only in the entry object and the link, so the build command's choice of output by extension needs no further options.

## Splitting the module before LLVM sees it

The largest module the backend compiles is the self-hosted compiler, and lowering it as one module is dominated by steps that LLVM performs serially over the whole module: translation, whole-program passes and a bitcode round trip. An MLIR context can be shared between threads and an LLVM context cannot. Splitting the final LLVM-dialect module in MLIR therefore lets each worker translate its own partition into a private LLVM context, with no serialized copy of the whole module passed between threads. An optimized executable is split this way, as is an object file whose exported symbols the caller names. A development build with optimization off is not split.

The splitter gives every symbol exactly one role in each partition. A defined function is owned by one partition and emitted there. Elsewhere it appears either as a declaration or, for the small capacity-checking helpers, as a body copied in so that LLVM may inline it but must not emit it. Those roles are what keep the partitions independent:

```text
buildPartitions(module, N):
  g = symgraph::build(module)            # symbol edges: calls, address-of
  cost[f] = op count of each defined function
  owner: functions by cost desc (then name), each to the least-loaded partition (LPT)
  each defined global goes to the owner of its first referrer, else partition 0
  for each partition p, each symbol's role is one of:
    1 owned        cloned with its body
    2 import copy  a `$cap` body owned elsewhere, reached by calls (only at -O>0);
                   cloned as available_externally so it can be inlined
    3 declaration  anything an owned or imported body names; cloned without a body
  exports[p] = owned functions that another partition declares or imports
  module flags are cloned into every partition; other non-symbol ops go to partition 0
  error if any declaration or copy lacks its owner's eco-cap-* facts
```

From `runtime/src/codegen/EcoSplit.cpp` (`buildPartitions`).

Notice that balancing uses only operation counts, that a global follows the first function that refers to it, and that only the capacity helpers are copied across partitions. A missing capacity fact on a copy stops the build; it is never treated as a lost optimization. The symbol graph is the same one the planning passes use, so the splitter and the planners agree on who calls whom.

Each worker thread translates its partition and runs the shared routine in partition-worker mode, which marks the job as already split so the routine never splits it again. Every partition is optimized at full strength. Losing inlining across partition boundaries measures within noise on the compiler's own run time, so the design has no machinery for replicating functions across partitions or for cross-module optimization.

When the requested output is a single object file and the module was split, the partition objects are joined into one by a relocatable link. Windows linkers have no relocatable link, so object output there is not split, while executables are.

LLVM's own module splitter, working on the translated module, is used only for configurations the MLIR split cannot serve, such as statepoint rewriting placed after the optimizer or an MLIR context without threads. There LLVM's splitter is used as it comes: refining it with size balancing or call-graph clustering would help only if one partition finished well after the others, and measurements show that none does. Serializing the whole translated module and re-reading it lazily in each worker is not used at all: it costs exactly the serial round trip that splitting in MLIR avoids.

## Whole-program facts travel with each partition

Every fact that needs the whole program is decided before the split and carried into each partition as an attribute or a module flag. The lowering pipeline's last passes decide which functions are reachable, where nursery capacity checks are hoisted into callers, and which functions can never collect; the compiler itself folds constant thunks. Deciding such a fact after the split, on the LLVM side, would need each worker to read the other partitions' bodies, and the partitions would stop being independent.

The facts are checked at both ends of the hand-off. The splitter copies the module flags into every partition and declares each cross-partition symbol with all of its owner's attributes, and stops with an error when a declaration or a copy lacks the owner's capacity stamps. Inside each partition, the shared routine checks every function locally against its stamps, refuses a capacity stamp that arrives without the plan's module flag, refuses to work out a capacity plan of its own on a partition, and strips the flags once it has used them. A copied helper body that reaches statepoint rewriting is also an error. These checks are hard failures because a silently wrong stack map or capacity plan is a garbage collection safety bug, not a slow program.

## The link

The parent document explains why the Linux link uses nothing from the host: users must be able to unpack a bundle and run `eco make` with no toolchain installed. The link step implements that with one link profile per output kind. Every input in the bundle's profiles is an absolute path into the bundle's runtime directory, worked out when the compiler runs, and the linker is the bundled `ld.lld`. Paths recorded when the compiler is configured would point at the machine that built it. Development builds use profiles that link with the host toolchain instead.

On Linux, executables link statically against musl. Shared libraries and Node addons cannot, because a static musl object cannot be loaded into a Node process built on glibc. They link against a second set of position-independent archives, built for the glibc interface and shipped in the same bundle, with a static libc++ whose symbols are hidden so it cannot clash with the libstdc++ that Node loads. So each output kind has one link mode that works: a dynamic executable is the hardest case to make work everywhere and is not the product, and a fully static shared library is a contradiction. There is no option to choose the mode.

The memory copy and fill functions come from LLVM's C library and are placed ahead of musl on the link line, because musl's versions are a measurable cost on small copies. All five are replaced together, because musl's move routine jumps into its own copy routine.

An executable's runtime and kernel code is laid out ahead of the program's own code. By default a linker places code in input order, so the program's objects would come first and every byte of generated code would shift the runtime behind it, changing the alignment of its hot loops. Two builds of one program that differ only in unrelated generated code then ran byte-identical runtime code 5 to 10 % apart (plans/lss-capture-qualified-members.md §9.6). An augmenting linker script gives the project archives' code its own output section placed before `.text`, right after the fixed-size PLT sections, so its offset within the page no longer depends on the program. It has to come before `.text`, because a linker gives an input section to the first rule in script order that matches it. Shared libraries are left to the default order.

On macOS the link goes through the compiler driver that `xcrun` locates when the link runs. Tool paths recorded at configure time would point into the build server's Xcode and fail on other Macs. The oldest supported macOS version is pinned, so it does not drift with whatever machine built the compiler.

On Windows the link goes through `clang-cl`, found on the path when the link runs, because that driver locates the Visual Studio build tools and the Windows SDK; unlike the Linux bundle, this link needs those tools on the host. The C runtime is linked statically, so the binary needs no separate runtime installed. Incremental linking is turned off, because it routes functions through a table of jump stubs and the stack maps would then record a stub's address instead of the function's. Windows builds produce executables and object files, not shared libraries.

The link must keep the stack map section, since the collector reads it from the running image to find roots. Removing unused sections at link time is therefore opt-in, and it comes with an explicit rule that keeps the stack maps.

## Entry points

Each output kind has its own entry code, chosen by the link, and that entry code is the only part of the program that differs between them.

An executable's entry stub supplies the C `main`. It finds the stack map section in the running image so the collector can locate roots, calls the program's compiled main, and exits. The compiled main returns the value of Elm's `main`, not a status: for a program whose `main` is Unit, that value is the embedded constant for Unit, which is not zero. The stub therefore exits with the code the program set through the runtime, which is zero unless the program asked for another.

A shared library exposes a C interface instead of `main`: start, stop and wait for an application, send a message to a port, subscribe to a port's output, and register a hook that reports when the program goes idle. All Elm code runs on one dedicated thread, the eco thread. Host threads only queue bytes and wake that thread's loop. This keeps the heap with its single mutator, so calling Elm or touching the heap from a host thread is never allowed.

The Node addon wraps that C interface as a native Node module that looks like the JavaScript target's output: the host calls `init` on the program's root module, and messages cross the boundary as JSON strings. The exception is a bytes port, whose whole payload is `Bytes`: there the addon hands the host a `Uint8Array` and takes a `Uint8Array`, `ArrayBuffer` or `DataView`, as the JavaScript target does. That channel is interim ([scheduler-and-services.md](../runtime/scheduler-and-services.md)). A value or flags that do not fit the program's types make `send` or `init` throw, as on the JavaScript target, because the runtime checks host JSON before the program sees it; a refused `init` may be retried. Its liveness follows the same rule as the JavaScript target. An idle program must not keep Node's event loop alive, but a program with pending work must, so the addon holds a reference on Node's loop only while the idle hook reports that the scheduler is busy, or while a value the program sent is still on its way to a subscriber. Without that second condition Node could exit with the value undelivered, where the JavaScript target would have called the subscriber at once. The scheduler reports busy while the program holds a counted claim, a hold, on something it asked for ([scheduler-and-services.md](../runtime/scheduler-and-services.md)).

## The JIT

The JIT loads a whole program into the running process lazily: before `main` it runs only the MLIR pipeline, closed world as for an executable, and links the program's data and the code that starts it; every other function is lowered and linked the first time it is called. Lowering is the AOT driver's own partition worker, so JIT code is AOT code: a unit of the program, a function plus the callees certain to run with it, is cloned out of the finished MLIR module, which never changes again, and lowered by the shared routine into one object in memory. JIT objects differ from AOT ones only where the in-memory linker forces it: thread-local state is reached by calls, because the linker mis-links the inline form. Every function's public address is a stub, one indirect jump through a slot, written as bytes before `main`. The slot first leads to a resolver, assembly that saves the caller's arguments and waits while a compile thread lowers and links the unit; then the slot holds the body. A unit calls a function of another unit by loading that function's slot and calling through it, and calls the runtime through the in-memory linker's address table, so a call between units costs one indirect call, as it would through a shared library's table, and no stub of either kind. The waiting thread is the program's only mutator, so no collection can start while it waits, and the compile threads never touch the heap (HEAP_102). The unit plan is a pure function of the module, so the same objects come out lazily or eagerly, at any thread count (CGEN_106). After `main` starts, compile threads that no first call needs lower units nobody has called yet, by default first the units that the units called so far refer to (a unit of closure wrappers only is not speculated on its own: a reference to it counts as a reference to the functions it wraps, so the wrapper is lowered on demand; one step from called code every reference counts, a closure made as much as a call, and further out only direct calls; with `--speculate=plan`, in unit plan order), at a lower priority and within a memory budget, and keep each object without linking it. Speculation is bounded: `refs` reaches only a few references beyond the functions the program has actually called, and no new job starts once the program has made no first call for a while (100 ms, or a tenth of its run so far if longer), so a program that has settled runs without background compilation; the unit's first call then only links and publishes it, on the one compile thread that serves first calls, while the program waits as before. A speculative failure is never reported (the unit is lowered again on its first call), and every exit through `std::exit` stops the speculative threads first (HEAP_103).

The collector finds roots through stack maps and by unwinding the stack, so JIT code must be visible to both. Every object is linked into one reserved code slab, so references between objects always reach. The code of all units is packed together from the slab's bottom and their data from its top, so the code that runs together shares pages and cache lines as it does in an executable; a page that already holds running code is briefly writable while the next unit is linked, which is safe only because the one thread that runs JIT code is waiting for that unit or has not started. and before any slot points into a unit the JIT adds the unit's stack map section to the runtime's map and registers its unwind tables with LLVM's unwinder. On Linux the objects are linked with LLVM's JITLink (`ECO_JIT_LINKER=rtdyld` selects the older RuntimeDyld): a memory manager over the slab packs them as above, each link is one object with one lookup, and an allocation action registers the unit's whole unwind section with LLVM libunwind's dynamic-section entry point. The data unit is linked as a few slices of at most 2,000 globals, because JITLink's symbol checks in an LLVM built with assertions grow faster than linearly with a graph's symbols. Under JITLink on Linux x86-64 the units also reach the nursery bump state and the root-stack cursor as AOT code does, through initial-exec TLS instead of a runtime call: before linking, each object's initial-exec references to those two thread-local words become plain GOT loads, and the JIT defines the two names as constants holding their offsets from the thread pointer, which the host executable's own static linker fixed (`ECO_JIT_TLS=0` keeps the calls; RuntimeDyld, which binds initial-exec references wrongly, always does). Elsewhere RuntimeDyld links the objects and the unwind tables are registered one frame description at a time, because LLVM's unwinder takes single frame descriptions from `__register_frame`; on Apple's ARM machines the JIT also undoes an address shift that RuntimeDyld applies to those descriptions. Without these steps the collector misses roots in JIT frames, and deeply recursive programs corrupt their heap. A unit that fails to lower after the program started ends the process with status 125 and one line naming the function, since the program cannot go on without it.

AOT binaries get the runtime and the kernels by linking their archives. The JIT has no link, so it registers every name JIT code may call in a table, and it never searches the process for a name: a host that searched would find different names on glibc, static musl, macOS and Windows, and would hide exactly the names the table lacks. The table is generated at build time from the runtime and kernel archives (every defined symbol with an eco or kernel prefix, read with `llvm-nm`), so a new runtime or kernel export needs nothing but its prefix, plus a short hand list of the libc and libm functions that LLVM's code generator calls on its own, which a build-time probe checks against what LLVM emits. Taking the address of every archive symbol also makes a JIT host link every kernel member a program can call, with no archive linked whole. A module that calls a name outside the table is refused before `main`, with the missing names in the error, and each unit is checked again before it is linked (CGEN_102).

The `eco-run` host runs one program per process on this engine. It reads the MLIR file into memory once, prepares the program, and runs the guest on the program thread through the start sequence every host shares, so the guest's argv, exit status and signals are the process's own. Every failure the host detects itself, before the guest's `main` or when a unit called later cannot be lowered or linked, ends the process with one line and status 125, without running exit handlers that could collect while the program is stopped in the resolver. A harness tells that apart from a guest that exits 125 by a ready file the host writes just before `main` and rewrites as failed on such a failure (SYS_009).

With `--cache-dir` (which `eco run` always passes) the host keeps the object of every unit it linked in a per-unit cache, so a later run, also after an edit, lowers only the units whose content changed. A unit's key is a digest of its unit module as the engine is about to lower it, of its lowering request, and of everything else that changes an object: the host binary's build ID, the target, the linker and TLS flavour, and the environment variables lowering reads (JITC_001, JITC_002). The engine looks each unit up between cloning its module and lowering it, on the compile thread that makes it (speculative jobs included), and hands a verified hit to the same link and publication as a fresh object; a missed object is copied for the cache only after its unit linked, and a detached writer stores it, so units that speculation lowered but nobody called are never stored and the cache never delays the guest or its exit (JITC_003). A cached object that fails to link is deleted and the unit lowered afresh.

`eco-run` is one process per program: the module is optimised up front, units are lowered on first call by compile threads while the program waits (or all before `main` with `--eager`), calls go through stubs and slots into one code slab, and each unit brings its stack-map section. Spare compile threads lower units ahead of their first call (speculation); such a unit is linked only when the program first calls it. Every object the engine links or announces passes one listener before its slots are published, so tools see a unit before its code can run: a code map that grows without a lock and that the crash report reads, and on request a perf map; under JITLink on Linux, link plugins add a jitdump for `perf inject --jit` and registration with the GDB JIT interface. The crash report is a signal handler that prints a frame-pointer backtrace with the JIT names and then lets the process end by the same signal, so a crash looks to a shell as it does for the native executable (SYS_011).

## Changing the drivers

A change fits when the drivers stay thin, every whole-program fact is settled before the split, and Elm code stays on its one thread.

### Examples of changes that fit the theory
- A whole-program analysis is computed in MLIR or in the compiler, carried as an attribute or module flag, checked by the splitter when it crosses a partition boundary, and checked again locally by each worker. Reachability, the leaf stamps and the capacity plan all work like this.
- An output kind or platform becomes a link profile or a per-platform link function in the link step, plus an extension in the output choice. The macOS and Windows links and the glibc profile for libraries have this shape.
- A host-facing capability, such as a flag, a hook or another kind of port, extends the embedding C interface, keeps Elm on the eco thread, and lets the Node addon wrap it.
- An optimization tier or setting becomes an option on the job description that the shared routine honors, so every driver gets it at once.
- A kernel that must keep the program alive takes a hold through the scheduler's interface rather than adjusting a counter directly, so the idle hook stays truthful for embedded and Node hosts.
- A runtime function the compiled code calls needs a JIT prefix (`eco_`, `elm_`, `Elm_Kernel_`, `Eco_Kernel_`, `Eco_System_`, `Eco_Runtime_`) and nothing else: the JIT symbol table is generated from the archives. A new LLVM intrinsic in the lowering needs a line in the libcall probe, and a new libcall an entry in the libcall list.

### Examples of changes that would break the theory
- Re-implementing statepoint rewriting, internalization or the partition count inside one driver. The copies drift; route the change through the shared routine.
- Computing a whole-program fact after the split, or letting one partition read another's bodies. It destroys the independence the split depends on; decide the fact in MLIR and stamp it.
- Downgrading a missing or inconsistent stamp at a partition boundary to a warning. A wrong plan or leaf stamp is a collector safety bug; fix the producer.
- Recording toolchain paths at configure time in a shipped bundle, or adding a dependency on a host library to a bundle profile. The bundle then works only on the build machine; resolve the path when the compiler runs and ship the input.
- Calling Elm or touching the heap from a host thread in the embedding layer. The heap has one mutator and no write barrier; queue bytes and wake the loop.
- Making the executable link dynamic, or adding an option whose only legal value is its default. Each output kind has one correct link mode.
- Treating the value the compiled main returns as an exit status. It is an Elm value; use the exit code the runtime holds.

## References

Parent: [backend.md](backend.md). Siblings: [eco-dialect.md](eco-dialect.md), [lowering-passes.md](lowering-passes.md).

Code:

- `runtime/src/codegen/EcoBackend.h`, `runtime/src/codegen/EcoBackend.cpp`: `runEcoBackend`, `EcoBackendJob`, `BackendKind`, `PartitionWorkerInfo`, `choosePartitionCount`, `rs4gcAfterOpt`.
- `runtime/src/codegen/EcoNativeDriver.h`, `runtime/src/codegen/EcoNativeDriver.cpp`: the AOT pipeline, output choice by extension, `linkExecutable` and its link profiles, `gcSections`. Header comments that mention a `clang++` link driver and Linux-only output are out of date.
- `runtime/src/codegen/EcoNativeAPI.h`, `runtime/src/codegen/eco_native_stub.cpp`: the C interface the compiler calls, and its weak stand-ins.
- `runtime/src/codegen/EcoSplit.h`, `runtime/src/codegen/EcoSplit.cpp`: `buildPartitions`, `lowerMlirSplit`.
- `runtime/src/codegen/EcoBootConfig.cpp`: bundle path resolution when the compiler runs.
- `runtime/src/codegen/eco-boot.cpp`, `runtime/src/codegen/ecoc.cpp`: the bootstrap compiler and the developer tool.
- `runtime/src/codegen/eco_entry.cpp`: the executable entry stub and `eco_get_exit_code`; the start sequence it runs is `eco::runProgram` in `runtime/src/platform/ProgramStart.cpp` (HEAP_104).
- `runtime/include/eco/eco_embed.h`, `runtime/include/eco/eco_embed.hpp`, `runtime/src/embed/eco_embed.cpp`, `runtime/src/embed/eco_node_addon.cpp`: the embedding C interface and the Node addon.
- `runtime/src/jit/EcoProgramLoader.cpp`, `runtime/src/jit/EcoLazyEngine.cpp`, `runtime/src/jit/EcoUnitScheduler.cpp`, `runtime/src/jit/EcoStubBlock.cpp`, `runtime/src/jit/EcoJitResolver.cpp`, `runtime/src/jit/EcoJIT.cpp`, `runtime/src/jit/EcoJITLink.cpp`, `runtime/src/jit/CodeSlab.cpp`, `runtime/src/jit/EcoSpeculation.cpp`: the lazy JIT (loader, engine, compile threads, stubs, resolver, object linker and its JITLink layer, code slab, speculation); `runtime/src/codegen/EcoUnitPlan.cpp`, `runtime/src/codegen/EcoUnitLowering.cpp`: the unit plan and the lowering of one unit.
- `runtime/src/codegen/EcoRunner.cpp`, `runtime/src/codegen/RuntimeSymbols.cpp`, `runtime/src/codegen/JitSymbolTable.h`, `cmake/EcoGenJitSymbols.cmake`, `runtime/src/codegen/JitLibcSymbols.cpp`, `runtime/src/jit/symbols/`: the test harness and the generated runtime symbol table with its libcall probe and host checks (`check-jit-symbols`).

Invariants (`design_docs/invariants.csv`):

- CGEN_074, CGEN_081 to CGEN_083: capacity hoisting, closed-world reachability and the MLIR split.
- HEAP_010: the Unit constant returned by the compiled main.
- PORT_001 to PORT_009: ports and embedding, with PORT_006 for the single eco thread, PORT_008 for bytes ports and PORT_009 for checking host values.
- LIVE_001 to LIVE_006: program liveness and the idle hook.

Design documents: `design_docs/mlir-level-partitioning-whole-program-steps.md`, `design_docs/lld-in-eco.md`, `design_docs/distribution.md`.
