# JVM kernels

`src/eco/kernel/`: the Java kernels of the JVM backend, built into `build/jvm/eco-runtime.jar` with the runtime
by `cmake --build build --target jvm-runtime`. Each is a port of its C++ kernel (JVM_KERN_002), bound by
`runtime/src/codegen/jvm/JvmSymbols.cpp` (JVM_KERN_001):

- `elm/`: `Elm_Kernel_<Module>_<name>` -> `eco.kernel.elm.<Module>.<name>`, the elm/* packages
  (`elm-kernel-cpp/`), with helper packages `bytes`, `json`, `regex`, `time`, `http` and `html` (the HTML
  writer and XSS filters). Owners: [phase 1 sub-plan 06](../../plans/jvm-backend-06-kernel.md),
  [phase 2 sub-plan 04](../../plans/jvm-phase2-04-elm-kernels.md).
- `eco/`: `Eco_Kernel_<Module>_<name>` -> `eco.kernel.eco.<Module>.<name>`, eco/kernel, eco/system and
  eco/experimental (`eco-kernel-cpp/`, `system-kernel-cpp/`, `experimental-kernel-cpp/`), and
  `Eco_System_registerManager_<Home>` -> `Managers.registerManager_<Home>`.
  Owner: [phase 2 sub-plan 05](../../plans/jvm-phase2-05-eco-kernels.md).
- `platform/`: the scheduler, managers, ports and flags ([sub-plan 02](../../plans/jvm-phase2-02-platform.md),
  API in `design_docs/jvm-backend/kernels-and-platform.md §2`).
- `io/`: the service machinery of the system kernels (errno, handle tables, libc through FFM, signals,
  streams, files, processes, sockets, TLS, HTTP, WebSocket).

Phase 4: a kernel calls its callback's typed entry for the kinds it holds (`call_C_O`, `call_JJ_J`, ...;
`design_docs/jvm-backend/closures-and-calls.md` §3.1, §11), builds values through the typed factories of
`eco.runtime.Shapes`, and keeps runtime state as a raw value plus its kind (`platform/KSlot`, `Task`;
`design_docs/jvm-backend/values-and-shapes.md §6`). A *twin* `m$<P>_<R>` is a kernel method with primitive
positions where the original has `Object` (`design_docs/jvm-backend/closures-and-calls.md §14`); `tools/KernelTwins.java`
builds the table of twins into the runtime jar, and `jvm/test/kernel/KernelTwinsTest` compares every
twin with its original.

Phase 5: kernels take and return Elm Strings as `Empty`, `eco.runtime.EStr` or `ERope` and work on them
through `eco.runtime.EStrs` (`design_docs/jvm-backend/strings-bytes-lists.md §1`). `Rt.str` gives a `java.lang.String`
only where a JDK API needs one, and `Rt.fromJavaString` brings JDK text back; text read from or written to
bytes goes through `EStrs.fromUtf8`/`writeUtf8` and `io/stream/Utf8Text` without a `java.lang.String`.
`elm/String` also has the four uncons-fusion entries `unconsChar`, `unconsRest`, `charFrom` and
`restFrom`. `eco/HashOps` holds the typed helpers that generated code calls for the hash operations; each
is one step of the walker in `eco/ValueHash`, which also reads and fills the hash slot of a top-level
`eco.runtime.HashSlot` object.
