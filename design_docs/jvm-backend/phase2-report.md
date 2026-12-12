# JVM backend, phase 2: report

Phase 2 (`plans/jvm-phase2-00-master.md`) set out to make the JVM a complete Eco target. That meant every kernel
in Java, the full E2E suite, the `.mlir` fixtures, `eco make --output=x.jar` and the compiler's self-build on the
JVM. The design is in `design_docs/theory/backend/jvm-backend.md`, the user guide in `docs/jvm-backend.md`, and
the rules in the `JVM_*` rows of `design_docs/invariants.csv`. All numbers below are from 2026-12-13 on a freshly
built `eco-runtime.jar` and JDK 27.

## Results

| Target | Result |
|---|---|
| T-E2E: tier `e2e` (`run-jvm-e2e.js --tier e2e`, the 22 suites the native `test` binary registers) | 1,919 tests: **1,913 pass, 0 fail, 6 skipped** (5 approved `-- SKIP-JVM:`, 1 `-- JS-ONLY:`) |
| Tier `stress` (`stress-elm`, `-n 10 -m 50`, seed 1) | **115 / 115** |
| Kernel census of both tiers | 373 kernel declarations (205 `Elm_Kernel_*`, 168 `Eco_Kernel_*`/manager hooks), **0 unresolved** |
| T-MLIR: `.mlir` fixtures (`run-jvm-fixtures.js`) | 522 files, each with a manifest row: **235 run and pass** (198 executable, byte-identical to native `ecoc -emit=jit`; 37 verifier-negative), 287 out with a reason (190 native by construction, 97 span model) |
| T-DRIVER: `eco make --output=x.jar` | JS host: `jar-output.test.js` 9/9, `run-compiler-io-tests` 20/20. Native host: `check-eco-jar-output.sh` 6/6 on an `eco-quick`-style binary linked from Stage-1 MLIR (native and node jars byte-identical), **not yet on a full-bootstrap `eco`**. JVM host: the compiler's own `make --output=.jar` gives jar3 == jar1 (T-BOOT). Default MLIR and settings hash identical on 30 tests; `elm-tests` 22,565 + 918 |
| T-BOOT: self-build on the JVM (`jvm-bootstrap.sh`) | **fixed point: M1 == M2, jar1 == jar2 == jar3**. J1a (node) 9:14, 11.6 GiB → M1 14,570,556 B; J1b jar1 20,472,671 B; J2 (JDK 27) 5:33, 12.4 GiB; J2j (`make --output=.jar`) 5:17, 11.3 GiB. Smoke 114/114 identical (38 tests × default, profile, `.jar`). 134 compiler kernels, ABI 134/134. CMake target run: see "Close-out runs" |
| Native regression (`elm-tests`, `full` without `ECO_HOME`) | see "Close-out runs" |

Per-suite results of tier `e2e`:

| Suite | Tests | Pass | Skip |
|---|---|---|---|
| eco-divergence | 49 | 46 | 3 |
| eco-elm | 178 | 178 | 0 |
| eco-elm-bytes | 35 | 35 | 0 |
| eco-elm-conformance | 3 | 3 | 0 |
| eco-elm-core | 8 | 8 | 0 |
| eco-elm-json | 6 | 6 | 0 |
| eco-elm-regex | 2 | 2 | 0 |
| eco-kernel | 21 | 21 | 0 |
| eco-mlir | 53 | 53 | 0 |
| eco-system | 298 | 296 | 2 |
| elm | 659 | 659 | 0 |
| elm-bytes | 91 | 91 | 0 |
| elm-compile-errors | 222 | 221 | 1 |
| elm-conformance | 69 | 69 | 0 |
| elm-core | 109 | 109 | 0 |
| elm-html | 4 | 4 | 0 |
| elm-http | 28 | 28 | 0 |
| elm-json | 32 | 32 | 0 |
| elm-parser | 40 | 40 | 0 |
| elm-regex | 5 | 5 | 0 |
| elm-time | 4 | 4 | 0 |
| elm-url | 3 | 3 | 0 |
| **Total** | **1,919** | **1,913** | **6** |

Phase 1 ended with 961 + 78 tests (gates G1 and G2). Both gates are subsets of tier `e2e` and still pass.

## Close-out runs (2026-12-12/13, final tree, each run once)

| Run | Result |
|---|---|
| `elm-tests` | 22,565 passed + 918 passed, 0 failed |
| `full` with `ECO_HOME` unset | **passed** (rc 0) on the second attempt: JIT E2E 3,440/3,440, `run-js-e2e` 351/351 (16 skipped), `run-js-kernel-override-tests` 33/33, `run-compiler-io-tests` 15 passed, 5 skipped (their JVM tools are gone after `clean`), 0 failed, eco-system-core-test and elm-kernel-time-test ALL PASSED, node-addon and driver-cli all passed, MAX smoke passed. The first attempt stopped at `eco-system-examples`: `~/.eco/0.2.0` held 38 `typed-artifacts.dat` files written before 15:00 by an older compiler (files written at 15:15 by the pre-phase-2 compiler and at 16:52 by the phase-2 one both decode), which the current compiler cannot decode ("binary decode failed", MISSING PACKAGE ARTIFACTS). Not caused by a JVM change: no phase-2 edit touches the artifact format. The 38 files were renamed `*.stale-20261212` (list in `/tmp/jvm2/closeout/stale-typed-artifacts.txt`) so they were rebuilt |
| `jvm-selftest`, `jvm-classfile-test`, `jvm-lowering-test` | 42 self-tests, 0 failures; 81 passed; 15 passed |
| `jvm-e2e-compile` | 2,028 tests compiled: 1,799 ok, 229 expected compile failures (COMPILE-ERROR tests) |
| `run-jvm-e2e.js --tier e2e` | 1,913 passed, 0 failed, 6 skipped |
| `run-jvm-e2e.js --tier stress` | 115/115 |
| `run-jvm-fixtures.js` | 235/235 |
| `run-jar-output-tests` | 9/9 |
| `jvm-check-kernel-abi.sh` | G1 77/77, G2 83/83, compiler 134/134 |
| `jvm-bootstrap` (CMake target) | **fixed point verified** (rc 0, 19:31 wall): J1a 8:47, 10.7 GiB peak; J2 5:20, 12.1 GiB; J2j 5:18, 11.1 GiB; M1 == M2 (14,570,556 B), jar1 == jar2 (20,472,778 B) == the JVM-hosted `make --output=.jar` jar |

## What was built

Lines are `find … -name '*.java' | xargs wc -l` (or `.cpp`/`.h`) on the final tree. They include phase 1's code:
the runtime and the elm/core kernel of phase 1 are the smaller part.

| Area | Lines |
|---|---|
| Java kernels, `jvm/kernel/src` | **58,362** |
| Java runtime, `jvm/runtime/src` | 3,415 |
| Java self-tests and port hosts, `jvm/test` | 11,751 |
| C++ lowering and class-file writer, `runtime/src/codegen/jvm` | 7,759 (plus 1,529 in `test/jvm/classfile`) |
| Runners (`run-jvm-e2e.js`, `jvm-e2e/`, `run-jvm-fixtures.js`, `jvm-fixtures/`, `jvm_corpus.py`) | 4,888 |

The Java kernels by work package:

| WP | Package(s) | Java lines | Validated by |
|---|---|---|---|
| platform | `eco.kernel.platform` (event loop, holds, tasks, managers with `NativeHashOrder`, subscriptions, ports, `PortJson`, flags), `elm.Platform/Scheduler/Process` | 4,511 | PlatformTest, PlatformServicesTest, NativeHashOrderTest; every worker test |
| G | elm/core (`Basics`, `String`, `List`, `JsArray`, `Utils`, `Debug`, `Char`, `Bitwise`, case tables) | 2,395 | elm, elm-core, elm-conformance, eco-elm |
| A | elm/bytes | 925 | elm-bytes, eco-elm-bytes |
| B | elm/json | 2,164 | elm-json, eco-elm-json |
| C | elm/regex, a port of SRELL 4.140 | 7,273 | elm-regex, eco-elm-regex, RegexTest (native oracle corpus) |
| D | elm/time, url, parser, file, browser, debugger | 1,690 | elm-time, elm-url, elm-parser |
| E | elm/virtual-dom with the HTML writer, eco/system `Dom` | 1,231 | elm-html, eco-system Dom tests |
| F | elm/http and the libcurl-behaving client `io/httpclient` | 4,595 | elm-http, eco-system HttpStream tests |
| H | eco/kernel: Crash, GC, Hash, MVar, NativeDriver | 564 | eco-kernel |
| I | System, Terminal, FNV, ValueHash, Bitmap, SeqDictTrie, Hashed, Managers, Errno, HandleTable, Ref, Signals | 2,621 | eco-system core and hash tests |
| J | Stream, `io/stream` | 3,449 | eco-system Stream tests |
| K | FileSystem, ChildProcess, `io/fs`, `io/proc`, Posix (FFM) | 3,698 | eco-system File and Process tests |
| L | Socket, Tls, `io/net` | 6,883 | eco-system Socket, Udp and TLS tests |
| M | HttpServer, HttpStream, `io/http` (HTTP/1.1, HTTP/2, HPACK) | 5,950 | eco-system HttpServer tests |
| N | WebSocket, `io/ws` | 7,589 | eco-system WebSocket tests |
| O | eco/experimental: Dynamic, JsonAuto | 2,824 | eco-system Dynamic tests |

The rest of phase 2:

- Lowering (sub-plan 01) added a kernel binding table with three rows and the reserved-word rule, `eco.hash`,
  `eco.int.bitmap_index`, `arith.bitcast`, `arith.divsi`/`remsi`, `scf.for`, join points, indirect calls,
  non-CAF globals, fixture shapes (`main` returning `i64` or nothing, untyped `eco.dbg`) and `eco.case`
  dispatch equal to native for keys that match no tag.
- Runner (sub-plan 03) added manifest v2 with tiers, an in-process HTTP/HTTPS/proxy test server, port hosts,
  the stress tier, per-invocation run directories and reports with suite tables, failure buckets and a kernel
  census.
- Fixtures (sub-plan 07): `fixtures-manifest.tsv` and `run-jvm-fixtures.js`, see `mlir-fixtures.md`.
- Driver (sub-plan 08): the `Jar` output of `Terminal.Make`, `Config.jvmProfile` forced last with warnings, build dir `jvm`, `JVM LOWERING ERROR`, `Eco.NativeDriver.lowerToJar` on three hosts with one lookup of `eco-jvmc` and the runtime jar, `EcoJvmDriverStatic` with the C entry `eco_jvm_lower_to_jar` and a weak stub, `eco-jvmc --bundle-runtime`, a stored `eco-runtime.jar`, the manifest with `Enable-Native-Access` (JVM_DRIVER_001).
- Bootstrap (sub-plan 09): `jvm/bootstrap/CMakeLists.txt`, `test/scripts/jvm-bootstrap.sh`, `jvm-bootstrap-smoke.sh`,
  `test/jvm/bootstrap-smoke.tsv`; the fixed point holds and needed no Java change (JVM_BOOT_001).
- Invariants: JVM_BOOT_001, JVM_KERN_002..004, JVM_SCHED_002..006, JVM_PORT_001..002, JVM_REP_006..008, JVM_IO_001..011,
  JVM_TEST_002..004 and JVM_E8_001 are new. JVM_KERN_001, JVM_CGEN_001, JVM_CGEN_002, JVM_SCHED_001 and
  JVM_TEST_001 were corrected for phase 2. SPAN_021, JVM_CGEN_008 and JVM_DRIVER_001 came from their sub-plans.

## Changes outside the JVM directories

These are the files outside `jvm/`, `runtime/src/codegen/jvm/`, `test/jvm/`, `design_docs/jvm-backend/` and
`plans/jvm-*` that are newer than the end of phase 1 (`find /work -newer
plans/jvm-backend-08-burn-down-and-integration.md`, excluding build trees and caches). The list compares mtimes,
so a file changed in phase 2 and touched again later is listed once, and a file a phase-2 agent changed before
phase 1's last plan edit would be missed. That is unlikely: the phase-2 work started after it.

**Compiler (Elm).** Default output is unchanged for each, proven byte-identical (SPAN_021, JVM_DRIVER_001):
- `compiler/src/Compiler/Config.elm`: the `bytesFusion.decode` switch (SPAN_021), `jvmProfile` and `forJvm`.
- `compiler/src/Compiler/GenerateMlir/Expr.elm`: the decode-fusion gate (`tryInlinedDecodeFusion`,
  `resolveDecoderNode`).
- `compiler/src/Terminal/Make.elm`: the `Jar` output and `handleJarOutput`.
- `compiler/src/Builder/Eco/Config.elm`: `loadForJar` (the profile forced after every source, warnings).
- `compiler/src/Builder/Reporting.elm`, `compiler/src/Builder/Reporting/Exit.elm`: the jar success report and
  `GenerateJvmDriverError` ("JVM LOWERING ERROR").
- `compiler/src/Compiler/IR/Kernel/Visibility.elm`, `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm`:
  rows for `Eco.NativeDriver.lowerToJar`. The kernel-licence files `kernel-license-files.csv` and
  `kernel-license-audit.csv` in the same directory were regenerated by their script, and
  `design_docs/elm_kernel_functions.csv` gained the row.
- `compiler/tests/Compiler/ConfigJvmProfileTest.elm` (new: the embedded profile equals
  `test/jvm/eco-jvm-profile.json`), `compiler/tests/Terminal/MakeTest.elm` (jar cases).

**eco/kernel (native and JavaScript).**
- `eco-kernel-cpp/src/Eco/NativeDriver.elm`, `eco-kernel-cpp/src/Eco/Kernel/NativeDriver.js`: `lowerToJar`, and its
  JavaScript twin that runs `eco-jvmc`.
- `eco-kernel-cpp/src/eco-kernel/NativeDriver.cpp`, `NativeDriver.hpp`, `NativeDriverExports.cpp`,
  `KernelExports.h`: the C++ kernel calling `eco_jvm_lower_to_jar`.
- `runtime/src/codegen/EcoNativeAPI.h`, `runtime/src/codegen/eco_native_stub.cpp`: the C entry and its weak stub.

**Build.**
- `CMakeLists.txt`: the `ECO_FULL_JVM` option (default OFF) that adds `run-jar-output-tests` and `jvm-e2e-full`
  to `full`.
- `compiler/CMakeLists.txt`: `run-jar-output-tests`, `run-eco-jar-output-tests`, `run-eco-quick-jar-output-tests`,
  the jar cases of `run-compiler-io-tests`, the whole-archive link of `EcoJvmDriverStatic` into `eco`/`eco-quick`.
- `test/CMakeLists.txt`: `jvm-e2e-full`, `jvm-e2e-stress`, `jvm-e2e-compile`, `jvm-fixtures`.
- `jvm/bootstrap/CMakeLists.txt` (under `jvm/`, listed for completeness): the bootstrap targets.

**Tests and test tooling.**
- `test/CheckPatterns.hpp`: a comment documenting `-- SKIP-JVM:` (no code change).
- `test/scripts/run-js-e2e.js`, `test/scripts/run-elm-e2e.js`: comments saying they ignore `-- SKIP-JVM:`.
- Five test sources with one `-- SKIP-JVM:` line each and no other change: `test/eco-divergence/src/PortBytesLentTest.elm`,
  `PortDirectBuildNamedTest.elm`, `PortDirectBuildNoCfiTest.elm`, `test/eco-system/src/HashIdentityTest.elm`,
  `HashIdentityGenericTest.elm`.
- `test/scripts/jar-output.test.js` (new), `test/scripts/check-eco-jar-output.sh` (new): the driver tests.
- `test/scripts/jvm-bootstrap.sh`, `test/scripts/jvm-bootstrap-smoke.sh` (new): the bootstrap.
- `test/scripts/run-jvm-e2e.js`, `test/scripts/jvm-e2e/*`, `test/scripts/jvm-compile-corpus.sh`,
  `test/scripts/jvm-check-kernel-abi.sh`, `test/scripts/run-jvm-fixtures.js`, `test/scripts/jvm-fixtures/*`:
  the JVM runners.

**Documents.** `design_docs/invariants.csv`, `design_docs/theory/backend/jvm-backend.md`, `THEORY.md`,
`design_docs/theory/{kernels/kernels.md, kernels/elm-kernel.md, kernels/system-libraries.md,
verification/program-tests.md, verification/codegen-tests.md, verification/verification.md, workflow/bootstrap.md}`,
`docs/jvm-backend.md`, `docs/build-targets.md`, `docs/testing.md`, `docs/options.md`, `docs/bootstrap.md`.

No native kernel or runtime behaviour changed.

## Skipped tests

| Test | Reason (`-- SKIP-JVM:` line) |
|---|---|
| eco-divergence/PortBytesLentTest | tests host-lent buffers and their release after collection (HEAP_097); the JVM heap has no lending or deterministic release |
| eco-divergence/PortDirectBuildNamedTest | the stale-read refusal needs a moving collector forced inside a direct build (ECO_VALUE_STALE); JVM values do not move |
| eco-divergence/PortDirectBuildNoCfiTest | tests the native stack walk past a frame without unwind information (HEAP_096) |
| eco-system/HashIdentityTest | the values line pins hashes of the native default representation (tagged unions, nullable Maybe), which the JVM profile turns off |
| eco-system/HashIdentityGenericTest | the same |
| elm-compile-errors/PortProblemCharPayloadTest | not a JVM skip: `-- JS-ONLY:` (native ports carry Char), skipped by every native runner too |

## Documented differences from native

The complete table, grouped by package with file references, is "Documented differences from native" in
`design_docs/theory/backend/jvm-backend.md` (JVM_E8_001). In short:

- **Runtime and lowering:** stack overflow and internal-error exits; `JsArray.unsafeGet` out of range; NaN
  equality inside containers; last-bit differences in transcendental functions; `String.toFloat` edge cases;
  closure identity of identical lambdas; the comparator call sequence of the sort kernels; process ids; timers
  delivered one pass earlier; `arith.divsi` by zero, `fptosi` and shifts in hand-written MLIR.
- **Platform:** manager order modelled for libstdc++ only (not the libc++ `release` preset); unsupported flag
  types; PortJson's refused kinds; an integral Float in a `Json.Value` port payload reads back as an Int; the three
  port behaviours and the default-representation hashes behind the five skips.
- **elm/*:** Bytes encoding over 2 GiB; `Regex.infinity`; the SRELL `reorder_piece` hang avoided; the x86-64
  search at the end; the start order of `Time.every` intervals with the same delay; no `posixrules`.
- **eco/*:** GC report values; empty crash backtraces; `argv` and `applicationPath`; glibc errno texts always;
  the `ProcessBuilder` fallback (no new session, signal death as 128+n); signal chaining; `stty` fallback;
  `fstat`/`fchmod`/`fchown`/`futimes` on the opened path; estimated `st_blocks`; reads over 2 GiB; poll-mode
  watching; Unix peer pid; no `IPV6_V6ONLY`; Unix listener mode set after `listen`; every lookup error
  `ENOTFOUND`; emulated multicast default interface; TLS local error mapping; HTTP client without h2, br, zstd,
  connection reuse or SOCKS/HTTPS proxies; HPACK encoder bytes; WebSocket deflate with a reduced window; the
  WebSocket h2 client's error texts.
- **Not yet commented in the code** (listed in the table as unconfirmed): DNS resolution not bounded by the HTTP
  client's timeouts; compressed stream bytes from the JDK's zlib; the HTTP server's header count exactly at its
  limit; TLS 1.3 session tickets; an untyped `eco.dbg` of an `i1`.

## Known gaps

- **PortJson payload kinds.** `PortJson.fromJson` refuses Dict, Set, Array and Dynamic ("a value of a type the
  JVM cannot yet build from JSON" / "a value of a type JSON cannot describe"), and `toJson` writes `null` for
  Bytes and Dynamic. Flags of type Array, `Json.Value`, Bytes and Dynamic are refused. No test in the target
  needs them. Values a Java host sends directly are not affected.
- **Span fixtures.** The 97 fixtures that need `!eco.span.cursor` stay out. Running them would need a JVM model of
  span cursors (a byte array and an offset, with the `eco.span.*` ops lowered over it). The JVM profile turns
  the compiler's span output off, so no Elm program needs it.
- **Suites outside the target.** `elm-bugs` (126) and `elm-bug-fixes` (9) are tier `out`, because no native
  runner runs them either, and so are the `conformance` scripts. Their pass state on the JVM was not measured.
- **A pre-existing compiler crash.** `Browser.Events.onVisibilityChange` in a worker's subscriptions crashes the
  compiler with `Expr.getRecordFields: MONO_001 record expression whose type is not an MRecord`. This happens
  under the default configuration too, so it is not a JVM bug. The reproduction is in `repro/` (`Ev3-minimal.elm`
  with its `elm.json`). Not fixed.
- **A cached compile failure in the runner.** `run-jvm-e2e.js` caches each test's compile outcome in
  `build/test-jvm/corpus/jvm/<suite>/<Test>.status` (`ok`, `compile-fail` or `verify-fail`) beside the `.mlir`.
  It also stores a compile key in `build/test-jvm/jars/<suite>/<Test>.compile-key`: the sha256 of
  `eco-jvm-profile.json` and the newest mtime of `guida.js` and `compiler/bin/index.js`, with the output's mtime.
  `staleness()` recompiles only when the `.status` is missing, the output is older than the test source, the
  suite's `elm.json`, its helper modules or its local packages' sources, or the key differs. A `compile-fail`
  counts as an output, and its `.status` mtime stands in for the missing `.mlir`. So a compile that failed for a
  cause outside those inputs stays failed on every later run. Examples of such a cause are a package missing from
  the private `ECO_HOME`, a shadow-tree or setup problem, a transient lock or out-of-memory, or an installed
  package changed under `ECO_HOME`. A `.status` that `jvm-compile-corpus.sh` wrote is also adopted without a key
  when it is newer than the profile and the compiler. During phase 2 one such status outlived its cause. Three
  fixes would close the gap: never treat `compile-fail` as fresh (recompile failures on every run, which is cheap
  because failures are few), or add the private `ECO_HOME` package state and the setup inputs to the key, or add
  a `--recompile-failed` option. The runner was not changed. Today the workaround is to delete the test's
  `.status` file.
- **Code comment.** `NativeHashOrder.java` names its test as `jvm/test/kernel/NativeHashOrderTest.java`; the test
  is `jvm/test/eco/kernel/platform/NativeHashOrderTest.java`.
- **Undocumented differences.** The five "not yet commented" items above need a comment at their code.
- **Driver on a full-bootstrap `eco`.** Host 2 was verified on an `eco-quick`-style binary linked from Stage-1
  MLIR, not on the `eco` of the full bootstrap (`run-eco-jar-output-tests`).
- **Packaging.** No install or CPack rule puts `eco-runtime.jar` at `lib/eco-runtime/jvm/eco-runtime.jar` in a
  bundle, so an installed `eco` finds it only through `ECO_JVM_RUNTIME_JAR` or `ECO_RUNTIME_DIR`.
- **No `--via-eco` runner mode.** The E2E runner lowers with `eco-jvmc`, not through `eco make --output=x.jar`.
- **libc++ dispatch order.** Manager order is modelled for libstdc++ (the `build` preset) only.
- **Not in `full` by default.** `-DECO_FULL_JVM=ON` adds `run-jar-output-tests` and `jvm-e2e-full` to `full`;
  it is OFF, and CI runs no JVM gate.
