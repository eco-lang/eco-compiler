# RB: what stands between the JVM runner and the FULL E2E suite (harness and test side)

Research for the JVM backend's next phase ("the full E2E suite passes on the JVM; every Elm and eco
kernel is ported to Java"). Scope: the harness and the tests, not the kernels (another agent
inventories those). Read-only on /work except this directory and `build/test-jvm/` (four single-test
compiles, see §9). Line numbers are for the tree as of 2026-12-12.

Companion files (this directory):

| File | What |
|---|---|
| `RB-tests.tsv` | one row per manifest test (2,170): suite, test, current gate, native registration, recommended treatment, packages (transitive imports through the suite's helper modules), kernel modules (from R2's MLIR scan), directives, harness features, Elm ports, native-value hints, helpers, notes, current `out` reason |
| `RB-suites.tsv` | per suite: registration, tests, G1/G2/out, COMPILE-ERROR count, treatments, `out` reasons |
| `RB-suite-features.tsv` | suite × harness feature counts (the summary table of §3) |
| `RB-kernel-modules-by-suite.tsv` | per suite, number of currently-`out` runnable tests that use each kernel module |

Scripts that produced them: `/tmp/jvm2/rb/scan.py` (per-test scan) and `/tmp/jvm2/rb/finalize.py`
(treatments, summaries). Feature detection is by the transitive import closure over a suite's own
helper modules plus source regexes, so it over-approximates for suites whose helpers import a lot
(eco-system: a test that imports `SocketTestHelp` is counted as `tls` because the helper imports
`Socket.Tls`). Kernel modules come from `design_docs/jvm-backend/research/R2-test-classification.tsv`
(column `kernel_modules`, MLIR-derived); 25 tests have none there (COMPILE-ERROR or compile failure).

---

## 0. Summary

- **Recommended target: the 22 suites the native `test` binary registers, 1,919 tests** (1,689
  that run a program + 230 COMPILE-ERROR tests), **plus `stress-elm` (115) as a separate stress tier**
  run with small flags. Excluded: `elm-bugs` (126) and `elm-bug-fixes` (9), which no native runner
  runs; `conformance` (the Autobahn/h2spec scripts and their one client program).
- Today 1,039 of the 1,919 pass (G1 961 + G2 78). Between them and the target: **650 runnable
  tests** (eco-system 293, elm-bytes 91, elm-parser 40, elm-json 32, elm-conformance 34, elm-http 28,
  eco-divergence 23, eco-kernel 21, eco-elm-bytes 20, elm 20, eco-mlir 16, eco-elm 8, eco-elm-json 6,
  elm-regex 5, elm-html 4, elm-time 4, elm-url 3, eco-elm-regex 2) and the **230 COMPILE-ERROR
  tests**, which the runner already supports and only needs to be allowed to select.
- **Inherently native-only: 4 tests** (3 port-host tests that pin native heap/unwind behaviour, 1
  native-reactor test hook), +1 conditional (a libcurl-pinned header test) and +1 that is already
  skipped natively (`JS-ONLY`). Recommended `-- SKIP-JVM:` candidates: those 4 (needs the master's
  agreement). Another ~60 tests need **emulation** (port hosts, Eco.GC reports, POSIX TZ, runtime
  warning texts, curl-like header parsing) or **faithful ports** of native-defined values (hash
  numbers, Node-style error texts, signals, SO_PEERCRED).
- **Runner work** (§7): per-suite selection instead of G1/G2, shadow trees for every suite (today's
  `setup` only makes the candidate suites' — verified: `elm-json` fails with `cd: No such file`),
  always set `ECO_TEST_PORT` (today only when `${ECO_TEST_PORT}` is in the source — 93 tests read
  it through helpers and would get none), the HTTP/HTTPS/proxy test server (reuse the Node twin
  in-process), Elm port hosts inside the JVM, stress flags, and optional log/raw output separation.
- **No test's runtime output depends on the JVM profile** beyond the ListMapTemplate group already
  settled by `list.chunks` on (§8); 6 `-- ENV: ECO_*` native knobs become no-ops.
- Time: G1 is ≈1 min warm with 6 JVMs at once; the full target is estimated at 4–8 min warm
  (eco-system's waits dominate) and 10–20 min cold (≈880 new Elm compiles at 1.7–3.7 s each). No
  in-process batching needed; eco-system needs process isolation anyway.

---

## 1. Definition options for "the full suite"

### 1.1 What the native side registers

- `test/CMakeLists.txt:15-39` `ELM_TEST_PACKAGES` lists 23 packages (the 22 below + `stress-elm`);
  each gets a shadow `build/test/<pkg>/` (`:41-59`) and an AOT shadow (`:86-99`).
- The `test` binary registers 22 E2E suites (`test/main.cpp:124-145` includes, `:1526-1559` builds,
  `:1619-1640` adds). Each is `ElmE2EBase::buildTestSuite(name, title, dir, extraFlags, flags,
  checkProcessOutput)` (`test/*/<Name>Test.hpp`). A test is a `src/*.elm` with a line starting
  `main` + space/tab/`:`/`=`, or with a `-- COMPILE-ERROR:` line (`ElmE2ETestBase.hpp:1692-1731`).
- `stress-elm` is registered only in the separate `stress-test` binary (`test/CMakeLists.txt:378-411`,
  `test/stress-elm/main.cpp`, `StressElmTest.hpp`), run by the `stress` target
  (`CMakeLists.txt:1760-1765`) and by Linux CI (`.github/workflows/linux-aot.yml:166,208`).
- `elm-bugs` and `elm-bug-fixes` are in neither list and are referenced by no runner (only
  `plans/native-port-values.md:1287,1295` mentions elm-bugs; R2-e2e.md:446-455).
- `conformance` (`test/conformance/`): `autobahn.sh`, `h2spec.sh`, `h2spec-baseline.txt` and one Elm
  program, `WsAutobahnClient` (no output checks); local only, never CI (program-tests.md "Conformance").
- Other test dirs with `.elm` but outside the corpus: `test/embed/` (Node addon / C++ embedding,
  `run-node-addon-tests`, Linux, glibc `.node`), `test/compiler-io/` (1 file, compiler I/O); not E2E
  programs, native-only by nature, not in any manifest.

### 1.2 Per suite (from `RB-suites.tsv`; manifest `test/jvm/manifest.tsv`)

| Suite | Native | Tests | G1 | G2 | out | of which COMPILE-ERROR | Main `out` reasons (R2 package class) |
|---|---|---:|---:|---:|---:|---:|---|
| elm | test | 659 | 633 | 6 | 20 | 0 | 17 worker with ports; 3 json |
| elm-core | test | 109 | 104 | 5 | 0 | 0 | — |
| elm-bytes | test | 91 | 0 | 0 | 91 | 0 | 91 bytes |
| elm-json | test | 32 | 0 | 0 | 32 | 0 | 32 json |
| elm-parser | test | 40 | 0 | 0 | 40 | 0 | 40 parser |
| elm-regex | test | 5 | 0 | 0 | 5 | 0 | 5 regex |
| elm-time | test | 4 | 0 | 0 | 4 | 0 | 4 time |
| elm-url | test | 3 | 0 | 0 | 3 | 0 | 3 url |
| elm-html | test | 4 | 0 | 0 | 4 | 0 | html+virtual-dom (+json) |
| elm-http | test | 28 | 0 | 0 | 28 | 0 | 23 eco/system+http (TestServerConfig needs `System`), 5 http |
| elm-conformance | test | 69 | 0 | 35 | 34 | 0 | 13 json, 6 bytes, 4 parser, 4 regex, 3 url, 2 time, 1 bytes+json+regex, 1 worker with ports |
| elm-compile-errors | test | 222 | 0 | 0 | 222 | 222 | COMPILE-ERROR (nothing runs) |
| eco-divergence | test | 49 | 14 | 7 | 28 | 5 | 11 bytes, 5 COMPILE-ERROR, 3 json, 2 time, 2 ports, html, parser, regex |
| eco-mlir | test | 53 | 22 | 15 | 16 | 0 | 14 bytes, 2 json |
| eco-elm | test | 178 | 165 | 5 | 8 | 0 | 5 worker with ports, 2 json, 1 bytes |
| eco-elm-bytes | test | 35 | 15 | 0 | 20 | 0 | 20 bytes |
| eco-elm-core | test | 8 | 8 | 0 | 0 | 0 | — |
| eco-elm-json | test | 6 | 0 | 0 | 6 | 0 | 6 json |
| eco-elm-regex | test | 2 | 0 | 0 | 2 | 0 | 2 regex |
| eco-elm-conformance | test | 3 | 0 | 3 | 0 | 0 | — |
| eco-kernel | test | 21 | 0 | 0 | 21 | 0 | eco/kernel (+bytes, +eco/system) |
| eco-system | test | 298 | 0 | 2 | 296 | 3 | eco/system (+time, bytes, url, http, json, html, virtual-dom, eco/experimental, folkertdev/elm-flate); 3 COMPILE-ERROR |
| **registered total** | | **1,919** | 961 | 78 | 880 | 230 | |
| stress-elm | stress-test | 115 | 0 | 0 | 115 | 0 | time (48), bytes+time (20), json+time (14), eco/kernel (15), eco/system (13), 5 core-only (manifest: "not registered in `test`") |
| elm-bugs | none | 126 | 0 | 0 | 126 | 55 | 25 unregistered core-only, 12 compile-fail under the profile (compiler crashes/type errors), parser 11, browser 5, regex 4, ports 4, ... |
| elm-bug-fixes | none | 9 | 0 | 0 | 9 | 7 | unregistered |
| conformance | script | 1 | 0 | 0 | 1 | 0 | eco/system; driven by autobahn.sh |
| **manifest** | | **2,170** | 961 | 78 | 1,131 | 292 | |

(The manifest's helper modules are not rows: eco-system has 320 `src/*.elm`, 298 tests; stress-elm
118/115; eco-kernel 22/21; elm 660/659.)

### 1.3 Recommendation

**Target = the 1,919 tests of the 22 registered suites** (the native `check`/`full` gate,
program-tests.md "The runners"), as three manifest tiers:

1. **Program tests (1,689)**: everything that runs a program, including eco-system, elm-http and
   eco-kernel, ports, flags and process-output tests.
2. **COMPILE-ERROR tests (230)**: elm-compile-errors 222, eco-divergence 5, eco-system 3. They
   exercise the front end only. Natively they are "Phase 0" of each suite: compile with
   `--output=<buildDir>.compile-error.mlir` and the suite's `--local-package` flags, pass iff the
   compile fails and the CHECK lines match the compiler output, nothing cached
   (`ElmE2ETestBase.hpp:578-610`, `:1830-1856`). There is nothing backend-specific; the only
   JVM-relevant difference is that the JVM runner compiles them under the JVM profile, which makes
   them a cheap check that the profile does not change diagnostics (3 eco-divergence ones are
   `-- MONOMORPHIZATION ERROR` reports from the middle end). The JVM runner already implements them
   (`run-jvm-e2e.js:441-451`: status `compile-fail` + CHECKs on the compile log). Include them: they
   cost one Elm compile each (≈2 s, cached afterwards), no kernel work. One of them,
   `elm-compile-errors/PortProblemCharPayloadTest`, is `-- JS-ONLY:` and is skipped natively and by
   the JVM runner alike. One small gap: native fails a COMPILE-ERROR test with no CHECK lines
   (`ElmE2ETestBase.hpp:589-591`); the JVM runner would pass it (no test has that shape today).
3. **Stress tier (115)**: separate gate, like the native `stress-test` binary (§5).

**Exclude** `elm-bugs` and `elm-bug-fixes` (135): no native runner runs them, so there is no native
pass to match; 12 elm-bugs programs do not even compile under the profile (compiler crashes such as
`Map.!: given key is not an element in the map` and rank errors, manifest `out` reasons), they need
elm/browser, elm/file, elm/svg, elm/random and pinned old versions (html 1.0.1, json 1.1.4,
R2-e2e.md:446). They are upstream-issue reproductions, a bug tracker, not a gate. Keep them listed
in the manifest as `out` with reason "suite registered in no native runner". **Exclude**
`conformance` (local, download-driven, tens of minutes, no CHECKs). A JVM conformance run (Autobahn
client and echo server on the JVM) is a later, separate exercise.

---

## 2. What each currently-out bucket needs

### 2.1 Kernel packages (a)

Counts of currently-`out` runnable tests (COMPILE-ERROR excluded) per kernel module are in
`RB-kernel-modules-by-suite.tsv` (39 modules). Over all out tests (incl. stress/elm-bugs):
Elm.Json 581, Elm.Platform 531, Elm.List 513, Elm.Scheduler 463, Elm.String 431, Eco.System 319,
Elm.VirtualDom 294, Elm.Bytes 293, Eco.Stream 242, Elm.Time 120, Elm.Process 111, Eco.Socket 98,
Elm.JsArray 75, Elm.Parser 52, Eco.HttpServer 45, Elm.Http 41, Eco.FileSystem 40, Eco.WebSocket 38,
Elm.Debug 35, Eco.JsArray2 32, Eco.MVar 26, Eco.ChildProcess 26, Elm.Utils 25, Eco.HttpStream 21,
Elm.Regex 17, Eco.FNV 16, Eco.Tls 13, Eco.Dynamic 8, Elm.Url 7, Eco.Dom 6, Eco.Crash 5,
Elm.Browser 5 (elm-bugs only), Elm.Char 4, Eco.GC 3, Eco.SeqDictTrie 3, Eco.JsonAuto 2,
Eco.Terminal 2, Eco.Hash 1, Eco.NativeDriver 1. (Elm.Json's count is inflated by "json-implicit":
R2 counted the flags/port codecs; under the current profile workers no longer call Json kernels,
profile.md §5.)

By suite, the package that gates each bucket (R2 class, `RB-suites.tsv`): elm-bytes/eco-elm-bytes/
eco-mlir → elm/bytes; elm-json/eco-elm-json → elm/json; elm-parser → elm/parser (+ its span
intrinsics are off under the profile, so `Parser.*` become kernel calls); elm-regex/eco-elm-regex →
elm/regex; elm-time → elm/time; elm-url → elm/url; elm-html → elm/html + virtual-dom (+json);
elm-http → elm/http **and eco/system** (`TestServerConfig` reads `System.environmentVariables`);
eco-kernel → eco/kernel (MVar, Crash, GC, Hash, NativeDriver, IO.Error) + bytes; eco-system →
eco/system (System, Stream, FileSystem, Path, ChildProcess, Terminal, Socket.*, WebSocket,
Http.Server, Http.Stream, Html.Dom, SeqDict/SeqSet, FlatArray, Kv, Hash/HashedDict/HashedSet,
Interned) + eco/experimental (Dynamic, Json.Auto) + elm/http, elm/virtual-dom, folkertdev/elm-flate
(pure Elm). Note that `eco-jvmc` today rejects every non-`Elm_Kernel_*` kernel (docs/jvm-backend.md
"What it runs"); a compiled eco-system program calls `Eco_Kernel_Stream_*`, `Eco_Kernel_System_*`
(checked on `StdinEchoTest`, §9).

### 2.2 Harness features (b)

Counts are per test, from `RB-suite-features.tsv` (row ALL; registered suites unless stated).

**Process-output mode (304 tests: eco-system 295, eco-divergence 3, eco-kernel 2, stress 2, elm-bugs 2).**
Native: a suite with `checkProcessOutput=true` (only eco-system, `EcoSystemTest.hpp:28-38`) or any
test with `-- EXIT:` (`ElmE2ETestBase.hpp:1490-1502`) runs in process mode. The child does not
match; it records the *runtime log* (what `eco_set_output_stream` captures on the eco thread: the
`Debug.log` lines, `RuntimeExports.cpp:203`, `DebugExports.cpp:3-5`) in the shared block, also from
an `atexit` hook when the program calls `exit` (`ElmE2ETestBase.hpp:1108-1160`, `:1207-1210`). The
parent then matches CHECK/CHECK-NOT against **`shared->output + pipeOutput`** — the whole runtime
log first, then the child's raw stdout+stderr (one file, in write order) — and compares the exit
status with `-- EXIT:` (default 0) (`verifyProcessOutcome`, `:1227-1270`). "Program did not finish"
if the program neither returned nor called exit. In output mode (all other suites) the child
matches only the runtime log; raw stdout/stderr and the program's exit status are not checked
(`runElmTestFromMlir`, `:1033-1104`).
JVM runner today: every test is effectively process mode with one fd for stdout+stderr in write
order (`run-jvm-e2e.js:207-222`, `:514-517`), `Debug.log` on stderr (docs/jvm-backend.md). The only
observable difference is ordering across the two sources: natively a `CHECK-NEXT`/`CHECK-SAME`
chain can never span from a log line into a raw-output line that was written earlier, and a raw
write between two log lines does not break their adjacency. Scan: 9 eco-system tests use
`CHECK-NEXT`/`-SAME`; none mixes `Debug.log` with raw writes (DomGolden/Differential/Deep/Layout,
SystemEnvironmentStdioShared, WebSocketSubscription write raw only; OnEmptyEventLoopTwoSubsTest logs
only). So the single fd is adequate; if a future test mixes them, emulate the native order by
sending `Debug.log` to its own file (`-Deco.log.file=`) and concatenating log + raw. Also make sure
the Java kernel does not buffer stdout and stderr differently (a `BufferedOutputStream` on one
only would reorder).

**STDIN (4 tests, eco-system):** `StdinEchoTest`, `HarnessStdinTest`, `StreamPipeStdioTest`,
`StreamReadLineTest`; e.g.
`-- STDIN: abc\n` / `-- STDIN: def\n` (`StdinEchoTest.elm:8-9`), `-- STDIN: héllo\n`
(`StreamPipeStdioTest.elm:10`), `-- STDIN: one\ttwo\\` (`HarnessStdinTest.elm:8`). Natively a
pre-filled pipe, closed (`ChildStdin.hpp:1-14`), `/dev/null` otherwise; the JVM runner already does
this (`run-jvm-e2e.js:207-253`). `STDIN-DELAY-MS` is used by no test; note the JVM runner delays
from spawn, the native one from program start (`ElmE2ETestBase.hpp:1305-1340`), so a JVM delay
should add the JVM start-up if it is ever used.

**ENV/UNSETENV (29 + 1):** all already applied by the JVM runner. What they set:
`TZ` (3: `CET-1CEST,M3.5.0,M10.5.0/3`, `:/usr/share/zoneinfo/Europe/Paris`, `UTC0` — the Java Time
kernel must honour POSIX TZ strings, which `java.util.TimeZone` does not parse);
`https_proxy`/`HTTPS_PROXY=${ECO_TEST_PROXY_URL}` + `-- UNSETENV: no_proxy NO_PROXY http_proxy
HTTP_PROXY all_proxy ALL_PROXY` (`HttpStreamProxyTest.elm:24-26`); native-only knobs that become
no-ops on the JVM: `ECO_SEQDICT_VALIDATE=1` (14 SeqDict tests), `ECO_TEST_DIRECT_COLLECT=1|2|3` (4
port tests), `ECO_HASH_INLINE=0` (2), `ECO_INLINE_DEREF_EXT=0` (`elm/TaggedUnionDerefExtTest`, G1,
passes); test hooks the Java kernel must implement or the test fails: `ECO_IOR_FAIL_INIT_FOR_TEST=1`
(`UdpBindNoReactorTest`), `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST=2000` (`WebSocketCloseTimeoutTest`);
irrelevant: `NODE_OPTIONS=--max-old-space-size=256` (3 elm-bugs).

**FLAGS (3):** `elm/FlagsRecordTest` (G2), `eco-divergence/FlagsNativeTypesTest` (G2),
`eco-elm/WorkerIntModelTest` (out: ports). Already supported (`-Deco.flags.file`,
`run-jvm-e2e.js:503-511`). Stress flags: §5.

**Elm ports (59 tests declare ports; 35 registered tests need a host).** Native hosting is not
TestPort.hpp (that is the free TCP port, below) but `installPortEchoBounce()`
(`ElmE2ETestBase.hpp:996-1010`), installed in every child, output and process mode
(`:1082`, `:1205`):
- **echo** (`portEchoBounce`, `:784-807`): every `echoOut` value is sent into `echoIn` (a send
  queues; the scheduler drains on the eco thread). Same payload type → the value as is; different
  types → through the JSON a JS host would see (`test/support/EcoJsonDriver.hpp`), and a value
  `echoIn` refuses ends the program with the message on stderr and exit status 1. Subscribing to a
  port a program never declares is harmless (placeholder registry entry). Users: 30 registered
  tests (elm 17, eco-divergence 7, eco-elm 5, eco-system 1 `PortDynamicEchoTest`) + 4 elm-bugs
  (`CoreIssue1043PortErrorObjectObjectTest` is the different-types case, `EcoJsonDriver.hpp:5`).
- **direct-builder hosts** (`test/support/DirectHarness.hpp:1-20`): `directOut→directIn`
  (`PortDirectBuildTest`), `sealNamed`/`sealNamedStale→sealedNamed*` (`PortDirectBuildNamedTest`),
  `lendOut→lendIn/lendCount/lendText` (`PortBytesLentTest`); `directNoCfiOut→directNoCfiIn` through a
  thunk without unwind info (`test/support/NoCfiThunk.cpp:36-38`, `PortDirectBuildNoCfiTest`).
- **emit harness** (`emit_harness`, `ElmE2ETestBase.hpp:860-994`): `emitOut→emitIn+emitVerdict`,
  verdict from the runtime's emit-path counters (`PortBytesEmitTest`).
- outgoing-only ports with no host (`out3`, `charOut`, `out`, `inp` in G1 `Cov*`/`PortEncoding*`
  `Html.text` programs that never subscribe): need nothing.
The AOT runner hosts the same through `aot_port_host.cpp` (`:1-25`): the program is a shared
library run through the embedding API, echo + direct hosts + an emit harness that "cannot see the
runtime's emit counters, so its verdict is always 1, and ops 7 and 8 … are served as op 0".
The JS runners: a launcher that does `app.ports.echoOut.subscribe((v) => app.ports.echoIn.send(v))`
when both exist (`run-js-e2e.js:410-420`; `run-elm-e2e.js:30-36`).
**JVM need:** the ports live inside the JVM, so the host must be Java: a test-only class (e.g.
`jvm/test-host/` jar on the classpath, selected with `-Deco.test.host=...` or always installed like
native) that subscribes `echoOut` and sends to `echoIn` with the JSON fallback, plus Java versions of
`directOut` and the emit harness (AOT semantics). This needs a Java port API (subscribe/send by
name, value inspection, JSON conversion) — kernel/runtime-side work the other inventory should
include.

**HTTP/HTTPS test server (49 tests: eco-system 26, elm-http 23).** Native: one in-process server
per test binary (`TestHttpServer.hpp`), three ports — HTTP, TLS (throwaway self-signed CA:TRUE cert,
CN/SAN 127.0.0.1, `:516,636`), CONNECT-only proxy (`:30-44`) — published through the environment by
`TestServerConfig::prepare()` (`TestServerConfig.hpp:85-97`): `ECO_TEST_HTTP_URL`,
`ECO_TEST_HTTPS_URL`, `CURL_CA_BUNDLE` = system roots + the test CA (so package downloads by the
compiler still work, `:23-30`), and `ECO_TEST_PROXY_URL` (`TestHttpServer.hpp:554`). Routes:
`/anything`, `/status/<n>`, `/echo-headers[?dup=1]`, `/bytes/<n>`, `/slow[?ms=]`,
`/drip[-chunked]`, `/truncate`, `/redirect`, `/redirect-empty-location`, `/redirect-vt-location`,
`/redirect-spaced-location`, `/proxy-connects`, `/package.zip`, `/package-short.zip`,
`/status-zip/<n>` (`TestHttpServer.hpp:12-44`). Programs read the URLs through the checked-in
`TestServerConfig` module (`test/eco-system/src/TestServerConfig.elm`, `test/elm-http/src/…`), which
falls back to `http://127.0.0.1:9/<NAME>-unset`. Only 2 tests use the HTTPS URL directly
(`elm-http/HttpsGetTest`, `eco-system/HttpStreamProxyTest` via the proxy); the other TLS tests use
their own fixtures (`TlsFixtures`).
The Node twin `test/scripts/js-e2e-http-server.js` (`:1-31`) serves the same routes byte for byte
except the three zip routes — **which no test uses** (scan: 0 references) — and has the same three
ports; without `openssl` there is no TLS port and the JS runner skips tests that mention
`httpsBaseUrl|ECO_TEST_PROXY_URL` (`run-js-e2e.js:545-546`). **The JVM runner is Node, so it can
`require('./js-e2e-http-server').startTestHttpServer(0)` in-process exactly as run-js-e2e.js does
(`:725-746`, `startTestHttpServer(0)` at `:727`) and pass `ECO_TEST_HTTP_URL`, `ECO_TEST_HTTPS_URL`, `ECO_TEST_PROXY_URL` and
`CURL_CA_BUNDLE` (`:513-518`) in each program's environment.** Two JVM caveats: (1) the JVM honours
neither `CURL_CA_BUNDLE` nor `https_proxy`; the Java Http.Stream/elm-http kernels must read both, as
the native (curl) and JS kernels do (`TestServerConfig.hpp:23-26`) — otherwise HTTPS needs
`-Djavax.net.ssl.trustStore` with a PKCS#12 conversion of the PEM; (2) set `CURL_CA_BUNDLE` only in
the program's environment, never the compile's (the twin's bundle is the bare test CA; a compile
that downloads packages would fail, the trap `TestServerConfig.hpp:23-30` describes).

**Free TCP port (`ECO_TEST_PORT`, 93 tests: eco-system 91, stress 2).** Native gives every child a
port from the block 20000–29999, walked from `pid % 10000`, checked bindable
(`TestPort.hpp:57-68`; `ElmE2ETestBase.hpp:1600-1606`); the Node twin `test/scripts/test-port.js`
does the same and the JS runner always sets it (`run-js-e2e.js:610-614`). Programs read it from
the environment in helpers (`SocketTestHelp.elm:205-210`, `HttpServerTestHelp.elm:32`,
`HarnessTestPortTest.elm:34`). **Gap:** the JVM runner sets it only when the test source contains
`${ECO_TEST_PORT}` (`run-jvm-e2e.js:618`, `:497`); no test source does, so all 93 would get none
and fall back to port 9. Fix: always set it, like native and JS.

**Temp dirs and cwd.** File tests run in a fresh temporary directory they create and remove
themselves (`FileTestHelp.elm:3-7`), Unix-socket tests use relative names inside it or
`/tmp/eco.sock`; nothing needs a harness-made directory. The JVM runner runs java with cwd
`build/test-jvm/jars/<suite>/` (`run-jvm-e2e.js:515`); fine, as long as the Java kernel's temp-dir
and relative-path handling uses the process cwd/`TMPDIR` as native does. Unix socket paths must stay
under the 108-byte `sun_path` limit (same on the JVM).

**Timeouts.** Native child watchdog 60 s (`IsolatedTestRunner.hpp:28`), `ECO_TEST_TIMEOUT_SECONDS`
overrides (`ElmE2ETestBase.hpp:1474-1486`), stress adds `timeoutMs/1000` (`:1486-1489`). The JVM
runner: `--timeout` 60 s (run), `--lower-timeout` 120 s. Tests with long waits: `/slow?ms=120000`
(5 references; the test kills/times out the request), `Process.sleep 60000/120000` (killed by the
test), 16 eco-system sources sleep ≥ 1 s (FileWatch*, Live*, ExitWithCode, WebSocketH2Help).
Same 60 s budget is right; JVM start-up plus `-Xverify:all` on the bigger eco/system programs
should be measured on the first runs.

**LINUX-ONLY (7):** `FileSpecialFilesTest` (procfs, /dev/full), `FileStreamFailureTest` (/dev/full),
`ProcessKillExitedRunTest`, `ProcessRunHugeDurationTest` (sh), `UdpBindNoReactorTest`,
`TimeZoneNamePosixTzTest`, `TimeZoneNamePathTzTest`. The runner already skips them off Linux;
on Linux they run (`/proc/self` is the JVM's own).

**RLIMIT-FSIZE, XFAIL-NATIVE, XFAIL-BOXES, STDIN-DELAY-MS:** used by no test today (directive
census, §9). The runner supports RLIMIT-FSIZE through `prlimit` (`run-jvm-e2e.js:513`); a JVM
must ignore SIGXFSZ or it dies instead of getting EFBIG (HotSpot does not ignore it by default —
recheck when a test appears).

**Child processes (155 tests import ChildProcess transitively; 30 sources import it directly).**
What they spawn: `sh` (most, incl. `$PPID` games and background jobs), `echo`, `printf`, `sleep`,
`cat`, `yes`, `env`, a non-executable `/dev/null` (`ProcessRunInitErrorTest`), and **`node`** (33
tests: HTTP/2 and WebSocket peers in `HttpServerH2Help.elm`, `WebSocketH2Help.elm`,
`LiveTestHelp.elm:21-25`). No test spawns the test program itself, a helper binary of the harness,
or the `eco` CLI. On the JVM these are `ProcessBuilder` children; `node` must be on PATH (it is: the
runner runs under it). Signals: `SignalInterruptTest` (SIGINT to the program), `TerminalOnResizeTest`
(SIGWINCH) need JVM signal handling (`sun.misc.Signal`; HotSpot reserves some signals —
risk). The JVM runner's timeout kills only the java process (SIGKILL), as native and JS do, so a
hung test can leave `sleep`/`node` grandchildren.

**Executable path / argv / native-binary dependence (4):** `ArgsTest` (`argv0 non-empty`,
`applicationPath absolute`), `SystemEnvironmentWorkerTest` (`read own program: True` — reads the
file at `applicationPath`), `SystemEnvironmentTaskTest`, and `conformance/WsAutobahnClient` (reads
`env.args`). All are satisfiable by defining, for a JVM program, `args` = [program name, …] and
`applicationPath` = the jar's absolute path (`System.elm:132-141`). No corpus test depends on being
an ELF binary; the embedding/Node-addon tests (`test/embed/`) are outside the corpus.

**GC/heap reports, box census (36):** 3 `Eco.GC` tests (`GcReportTest`: `-- CHECK: GcReportTest:
True` needs `minor.kind == "minor"`, `collected == 1`, `majorsRun >= 1`; `WideHeapGcTest`,
`WideClosureGcTest`: `-- CHECK: … minor: 1` / `major: 1`); emulate by running `System.gc()` and
returning a synthesised report with those fields (`eco-kernel-cpp/src/Eco/GC.elm:1-80`). 33
`-- BOXES:` tests: ignored by the JVM runner; their CHECK lines still apply (none is BOXES-only).

**Marker directives:** `XFAIL-NATIVE` 0 tests. `SKIP-JS` 16 (all eco-system; listed in §4 with what
each means for the JVM: the JVM runner ignores the marker, correctly — a JS limitation is not a
JVM one). `SKIP-AOT` 4 (`FlagsRecordTest`, `FlagsNativeTypesTest`, `WorkerIntModelTest`: the AOT
runner cannot inject FLAGS — the JVM can; `PortDirectBuildNoCfiTest`: the thunk is JIT-only — §4).
`JS-ONLY` 1 (skipped natively and on the JVM). `TEXT-MLIR` 5 (native compiles with `--text-mlir`,
`ElmE2ETestBase.hpp:537-539`; irrelevant to the JVM, which compiles bytecode). `CHECK-MLIR(-NOT)` 53
tests: ignored; every one also has output CHECKs (scan: 0 MLIR-only tests).

---

## 3. Per-test TSV and the suite × feature table

`RB-tests.tsv` has one row per test with the columns listed at the top. The `treatment` column:

| Treatment | Registered (1,919) | All (2,170) | Meaning |
|---|---:|---:|---|
| run | 1,622 | 1,737 | needs only kernels + the runner features above |
| compile-only | 229 | 229 | COMPILE-ERROR test |
| emulate | 41 | 42 | a port host, Eco.GC report, POSIX TZ, runtime warning text, curl-like parsing |
| implement | 22 | 22 | a native-defined value the Java kernel must reproduce exactly (hash numbers, signals, SO_PEERCRED, applicationPath, /dev/full mapping, crash texts) |
| skip-jvm? | 4 | 4 | inherently native (§4) |
| skip | 1 | 1 | JS-ONLY |
| exclude | 0 | 135 | elm-bugs, elm-bug-fixes, conformance |

Suite × feature (from `RB-suite-features.tsv`, registered suites + stress; zero columns dropped):

| Suite | Tests | proc-out | CE | EXIT | STDIN | ENV | FLAGS | stress-flags | TEST_PORT | HTTP srv | ports | eco/system | child-proc | spawns node | appPath | tcp | udp | tls | websocket | Http.Server | http client | Eco.GC | BOXES | CHECK-MLIR | LINUX-ONLY | SKIP-JS |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| elm | 659 | 0 | 0 | 0 | 0 | 1 | 1 | 0 | 0 | 0 | 33 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 3 | 0 | 0 | 0 |
| elm-core | 109 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 |
| elm-bytes | 91 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| elm-json | 32 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| elm-parser | 40 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 |
| elm-regex/time/url/html | 16 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 | 1 | 0 | 0 |
| elm-http | 28 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 23 | 0 | 23 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 28 | 0 | 0 | 0 | 0 | 0 |
| elm-conformance | 69 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| elm-compile-errors | 222 | 0 | 222 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| eco-divergence | 49 | 3 | 5 | 3 | 0 | 6 | 1 | 0 | 0 | 0 | 13 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 | 2 | 0 |
| eco-mlir | 53 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 3 | 39 | 0 | 0 |
| eco-elm(+bytes/core/json/regex/conf) | 232 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 | 5 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 13 | 3 | 0 | 0 |
| eco-kernel | 21 | 2 | 0 | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 3 | 4 | 1 | 0 | 0 |
| eco-system | 298 | 295 | 3 | 249 | 4 | 18 | 0 | 0 | 91 | 26 | 1 | 296 | 153 | 33 | 3 | 136 | 12 | 133 | 134 | 147 | 167 | 0 | 7 | 6 | 5 | 16 |
| stress-elm | 115 | 2 | 0 | 2 | 0 | 0 | 0 | 114 | 2 | 0 | 0 | 13 | 2 | 0 | 0 | 3 | 1 | 0 | 1 | 3 | 2 | 0 | 0 | 0 | 0 | 0 |

(eco-system's socket/tls/websocket/child-process counts are transitive-import counts, see the top.)

---

## 4. Inherently native-only tests and native-specific expected values

### 4.1 Native-only by nature (recommend `-- SKIP-JVM: <reason>`, master to agree) — 4

| Test | Directive lines | Why |
|---|---|---|
| eco-divergence/PortDirectBuildNoCfiTest | `-- SKIP-AOT: the thunk is part of the JIT harness only`; `-- ENV: ECO_TEST_DIRECT_COLLECT=3`; `-- CHECK: PortDirectBuildNoCfiTest got: ("none",True,Empty)` | the host is reached through a frame with no unwind info (`NoCfiThunk.cpp:36-38`); it pins native unwinding. Already skipped by AOT for the same reason. |
| eco-divergence/PortDirectBuildNamedTest | `-- ENV: ECO_TEST_DIRECT_COLLECT=2`; `-- CHECK: PortDirectBuildNamedTest stale: ("stale",[59,63,46,42])` | "stale" is answered only when a moving collection inside a direct-builder call made the payload `ECO_VALUE_STALE` (`DirectHarness.hpp:11-13`). The JVM has no observable moving GC; passing it would mean faking the text. |
| eco-divergence/PortBytesLentTest | `-- ENV: ECO_TEST_DIRECT_COLLECT=1`; `-- CHECK: PortBytesLentTest dropped two, released: 2` | counts of host-lent native buffers released by forced collections (`DirectHarness.hpp:14-20`). A Java host could only count releases at explicit points: emulation, not a test of anything real. |
| eco-system/UdpBindNoReactorTest | `-- LINUX-ONLY: the reactor hook is POSIX-only …`; `-- SKIP-JS: the IoReactor init-failure hook exists only in the native runtime`; `-- ENV: ECO_IOR_FAIL_INIT_FOR_TEST=1`; `-- CHECK: UdpBindNoReactorTest: bind failed: ENOSYS` | a test hook of the native IoReactor. Either skip (as JS) or add the same hook to the Java kernel (cheap, but it tests only the hook). |

Conditional (+1): `eco-system/HttpStreamFallbackBodyTest` — `-- SKIP-JS: node's HTTP parser rejects
both header forms …; this pins libcurl's behaviour`, `-- CHECK: vt kind: BadStatus 302`,
`-- CHECK: vt body: [moved]`. It pins libcurl 7.88's handling of a `Location:` that is one vertical
tab and of `Location : /`. `java.net.http` will not behave like curl; pass it only if the Java
HTTP client is a hand-written HTTP/1.1 client that mimics curl's rules, else SKIP-JVM.
Already skipped everywhere (+1): `elm-compile-errors/PortProblemCharPayloadTest` (`-- JS-ONLY:`).

### 4.2 Expected output that encodes native-defined values

Searched every CHECK line for errno names, TLS/OpenSSL/curl strings, GC/heap words, pids,
platform/arch, hash numbers, version strings and runtime messages (`native_value_hints` column).

| Class | Tests | Quote | Recommendation |
|---|---|---|---|
| Node/libuv-style error texts made by eco/system (errno name + Node message) | 9+ (eco-system: FileReadWrite, HttpServerStartError, SocketSmoke, SocketTcpRefused, SocketTcpReset, SocketTlsReset, WebSocketHeartbeat, WebSocketSmoke, UdpBindNoReactor); 48 sources import the `ErrorNames` helper and print error-constructor names (e.g. `err NoSpace @full`, `FileExists`) | `-- CHECK: read-missing-is-enoent: True True ENOENT: no such file or directory, open` (`FileReadWriteTest.elm:19`); `-- CHECK: message: ECONNREFUSED: connect ECONNREFUSED 127.0.0.1:{{[0-9]+}}` (`SocketTcpRefusedTest.elm:9`); `-- CHECK: second: EADDRINUSE: listen EADDRINUSE:` (`HttpServerStartErrorTest.elm:12`); `-- CHECK: peer write: Failed: {{write (EPIPE\|ECONNRESET)}}` | **Implement faithfully**: these are the eco/system API's error format (native and JS print the same, the JS runner passes them). The Java kernel must map Java exceptions back to errno codes and format them Node-style. Not "native-only". |
| Hash numbers | 5: HashIdentityTest, HashIdentityGenericTest, HashedIdentityTest, HashedIdentityGenericTest (eco-system), HashNegativeSeedTest (eco-kernel) | `-- CHECK: ints: [1766246582,3422327743,…]` (`HashIdentityTest.elm:13`); `-- SKIP-JS: the JavaScript hash gives other numbers`; `-- CHECK: negEmpty: 66108864` (HashNegativeSeedTest) | **Implement faithfully** (port `ValueHash.cpp`/FNV bit for bit; the numbers are defined by native, JS is the accepted divergence). If the kernel port chooses not to, SKIP-JVM with the SKIP-JS reason. |
| GC report | 3 (eco-kernel) | `-- CHECK: WideHeapGcTest minor: 1` | **Emulate** (synthesised report). |
| Runtime message texts | 3: CrashExitPendingTimerTest, CrashPrimitiveExitTest (eco-kernel), UnhandledTaskFailWarnsTest (eco-system) | `-- CHECK: Eco crash: boom 7` / `-- EXIT: 1`; `-- CHECK: [eco-runtime] unhandled top-level Task.fail` + `-- SKIP-JS: the warning line is native-only …` | **Emulate text** in the Java runtime (same wording). |
| Platform/arch, pid/uid/gid | PlatformArchTest, SystemEnvironmentTaskTest, SocketUdpBroadcastTest (`{{(err PermissionDenied\|n/a on Darwin)}}`), SocketUnixPeerCredentialsTest (`-- CHECK: client side: pid True uid True gid True`, SKIP-JS) | | Implement: `os.name`/`os.arch` → `Linux`/`X64`; SO_PEERCRED needs FFM `getsockopt` (Java has no API). |
| TLS / OpenSSL / curl strings | 0 raw OpenSSL or curl error texts. TLS outcomes are Elm constructors (`certificate-invalid True handshakeFailed False`, `client version: Tls1_3`) | | Implement (JSSE gives TLS 1.3; map alerts to the constructors). |
| Process ids, executable names, `eco` version/target strings | 0 | | — |
| `applicationPath`/argv | 3 eco-system (§2.2) | `-- CHECK: applicationPath absolute: True` | Implement with the jar path. |
| POSIX TZ | 3 | `-- ENV: TZ=CET-1CEST,M3.5.0,M10.5.0/3` | Emulate: POSIX TZ parser in the Java Time kernel. |
| Native-only knobs in ENV | 21 tests (`ECO_SEQDICT_VALIDATE`, `ECO_TEST_DIRECT_COLLECT`, `ECO_HASH_INLINE`, `ECO_INLINE_DEREF_EXT`) | | No-op on the JVM; the tests stay meaningful. |
| Test hooks in ENV | `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST` (WebSocketCloseTimeoutTest), `ECO_IOR_FAIL_INIT_FOR_TEST` | | Implement the first (it shortens a protocol timeout); skip or implement the second (§4.1). |

The other 11 SKIP-JS tests, for the JVM: `SocketTcpTimeoutTest` (Node accepts eagerly; java.nio
honours a backlog like C — implement), `DomDifferentialTest` (C++ HtmlWriter vs Elm render; a Java
writer makes it meaningful — implement), `DynamicCodegenTest` (CHECK-MLIR ignored, runtime `ok: True`
— run), `DynamicRawPrimitiveTest` (native raw Dynamic payloads — implement), `PortDynamicEchoTest`
(echo host with a Dynamic payload — emulate host), 3 `DynamicWitness*ErrorTest` (COMPILE-ERROR —
compile-only), plus the 5 listed in the table above (hash ×4, UnhandledTaskFailWarns,
SocketUnixPeerCredentials, HttpStreamFallbackBody, UdpBindNoReactor).

---

## 5. The stress suite

- Binary `stress-test` (`test/stress-elm/main.cpp`): `-n/--num-test-loops` (default 100), `-m/--max-size`
  (default 100), `-s/--seed` (0 = time-based), `--timeout T` (per-program soak budget and watchdog
  extension), `-t/--duration` (repeat the suite for a wall time), `-r/--repeat`, `-f/--filter`, `-v`
  (`main.cpp:21-32`, `:70-150`). `stress` target runs it with defaults and `TEST_FILTER`
  (`CMakeLists.txt:1760-1765`).
- The flags reach every program as one JSON record (`StressFlags::toJson`,
  `ElmE2ETestBase.hpp:72-93`): `{"maxSize":M,"numLoops":N,"seed":S,"startMs":T0,"timeoutMs":T,"verbose":b}`,
  with `startMs` set **once per suite run** (`:1884-1893`), so `timeoutMs` bounds wall time from the
  start of the suite; a `-- FLAGS:` directive in a source wins over the suite flags (`:1074-1080`).
  `StressHarness.elm` runs one iteration per update and treats reaching the deadline as a pass
  (`StressHarness.elm:1-30`, `:190-210`). 114 of 115 programs use it.
- Compiled with `--local-package eco/kernel=… --local-package eco/system=…` (`StressElmTest.hpp`);
  `jvm-compile-corpus.sh` already maps `stress-elm` to those flags (`:47-52`).
- Kernels: time 48, bytes+time 20, json+time 14, eco/kernel (MVar) 15, eco/system 13 (file, socket,
  HTTP server, process, streams, WebSocket); 2 use `-- EXIT:` and 2 `ECO_TEST_PORT`.
- **A JVM stress run** = a `stress` gate in the manifest plus a runner option
  `--stress-flags n=…,m=…,seed=…,timeout=…`: write the JSON once per run (startMs = now) and pass
  it with `-Deco.flags.file` to every test of the gate (unless the test has `-- FLAGS:`), and set the
  run timeout to `timeout + 60 s`. Recommended everyday JVM run: `-n 10 -m 50`, fixed seed (the
  programs scale linearly in `n`); soak runs with `--timeout 5m` as native. The JVM's own GC is the
  thing exercised, so the native "regression tier" value is lower; its use on the JVM is kernel
  correctness under volume (bytes/json round trips, MVar contention, eco/system load).
- Native wall time: not recorded anywhere in the tree or the memory notes (only that the per-test
  watchdog is a fixed 60 s and that `EcoSystemFileManySmall`/`EcoSystemTransformChain` were the slow
  ones, eco-env-gotchas / eco-ci-repair-state memory notes). Estimate: tens of seconds to a few
  minutes at defaults with 8 children; measure with `time build/test/stress-test` before setting a
  JVM budget.

---

## 6. Performance / time budget

- Today: G1 961 tests ≈ 1 min with 6 JVMs at once, i.e. ≈0.37 s of wall per test per slot (jars
  cached; `-Xverify:all`).
- Compile: measured here, one eco-system test under the profile takes 1.7–3.7 s
  (`StdinEchoTest` 1.8 s, `ProcessRunEchoTest` 1.7 s, `HttpServerTlsTest` 3.3 s,
  `WebSocketSmokeTest` 3.7 s; package artifacts warm). ≈880 tests of the target are not compiled
  under the profile yet (+115 stress): ≈2,500–3,500 s of compile, i.e. **≈7–12 min cold at
  `--compile-jobs 6–8`**, once; the runner's compile key then keeps them.
- Run: the pure-package suites (elm-bytes, json, parser, …: ≈330 tests) cost like G1 (≈20–30 s).
  eco-system's 295 run tests are dominated by deliberate waits (≥1 s sleeps in 16 sources, `/slow`
  1.5–3 s, `/drip` up to 3 s, WebSocket close timeouts 2 s, h2/WebSocket `node` peers to start) and by
  a heavier JVM start (bigger program + eco/system kernel classes under `-Xverify:all`): estimate
  1–3 s per test, **≈1–3 min at 6 jobs**. Full registered target warm: **≈3–5 min**; plus stress at
  small flags ≈1–2 min.
- In-process batching is **not needed** for this budget. It would also be wrong for process-output
  tests (exit codes, stdin, `System.exit`, signals, fds); if ever wanted, only for output-mode
  pure suites, with one class loader per test (plan 07). Cheaper levers first: `-Xshare` with an
  AppCDS archive of `eco-runtime.jar`, `-XX:TieredStopAtLevel=1`, and `-Xverify:all` only in a
  "strict" mode once lowering is trusted.

---

## 7. Runner changes needed (concrete)

1. **Selection by suite/tier instead of G1/G2.** `parseArgs` accepts only `G1|G2`
   (`run-jvm-e2e.js:150`), `readManifest` filters on one gate (`:170-181`). Generalise the manifest:
   keep `suite, test` and replace `gate` by a `tier` (`core`, `worker`, `ports`, `bytes`, `json`,
   `parser`, `regex`, `time`, `url`, `html`, `http`, `kernel`, `system`, `compile-error`, `stress`,
   `out`) plus an `expect` (`pass` | `skip-jvm`) and the `reason`; `--gate` takes a list (`--gate
   all` = every non-`out`, non-`stress` row) and `--suite`. Or derive the tier from the suite and
   the source and keep the manifest only for exclusions. The `jvm-e2e` target should run the whole
   target set once it is green (today it runs G1 only).
2. **Shadow trees for every suite.** `jvm-compile-corpus.sh setup` makes shadows only for the
   suites in `candidates.tsv` (`:105-118`, `jvm_corpus.py:74-96`); `one elm-json DecodeAtTest` fails
   with `cd: /work/build/test-jvm/elm-json: No such file or directory` (verified, §9). Make setup
   create a shadow for every `ELM_TEST_PACKAGES` suite (and refresh the shadow `elm.json` when the
   source's is newer: today it is copied once, `:113`, while the runner's staleness rule already
   recompiles on an `elm.json` change, `run-jvm-e2e.js:316-366`, so the recompile would use the
   stale copy).
3. **Per-suite compile flags**: already right (`suite_flags`, `jvm-compile-corpus.sh:45-52`:
   eco-kernel and stress-elm get eco/kernel + eco/system, eco-system eco/system + eco/experimental,
   elm-http eco/system), matching the native `*Test.hpp`. No suite uses `--optimize`, an eco-config
   or any other compiler option (`ElmE2ETestBase.hpp:525-552`); `--text-mlir` (TEXT-MLIR) is
   irrelevant. The private `ECO_HOME` already holds every package the suites need (eco/*, elm/*
   incl. browser/file/svg/random/http/virtual-dom, folkertdev/elm-flate).
4. **Always set `ECO_TEST_PORT`** (drop the `${ECO_TEST_PORT}` heuristic, `:618`, `:497`).
5. **HTTP test server**: start `js-e2e-http-server.js` in the runner process
   (`startTestHttpServer(0)`), put `ECO_TEST_HTTP_URL`, `ECO_TEST_HTTPS_URL`, `ECO_TEST_PROXY_URL`,
   `CURL_CA_BUNDLE` into each program's environment *before* `-- ENV:` expansion (so
   `${ECO_TEST_PROXY_URL}` resolves), never into the compile environment; skip HTTPS/proxy tests
   with a note when `openssl` is missing (as `run-js-e2e.js:545-546`); close it at the end.
6. **Port hosts**: a Java test-host jar on the run classpath with echo (+JSON fallback, stderr +
   exit 1 on refusal), `directOut`, and the AOT-style emit harness; installed for every test as
   native does (harmless without ports), or only for tests whose source declares `port`.
7. **Stress gate**: `--stress-flags` as in §5; timeout = `timeoutMs/1000 + 60`.
8. **Process-output faithfulness** (optional): log/raw separation via `-Deco.log.file` if a test
   ever chains NEXT/SAME across `Debug.log` and raw output (none today, §2.2).
9. **COMPILE-ERROR**: allow selecting them (tier `compile-error`); fail one without CHECK lines, as
   native (`ElmE2ETestBase.hpp:589-591`).
10. **Report**: add a `tier` column and per-tier totals; keep the class taxonomy.
11. **Directive reader**: nothing to add today — a `--self-test` over all 2,170 sources parses with
    0 errors (§9). If tests get `-- SKIP-JVM:` lines, the C++ reader (`CheckPatterns.hpp`) and the JS
    runner must learn to ignore it in the same change (program-tests.md rule).
12. **CI/targets** (later, with the master): `jvm-e2e` → all tiers; `jvm-stress` separate.

---

## 8. The JVM profile's effect on these suites

The profile (`test/jvm/eco-jvm-profile.json`; profile.md §2) turns off repr.*, aggPromote, sret*,
psplitParams, hashIntrinsic, hashedSpine, bytesFusion, kernelGcLeaf, arrayTemplates, spanIntrinsics,
and keeps list.chunks on. The JVM runner ignores `CHECK-MLIR*`, `TEXT-MLIR`, `BOXES`; the question is
runtime OUTPUT that depends on the configuration.

- Searched test headers for config words (`ECO_*`, config, chunks, fusion, templates, spine,
  hashIntrinsic, "callback order", "first element first", "last element first"). The only
  order-pinning tests are the ListMapTemplate* group (elm 5, eco-elm 1) and PolyStepLoop* (4, value
  agreement, not order), already settled by `list.chunks` on (profile.md §2.1; they are G1/G2 and
  pass).
- Hash: `HashedSpineTest` says "The Bools are the same on both backends"; `HashedParityTest`'s
  expectations (`listEarlySameHash: False`, `listLateSameHash: True`, …) are about the walker's
  bounds, not the slots; with hashIntrinsic/hashedSpine off the hashes go through the kernel, so the
  Java `Hash` kernel must give native's numbers (§4.2) — config-independent outputs.
- bytesFusion off: the 20+ `*Fusion*` tests (eco-mlir, eco-elm-bytes) pin fusion through CHECK-MLIR
  only; their output CHECKs are the plain decode results (e.g. `BytesLoopFusionRealOrderTest:
  "[3,2,1]"`), identical unfused.
- arrayTemplates/spanIntrinsics off: Array/String/Parser callbacks then run inside the Java kernels,
  so **the Java kernels must call callbacks in the same order as the native templates** (first to
  last for `Array.map`/`indexedMap`/`foldl`, last to first for `foldr`, String `foldl/foldr/map/
  filter/any/all`, `Parser.chompWhile`). No out-of-gate test was found that logs from inside such a
  callback with an order-sensitive CHECK, but `elm-conformance/ArrayMapDebugLogKindTest` and
  `ArrayTemplateKindsTest` log from Array callbacks — check them first when they run.
- Runtime ENV knobs (`ECO_HASH_INLINE`, `ECO_INLINE_DEREF_EXT`, `ECO_SEQDICT_VALIDATE`,
  `ECO_TEST_DIRECT_COLLECT`) are native-only and do not change expected output.
- The compile environment: the runner strips `ECO_*` except `ECO_HOME` (`jvm-compile-corpus.sh:64-69`);
  `-- ENV:` lines are run-time only, so no test changes the profile.

Result: no test outside the ListMapTemplate group has profile-dependent expected output.

---

## 9. What was run (evidence)

- `node test/scripts/run-jvm-e2e.js --list` → 961 G1; `--gate G2` → 78.
- `--self-test --manifest /tmp/jvm2/rb/all-as-g1.tsv` (every manifest row as G1): 118/118 unit
  cases, **2,170 sources parsed, 0 parse errors**; census: CHECK 2,157 files, COMPILE-ERROR 292,
  EXIT 258, CHECK-NOT 130, CHECK-MLIR 53, BOXES 33, CHECK-MLIR-NOT 32, ENV 29, CHECK-NEXT 23,
  SKIP-JS 16, CHECK-DAG 14, LINUX-ONLY 7, TEXT-MLIR 5, SKIP-AOT 4, STDIN 4, FLAGS 3, JS-ONLY 1,
  UNSETENV 1; 6 tests without output checks (`conformance/WsAutobahnClient`, `eco-elm/ElmPipeProbe`,
  `elm/EntryAuxWithMain`, `elm/LetSeparatedStagingTest`, `elm/NonEntryMainAux`,
  `elm-conformance/StringSliceReverseSpanTest`).
- `jvm-compile-corpus.sh one eco-system <T>` for StdinEchoTest, WebSocketSmokeTest,
  HttpServerTlsTest, ProcessRunEchoTest: all `ok` under the profile (outputs left in
  `build/test-jvm/corpus/jvm/eco-system/`). StdinEchoTest's MLIR calls `Eco_Kernel_Stream_*` and
  `Eco_Kernel_System_*` beside `Elm_Kernel_*`.
- `jvm-compile-corpus.sh one elm-json DecodeAtTest`: `compile-fail`, log
  `cd: /work/build/test-jvm/elm-json: No such file or directory` (the shadow gap of §7.2); its
  output files were removed again.

## 10. Risks

1. Port hosting needs a Java port API in the runtime (subscribe/send by name, JSON bridge); without
   it 35 registered tests cannot pass.
2. JVM limits for eco/system: SO_PEERCRED and other socket options (FFM), signals
   (SIGINT/SIGTERM/SIGWINCH via `sun.misc.Signal`; HotSpot's own signal use), `/dev/full`/EFBIG and
   SIGXFSZ, inotify-like recursive file watching (`WatchService`), POSIX TZ parsing, curl-identical
   HTTP parsing, `CURL_CA_BUNDLE`/proxy environment handling — each a kernel task with a test pinning
   it.
3. Error-text fidelity: Node-style errno messages are API; Java exceptions carry no errno.
4. eco-system programs are much larger: `eco-jvmc` time (120 s limit), the 64 KB method limit
   (docs/jvm-backend.md "Limitations"), and start-up under `-Xverify:all` are unmeasured.
5. The runner's three latent bugs (ECO_TEST_PORT heuristic, candidate-only shadows, stale shadow
   `elm.json`) would make many tests fail for harness reasons; fix them before reading results.
6. Grandchildren (`node`, `sleep`, `sh`) of a killed JVM are not reaped (same as native/JS).
