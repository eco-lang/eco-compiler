---
status: partial
updated: 2026-12-13
remaining: "Sub-plan 08 only: verify `eco make --output=x.jar` on a full-bootstrap `eco` and add the install/CPack rule for lib/eco-runtime/jvm/eco-runtime.jar. Everything else is done and verified on the final tree (2026-12-13): T-E2E 1,913 pass / 6 approved skips, stress 115/115, T-MLIR 235/235 of 522 rows, T-BOOT fixed point via the jvm-bootstrap target, native elm-tests and full passed."
---

# JVM backend phase 2 — master plan

Phase 1 (`plans/jvm-backend-00-master.md`) delivered `eco-jvmc`, a Java runtime and an elm/core
kernel, with 961 + 78 E2E tests passing on JDK 27. Phase 2 makes the JVM a complete target:
every kernel, the full E2E suite, the `.mlir` fixtures, `eco make --output=x.jar`, and a
compiler self-build on the JVM.

Phase 1's decisions D1–D11 and its orchestration protocol still hold; this plan adds E1–E12.

| # | Sub-plan | Delivers |
|---|---|---|
| 01 | [jvm-phase2-01-lowering-and-compiler.md](jvm-phase2-01-lowering-and-compiler.md) | Lowering additions, `Eco_Kernel_*` binding, bytes-decode switch, `eco.case` fix |
| 02 | [jvm-phase2-02-platform.md](jvm-phase2-02-platform.md) | Scheduler foundations: holds, completion queue, managers, subscriptions, ports |
| 03 | [jvm-phase2-03-runner.md](jvm-phase2-03-runner.md) | Runner for all suites: manifest v2, HTTP test server, port hosts, stress tier |
| 04 | [jvm-phase2-04-elm-kernels.md](jvm-phase2-04-elm-kernels.md) | Java ports of every `elm-kernel-cpp` package |
| 05 | [jvm-phase2-05-eco-kernels.md](jvm-phase2-05-eco-kernels.md) | Java ports of `eco-kernel-cpp`, `system-kernel-cpp`, `experimental-kernel-cpp` |
| 06 | [jvm-phase2-06-e2e-full.md](jvm-phase2-06-e2e-full.md) | Burn-down of the full E2E suite and the stress tier |
| 07 | [jvm-phase2-07-mlir-fixtures.md](jvm-phase2-07-mlir-fixtures.md) | `.mlir` fixture suites on the JVM |
| 08 | [jvm-phase2-08-driver.md](jvm-phase2-08-driver.md) | `eco make --output=x.jar` in every host |
| 09 | [jvm-phase2-09-bootstrap.md](jvm-phase2-09-bootstrap.md) | Compiler self-build and fixed point on the JVM |
| 10 | [jvm-phase2-10-close-out.md](jvm-phase2-10-close-out.md) | Invariants, theory, docs, native regression check |

Research (read the relevant report before a phase): `design_docs/jvm-backend/README.md §7`
`design_docs/jvm-backend/kernels-and-platform.md §1.5` + `.tsv` (every kernel function, work packages), `design_docs/jvm-backend/README.md §7.3` + TSVs (suites,
harness features, native-only tests), `design_docs/jvm-backend/lowering.md §6` + `.tsv` (fixture kinds, measured gaps),
`design_docs/jvm-backend/README.md §7.4` + `design_docs/jvm-backend/README.md` §7.4 (driver design, self-compile experiment).

## Requirements (from the user, 2026-12-13)

1. Driver integration: `--output=x.jar`.
2. All `elm/*` kernels, as in `elm-kernel-cpp/`, in Java.
3. All eco kernels, as in `eco-kernel-cpp/` and `system-kernel-cpp/`, in Java.
4. The full suite of E2E tests passing.
5. Examine the `.mlir` suites and determine whether they can pass on the JVM too.
6. A compiler self-build bootstrap under the JVM.

## Targets

**T-E2E (requirement 4).** The 22 suites the native `test` binary registers: 1,919 tests (1,689
that run a program, 230 `COMPILE-ERROR`). Today 1,039 pass. A separate stress tier runs
`stress-elm` (115) at reduced size. Not in the target, with the reason recorded in the manifest:
`elm-bugs` and `elm-bug-fixes` (no native runner runs them) and the `conformance` scripts
(local-only natively). Every test is `PASS`, or `SKIP` with a `-- SKIP-JVM: <reason>` directive
the master approved; the final report lists every skip.

**T-MLIR (requirement 5).** Every one of the 517 `.mlir` files has a manifest row: runs and
passes on the JVM, or is out with a reason (native IR shape, native representation, hand-written
`llvm.*`, span model). Target: the executable fixtures that need no native representation
(about 198) plus the 37 verifier-negative fixtures. The answer to "can they pass" is the
manifest itself, with counts.

**T-BOOT (requirement 6).** `cmake --build build --target jvm-bootstrap`: the JS-hosted compiler
compiles the compiler under the JVM profile to M1 and a jar; that jar, on a JVM, compiles the
compiler again to M2 and a second jar; M1 == M2 and jar1 == jar2 byte for byte.

**T-DRIVER (requirement 1).** `eco make src/Main.elm --output=app.jar` produces a jar that
`java -jar app.jar` runs, from the JS-hosted compiler, the native `eco` and the JVM-hosted
compiler.

## Decisions

**E1. Kernel binding covers every prefix.** One table in `JvmSymbols` maps a kernel symbol to a
Java class: `Elm_Kernel_<M>_<n>` → `eco.kernel.elm.<M>`, `Eco_Kernel_<M>_<n>` →
`eco.kernel.eco.<M>`, and any other prefix the corpus shows gets an explicit row. Descriptors
still come from the MLIR declaration. `test/scripts/jvm-check-kernel-abi.sh` checks every census.

**E2. The compiler stays the decider.** Where the default configuration emits ops that describe
native memory (bytes decode fusion's `eco.span.*`), a native-neutral config switch turns them
into kernel calls for the JVM profile, as `spanIntrinsics` did. Ops with plain value semantics
(`eco.int.bitmap_index`, `eco.hash` if needed) are lowered. Each new switch defaults to current
behaviour, adds a hash token only when off, and is proven byte-identical at default.

**E3. The native lowering is the reference for op semantics.** `eco.case` dispatch must agree
with `EcoControlFlowToSCF.cpp` for every case kind and arity, including a scrutinee that matches
no tag. Any other disagreement found by the fixtures is fixed the same way.

**E4. One eco thread, plain values in.** All Elm code runs on the eco thread. Blocking work runs
on service threads (virtual threads or NIO), which never touch Elm values: they post plain Java
values to a completion queue, and the eco thread builds the Elm values (SYS_003/004). The event
loop exits when the run queue is empty and no hold is outstanding; holds are tokens, released
exactly once.

**E5. Managers and ports are runtime services.** Effect managers register by home string with
the same dispatch order as `PlatformRuntime.cpp`, so `Debug.log` order matches native.
Subscriptions are supported. Ports have a Java host API; test hosts live in the test tree.

**E6. Exactness, restated.** A kernel is a port of its C++ file, not of the JavaScript original
and not of the nearest Java library call. Where the JDK differs (regex flavour, JSON number
rules, float text, errno text, TLS error text, directory order, hash functions) the port carries
its own code. Hash and float-bit kernels must match native bit for bit: compiler output depends
on them (T-BOOT).

**E7. Libraries.** Plain Java 27 and the JDK only. The FFM API may call libc where POSIX
behaviour is pinned by a test and has no JDK equivalent (`setsid`, signals, peer credentials,
termios). No JNI, no third-party jars, no `sun.*` internals.
*Amended 2026-12-15 (plans/jvm-pure-java-kernels.md, P1):* plain Java and the JDK only, with no
native calls at all: no FFM, no JNI, no restricted methods (`test/scripts/check-jvm-no-ffm.sh`).
What only libc could do is a documented difference (E8); the one internal API left is
`sun.misc.Signal`, by reflection (JVM_IO_003).

**E8. What cannot be faithful is written down.** A behaviour the JVM cannot reproduce (GC
reports, stack depth, raw fds) gets a documented JVM value and an invariant row; a test that
pins the native value gets `-- SKIP-JVM:` only with the master's approval.

**E9. `NativeDriver` on the JVM is a subprocess.** The JVM-hosted compiler lowers by running
`eco-jvmc` (jar output) through `ProcessBuilder`; native outputs from a JVM-hosted compiler are
out of scope.

**E10. Jars are self-contained.** `eco make --output=x.jar` bundles the runtime classes;
`eco-runtime.jar` is built uncompressed so entries copy verbatim, and output stays deterministic.

**E11. The JVM profile is part of the compiler.** `Config.jvmProfile` is applied to a `.jar`
build after the user's configuration, before the settings hash; a forced key the user set
differently is a warning. `test/jvm/eco-jvm-profile.json` stays for the test corpus and must
equal the embedded profile (checked by a test).

**E12. Shared Java conventions.** Phase 1's D4 holds. New packages: `eco.kernel.elm.*` (elm
packages), `eco.kernel.eco.*` (eco kernels), `eco.kernel.platform.*` (scheduler, managers,
ports), `eco.kernel.io.*` (service-thread machinery). Each work package owns named classes and
their self-tests; shared helpers are added only by the platform owner (sub-plan 02).

## Order

```
wave 1:  01 lowering+compiler │ 02 platform │ 03 runner │ 04: bytes, json, regex, misc (sync parts)
wave 2:  04: time/http managers │ 05: eco/kernel, system core, streams, fs, process │ 07 fixtures │ 08 driver
wave 3:  05: sockets/TLS, HTTP server, WebSocket, experimental │ 06 burn-down (rolling)
wave 4:  09 bootstrap │ 06 stress tier │ 10 close-out
```

06 runs as a rolling loop from the end of wave 1: after each kernel package lands, the master
runs the affected suites once and hands failure buckets back.

## Orchestration

As phase 1, plus:
- At most six agents at once; a self-compile of the compiler needs about 10 GB, so bootstrap
  work runs with at most two other agents active.
- Java agents develop in scratch (`/tmp/jvm2/<wp>/`) and copy files into the tree only when
  they compile warning-free against the current tree, so the shared `jvm-runtime` build never
  breaks.
- Every `cmake` call is wrapped in `flock /tmp/jvm/cmake.lock`. One C++ owner at a time.
- A kernel agent proves its work three ways: self-tests, the ABI script, and the E2E suites that
  use the package (`run-jvm-e2e.js --suite <s>`), reporting counts.
- No test is edited, weakened or special-cased by name. `SKIP-JVM` needs the master's approval.
- Native behaviour does not change: every compiler edit is proven byte-identical at default
  configuration.

## Acceptance

1. `jvm-e2e` over T-E2E: all pass or approved skips, counts reported. Stress tier passes.
2. `jvm-fixtures`: every `.mlir` file accounted for; the target set passes.
3. `eco make --output=x.jar` works in the three hosts, with driver tests.
4. `jvm-bootstrap` reaches the fixed point.
5. `elm-tests` and native `full` pass (run without `ECO_HOME` set).
6. Invariants, theory page, user docs and plan front matter are current.

## Risks

| Risk | Mitigation |
|---|---|
| Volume: about 35k lines of Java | Twelve disjoint work packages; the C++ is the specification; rolling E2E feedback |
| Regex needs its own engine | Port the native engine's algorithm; elm-regex and the compiler's uses are the oracle |
| HTTP/2, WebSocket, TLS text | Hand-port protocol code; emulate pinned error text; document the rest (E8) |
| Log order differences in async code | Port manager dispatch and timer order exactly (E5); compare actual order on `CHECK-NEXT` tests |
| Determinism across hosts for T-BOOT | Bit-exact hash/float kernels, sorted directory listings, separate build dirs; smoke gate first |
| Memory during the self-build | Dedicated slot; `-Xmx` sized from the experiment (12–16 GB); `-XX:-DontCompileHugeMethods` |
