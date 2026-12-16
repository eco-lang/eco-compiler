---
status: partial
updated: 2026-12-13
remaining: "PortJson.fromJson of Dict, Set, Array and Dynamic payloads (refused with a message; no test in the target needs them) and flags of type Array, Json.Value, Bytes and Dynamic (refused). Everything else is done: see As built."
---

# JVM phase 2 — 02: platform foundations

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (E4, E5, E12). Research:
`design_docs/jvm-backend/kernels-and-platform.md` §2.5, §2.6, §1.5 (WP01); theory `runtime/scheduler-and-services.md`; native
`runtime/src/platform/*`, `elm-kernel/src/EffectManagerRegistry.cpp`.

## Goal

The scheduler services every asynchronous kernel needs, so kernel packages can be written in
parallel against one stable API. Package `eco.runtime.platform` (existing) and `eco.kernel.system.io`
(new).

## API to deliver (names fixed here; kernel agents code against them)

- **`EventLoop`**: `Hold acquireHold(String why)` / `hold.release()` (idempotent, token-checked);
  `void post(Runnable onEcoThread)` callable from any thread, waking the loop; `void
  runOnService(Callable<T> work, Consumer<T> onEcoThread, Consumer<Throwable> onError)` that
  takes a hold, runs `work` on a virtual thread, and posts the result; timers as today.
  The loop exits when the run queue and completion queue are empty and no hold is outstanding.
- **`Tasks`**: helpers to build a Task from a blocking supplier (`Tasks.blocking`), from a
  callback registration with a kill action (`Tasks.binding`), and to complete with `succeed`/
  `fail` values built on the eco thread.
- **`Managers`**: `register(String home, Manager m)`; dispatch of commands and subscriptions in
  native order; `Manager` gets `onEffects(cmds, subs)` and a router (`sendToApp`, `sendToSelf`).
  Support managers implemented in Java and, if the compiler emits any Elm `effect module`
  through `Platform` kernels, those too (check what the MLIR does for elm/time, elm/http,
  eco/system; RA §3 says which are C++ natively).
- **Subscriptions**: `Sub` gathering alongside `Cmd`, `Platform.worker` re-running
  `subscriptions` after each update as native does.
- **Ports**: `Platform.registerIncomingPort`/`registerOutgoingPort` kernels with the signatures
  the corpus shows; `eco.runtime.platform.Ports` host API: `PortHost` interface, registration by
  system property / service file so a test host on the classpath is attached at start-up;
  payload conversion driven by the type table as native port codecs do.
- **Flags** stay as phase 1.
- **Exit and lifetime**: `EcoMain` exit code, exit hooks, flush order, behaviour of a program
  that calls an exit kernel while holds are outstanding — as `eco_entry.cpp`/native runtime.
- **Mutable roots**: a `Ref`/table facility for kernels that keep state off the Elm heap.

## Work

1. Read the native runtime and write `design_docs/jvm-backend/kernels-and-platform.md §2`: the API above, the
   dispatch order rules, threading rules, with file:line references to the C++ each rule copies.
2. Implement, keeping all phase-1 behaviour (G2's 78 tests are the regression gate).
3. Self-tests: holds and exit, cross-thread post under load, service errors, manager dispatch
   order, subscription diffing, port round trips with an in-test host, kill of a blocked task.
4. Publish the API early: within the first hour write the interfaces (compiling stubs) into the
   tree so kernel agents can compile against them, then fill them in.

## Done when

`jvm-selftest` passes; G1/G2 still pass; `design_docs/jvm-backend/kernels-and-platform.md §2` is written; the port E2E tests that need
only elm/core plus ports pass once the runner's hosts exist (sub-plan 03).

## Owner and files

One agent: the only editor of `runtime/jvm/src/eco/runtime/platform/**`,
`system-kernel/jvm/src/eco/kernel/system/io/**`, `elm-kernel/jvm/src/eco/kernel/elm/{Platform,Scheduler,Process}.java`,
`runtime/jvm/src/eco/runtime/EcoMain.java`, their self-tests, `design_docs/jvm-backend/kernels-and-platform.md §2`.
Requests from kernel agents for additions come through the master.

## As built (2026-12-13)

- `eco.runtime.platform` (17 classes, about 4,300 lines with Platform/Scheduler/Process): EventLoop (holds of five
  kinds, `post`, `runOnService`, async sources, quiescence listeners, stop hooks, timers), Tasks, Managers with
  `NativeHashOrder` (libstdc++ `unordered_map` order; the libc++ `release` order is not modelled), KeyedSubs,
  Router, Ports, PortHost, PortJson, Flags. `eco.kernel.system.io`: Ref, HandleTable (then Errno, Posix, Signals from the
  kernel work packages). API and rules: `design_docs/jvm-backend/kernels-and-platform.md §2`.
- Since the first outcome: elm/json installs `PortJson.JsonBridge` (`eco.kernel.elm.json.PortBridge`, from
  `Json`'s static initialiser); `TypeTable` has public accessors (`kind`, `typeName`, `fieldType`,
  `ctorFirstField`, ...), so PortJson no longer reads `type_meta` reflectively; the eco/system manager hooks bind
  through `Eco_System_registerManager_<Home>` to `eco.kernel.system.Managers` (JVM_SCHED_005).
- Invariants JVM_SCHED_002..006, JVM_PORT_001, JVM_PORT_002. Self-tests PlatformTest, PlatformServicesTest,
  NativeHashOrderTest (`test/jvm/selftest/eco/runtime/platform/`; the class comment in NativeHashOrder.java still names the
  old path `test/jvm/selftest/kernel/`).
- Gap (E8, documented): PortJson refuses to build Dict, Set, Array and Dynamic from JSON; flags of type Array,
  Json.Value, Bytes and Dynamic are refused.
