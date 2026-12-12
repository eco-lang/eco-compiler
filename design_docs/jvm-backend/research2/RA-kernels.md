# RA: Inventory of the kernels still to port to the JVM

Research for the next phase of the JVM backend: a Java 27 implementation of every kernel the JVM
does not yet have. That covers Elm's kernels (`/work/elm-kernel-cpp/src`), the compiler's private IO
layer, eco/kernel (`/work/eco-kernel-cpp/src`), and the public system library, eco/system
(`/work/system-kernel-cpp/src`). Date: 2026-12-12. This was a read-only study: nothing was built or run.

- **Companion table:** `RA-kernels.tsv`, with one row per kernel function. Typed variants share their
  base function's row. Column definitions are in §0.
- **Detailed notes:** Appendices A (elm/* packages), B (eco/system) and C (compiler side, ports,
  managers, eco/kernel) hold the detailed notes, with file:line citations. Sections 2–7 and 9 summarise
  them and point into them.
- **Path abbreviations:** `EKC` = `/work/elm-kernel-cpp/src`, `SKC` = `/work/system-kernel-cpp/src`,
  `ECK` = `/work/eco-kernel-cpp/src`, `JK` = `/work/jvm/kernel/src/eco/kernel`.

## 0. How the inventory was made (and how far to trust it)

- **Definitions.** Every C-linkage definition was extracted from the `.cpp` files of the three
  trees by a script:
  - the kernel symbols `Elm_Kernel_*` and `Eco_Kernel_*`;
  - the `elm_*`/`eco_*` call targets of `eco.*` ops;
  - the hooks `eco_register_*_effect_manager` and `Eco_System_registerManager_*`;
  - the helpers `Eco_Http_*` and `Eco_Runtime_*`.

  The result is 564 C symbols, grouped into **446 rows**. A typed variant (`_Int`, `_Float`, `_Char`,
  and double suffixes such as `_Int_Float`) is folded into its base function's row.
- **Cross-check.** Every `(Elm|Eco)_Kernel_*` name mentioned in any header was compared with the extracted
  definitions. Nothing is missing except `Elm_Kernel_Http_` (a comment fragment).
- **Called but never defined.** These are called by compiled code but have no definition:
  - `VirtualDom_lazy..lazy8`: the compiler now emits `lazyThunk` instead (`compiler/src/Compiler/GenerateMlir/Expr.elm:4931-4960`);
  - `Platform_registerFlagsDecoder` and `register{Incoming,Outgoing}BytesPort`: the retired port and flags kernels (`compiler/tests/Compiler/GenerateMlir/PortRegistrationTest.elm:32`);
  - `Eco_Kernel_JsArray2_*`: retired into `Elm_Kernel_JsArray_unsafeInsert`/`removeIndex` (`SKC/JsArray.elm:15-16`), which the JVM already has;
  - `Eco_Kernel_Dynamic_*` and `Eco_Kernel_JsonAuto_*`: these belong to **eco/experimental**
    (`/work/experimental-kernel-cpp`, 28 exports), which is outside this inventory (see §9).
- **Columns of `RA-kernels.tsv`.**
  - `tree`, `package`, `module`, `function`.
  - `kind`:
    - `kernel`
    - `intrinsic-target`: an `eco.*` op lowers to a call of this symbol natively.
    - `manager-hook`
    - `effect-manager-helper`
    - `runtime-entry`
  - `symbols`: every C symbol, variants included.
  - `elm_type`: taken from the C++ doc comment, where one gives it. eco/system's FileSystem and Dom document theirs.
  - `mlir_signature`: `v` = `!eco.value`, `i64`, `f64`, `i32` (Char). Variants are shown as `_Int (…)->…`.
  - `sig_source`:
    - `corpus`: taken from call sites in the default-config text MLIR of 1,913 tests plus a compiler
      self-build (`/tmp/jvm-plan/mlirtext/**`, `/tmp/jvm-plan/self-gen.mlir`; both slightly stale);
    - `c++`: derived from the C prototype by the ABI rule of `EKC/KernelExports.h:20-31`. Under that
      rule `HPtr` and an eco/system `uint64_t` word are `v`, an Elm-kernel `uint64_t` is a Char (`i32`),
      and Bool is `v`.
  - `cpp_file_line`.
  - `loc_export`: the body of the export.
  - `loc_with_callees`: the export plus every function in the same tree it names directly (one level).
    This is an estimate of the code to port. Shared helpers are counted once per caller.
  - `calls_closures`: `Y` when the export or its direct callees call an Elm closure (`callClosure*`,
    `eco_apply_closure*`, `DirectCall`).
  - `async`:
    - `async`: a service thread, reactor, pool, timer, HTTP worker or scheduler park is involved;
    - `task-sync`: returns a Task binding run on the eco thread;
    - `N`: a pure kernel.
  - `external_deps`: a heuristic token scan, overridden per module where the scan was wrong. Browser,
    File and Debugger rows say `stub: …`.
  - `corpus_tests`: the number of test programs whose MLIR calls the symbol.
  - `compiler_selfbuild`: `Y` when the stale self-build calls it.
  - `jvm_implemented`: `yes` when `JK/elm/<Module>.java` has a static method of that name for every
    symbol in the row, `no` otherwise. `n/a` marks native-only entry points.
- **Caveats.**
  - The two MLIR corpora come from an older compiler build under the default configuration. They still
    contain the retired `registerFlagsDecoder` and JsArray2, and they lack the `eco.span.*` ops.
    Signatures from them are reliable, because kernel ABI types follow `monoTypeToAbi` and not the
    representation switches (`compiler/src/Compiler/GenerateMlir/KernelAbi.elm:85-100`). Per-test
    kernel sets were corrected for that staleness:
    - implicit Json was dropped where R2 marks a test `[json-implicit]`, and for port tests;
    - `registerFlagsDecoder` was dropped;
    - JsArray2 was treated as already ported.
  - Under the JVM profile, `hashIntrinsic` and `arrayTemplates` being off turn some intrinsics back into kernel
    calls: FNV `hash`/`value`, JsArray, String (Appendix C, D.3).

## 1. Totals and what is already ported

### 1.1 Per tree, package and module

LOC columns: "export" is the export bodies; "+callees" is the exports plus their direct same-tree
callees. "dir LOC" is every line of the module's C++ directory (comments included, Win32 excluded).

| tree | package | module | rows | C symbols | export LOC | +callees LOC | dir LOC | closures | async | in self-build | ported |
|---|---|---|---|---|---|---|---|---|---|---|---|
| elm-kernel-cpp | elm/core | Basics, Bitwise, Char, Debug, JsArray, List, Platform, Process, Scheduler, String, Utils | 132 | 220 | 1,331 | 9,689 | 6,295 (core/) | 14 | 1 | 35 | **130** |
| elm-kernel-cpp | elm/core | Intrinsic targets (`elm_array_*`, `elm_string_*`, `eco_string_*`, `eco_list_append`, `eco_order_from_sign`), Order/GC-root entries | 22 | 22 | 232 | 1,139 | — | 0 | 0 | 0 | n/a |
| elm-kernel-cpp | eco-runtime | manager hooks (`eco_register_{all,task,time,http}_effect_manager(s)`) | 4 | 4 | 79 | 521 | EffectManagerRegistry 24 + TaskEffectManager 213 | 2 | 1 | 0 | Task only |
| elm-kernel-cpp | elm/json | Json | 32 | 44 | 218 | 2,368 | 4,268 | 1 | 0 | 13 | 0 |
| elm-kernel-cpp | elm/bytes | Bytes (+`elm_encoder_size/write_into`) | 28 | 28 | 287 | 2,494 | 796 | 1 | 0 | 4 | 0 |
| elm-kernel-cpp | elm/regex | Regex | 7 | 7 | 244 | 978 | 550 (+ vendored SRELL 24,641) | 1 | 0 | 3 | 0 |
| elm-kernel-cpp | elm/time | Time | 4 | 4 | 40 | 413 | 800 (+TimerService 112) | 1 | 0 | 1 | 0 |
| elm-kernel-cpp | elm/url | Url | 2 | 2 | 54 | 221 | 176 | 0 | 0 | 0 | 0 |
| elm-kernel-cpp | elm/http | Http (+`Eco_Http_*`) | 10 | 10 | 122 | 1,279 | 1,498 (+HttpService 374) | 0 | 3 | 0 | 0 |
| elm-kernel-cpp | elm/parser | Parser | 7 | 7 | 151 | 368 | 373 | 1 | 0 | 0 | 0 |
| elm-kernel-cpp | elm/file | File | 13 | 13 | 53 | 145 | 83 | 0 | 0 | 0 | 0 |
| elm-kernel-cpp | elm/browser | Browser, Debugger | 30 | 30 | 116 | 286 | 185 | 0 | 0 | 0 | 0 |
| elm-kernel-cpp | elm/virtual-dom | VirtualDom | 19 | 19 | 76 | 360 | 1,097 (HtmlWriter 693, XssFilters 141) | 1 | 0 | 0 | **1** (`text`, stub) |
| eco-kernel-cpp | eco/kernel | Crash, GC, Hash, MVar, NativeDriver (+GC roots) | 14 | 20 | 72 | 248 | 1,777 (C++) + 434 Elm | 0 | 3 | 9 | 0 |
| system-kernel-cpp | eco/system | Bitmap 2, ChildProcess 1, Dom 3, FNV 3, FileSystem 37, HttpServer 6, HttpStream 1, SeqDictTrie 1, Socket 17 (incl. UDP), Stream 19, System 6, Terminal 4, Tls 3, WebSocket 11; managers 8 | 122 | 134 | 865 | 4,083 | 36,683 total (Core 5,296; WebSocket 7,713; Socket 6,059; HttpServer 4,688; Stream 3,328; FileSystem 2,669; Tls 1,603; HttpStream 1,527; ChildProcess 1,437; System 818; Terminal 678; small 402) | 4 | 75 | 30 | 0 |
| **all** | | | **446** | **564** | **3,940** | **24,592** | | | | | **132** |

The eco/system C++ is only part of the code to port:
- the Elm package sources are 18,710 lines;
- the JS twins (`SKC/Eco/Kernel/*.js`, 12,495 lines) implement the same Elm API single-threaded, so they
  are the closest model for a Java port (Appendix B §0.6);
- the native runtime services behind the kernels, `runtime/src/platform/*.cpp`, are 4,643 lines
  (Scheduler 1,283, PortRuntime 1,033, PlatformRuntime 967, Spawn 737, HttpService 374, WaitService 137,
  TimerService 112).

The number of export functions understates the work in eco/system. Its 122 rows sit on top of
36.7k lines of protocol and service code: the reactor, an HTTP/1 parser, an HTTP/2 engine, the
WebSocket codec, TLS and the stream state machines.

### 1.2 Already ported to Java (`/work/jvm`)

- **elm/core kernels.** Every elm/core kernel function is ported (130 rows: `Basics`, `Bitwise`, `Char`,
  `Debug`, `JsArray` incl. `unsafeInsert`/`removeIndex`, `List`, `Platform`, `Process.sleep`, `Scheduler`, `String`, `Utils`), with
  all their typed variants (`JK/elm/*.java`). There are two exceptions:
  - **`Elm_Kernel_Platform_registerIncomingPort` and `registerOutgoingPort`** are not ported. Because
    of them, 29 manifest tests are out ("worker with ports").
- **VirtualDom.** `Elm_Kernel_VirtualDom_text` exists only as a stub returning an opaque value
  (`JK/elm/VirtualDom.java`). Every other VirtualDom kernel is missing.
- **Scheduler.** The scheduler has the Task manager (`JK/platform/TaskManager.java`), timers for
  `Process.sleep`, typed flags (`JK/platform/Flags.java`) and kill handles (`Binding.java`). It has no
  Time, Http, port or eco/system manager, no async sources and no general holds (Appendix C §C.4,
  Appendix B §0.2).
- **Intrinsic targets** (`elm_array_*`, `eco_string_*`, …) are not needed. Their ops are absent under
  the profile or lowered inline by eco-jvmc.
- **Nothing of elm/json, bytes, regex, time, url, http, parser, file, browser, eco/kernel or eco/system
  exists in Java.** eco-jvmc also rejects every non-`Elm_Kernel_*` symbol
  (`runtime/src/codegen/jvm/JvmSymbols.cpp:131-144`).

## 2. Elm packages: native data structures, Java mapping, gaps, test pins

Details and citations: Appendix A §§1–10. Summary:

| package | native representation | Java 27 mapping | precise gaps vs native | tests that pin it |
|---|---|---|---|---|
| elm/json | A parsed value is a real heap custom type (`RT/allocator/JsonValue.hpp`), never a C++ DOM. Decoders are heap trees interpreted by `run`/`runOnString`. There is a tape lexer (`json/JsonLex.hpp`, `JsonTape.hpp`) and JS-compatible number printing (`JsonWrite.cpp`). | New value classes (JsonInt, JsonFloat, JsonArray, JsonObject; null as `NullCons.of(100)`), a hand-ported lexer, `eco.runtime.JsNumber` for printing | The JDK has no JSON parser. `Double.parseDouble` accepts a grammar wider than JSON, so lex strictly first. Objects need JS member order (integer-like keys first, ascending) and `__proto__` handling. `==` on Values must be JSON equality in `Structural`. | `test/elm-json` (32), `eco-elm-json` (6), `json-test-suite`, elm-conformance Json* |
| elm/bytes | A ByteBuffer heap object; encoders are trees sized then written (`elm_encoder_size/write_into`); a decode failure throws `BytesDecodeFailure`, caught only by `Bytes.decode` (`EKC/KernelExports.h:43-46`). Big- and little-endian reads, f32 via raw bits. | New immutable `eco.runtime.Bytes` (byte[] with content equality, printed as `<N bytes>`), `ByteBuffer.order(...)`, `Float.floatToRawIntBits` | No unsigned types. JDK UTF-8 codecs differ: `getBytes` writes `?` for a lone surrogate where native writes 3 bytes, and `new String` substitutes U+FFFD where native decoding fails. Hand-code the UTF-8 codec. **Decoder fusion is not switchable** (§7). | `elm-bytes` (91), `eco-elm-bytes` (35) |
| elm/regex | Vendored **SRELL** (ECMAScript flavour, non-`u` mode) with custom `UnitTraits` matching UTF-16 units (`EKC/regex/RegexExports.cpp:1-80`). Compiled regexes sit in a side table keyed by id inside a `CTOR_REGEX` custom value (:64-140). A backtracking budget throws `regex_error`. | **Not `java.util.regex`.** Write or port an ECMAScript (non-`u`) backtracking engine following SRELL, or adapt Rhino's `NativeRegExp`. | java.util.regex matches by code point (an emoji matched by `.` once vs twice natively; `RegexNonAsciiTest`). It also differs on `\s`, `$`/multiline, backreferences to unmatched groups, case folding and lookbehind, has no step budget (`RegexCatchRootingTest`), and differs on empty-match advancing. | `elm-regex` (5), `eco-elm-regex` (2), elm-conformance Regex*, elm-bugs RegexIssue* |
| elm/time | `now` and `here` are bindings reading the clock and `localtime`; `getZoneName` implements the TZ env and path logic. The C++ manager handles `Time.every` with TimerService. | `System.currentTimeMillis`; port the `TZ` logic literally (with a small POSIX-TZ parser) instead of `ZoneId.systemDefault()` | `ZoneId` gives the wrong results for the pinned POSIX-rule and path `TZ` tests | `elm-time` (4), `elm-kernel-time`, stress-elm (68 via StressHarness `Time.now`) |
| elm/url | Hand-written `percentEncode` (encodeURIComponent set) and `percentDecode` (strict UTF-8, `Nothing` on bad input) | ~100 LOC by hand; avoid `URLEncoder` (form encoding: `+`) and `URLDecoder` (lenient) | none if hand-written | `elm-url` (3), elm-bugs UrlIssue* |
| elm/parser | 7 primitives over string offsets with row and column (`EKC/parser/ParserExports.cpp`) | Java `String` UTF-16 offsets match JS directly | none; native copes with UTF-8 and ropes, Java does not need to | `elm-parser` (40) |
| elm/http | Kernel builds request records; `HttpService` runs **libcurl on one worker thread**, one request at a time (redirects, timeouts, progress, cancel via tracker); the result is posted to the eco thread (`RT/platform/HttpService.cpp`). C++ "Http" manager. | `java.net.http.HttpClient` on a worker thread, `Redirect.ALWAYS`, HTTP/1.1, `orTimeout`, counting body publishers and subscribers for progress, `CompletableFuture.cancel` | No automatic gzip or deflate. Restricted headers need a system property. Hostname verification can only be turned off globally. CA bundle from `CURL_CA_BUNDLE` must be loaded into an SSLContext. Error mapping differs from curl's. | `elm-http` (28) with the C++ test server `test/TestHttpServer.hpp` (the JVM runner needs its own server process); tests also use `System.environmentVariables` (eco/system) |
| elm/file, elm/browser, Debugger | **Stubs**. `File.*` and most `Browser.*` exit 1 with "<fn> is not supported natively"; `element`/`document`/`application`/`unsafeCoerce`/`makeBytesSafeForInternetExplorer` pass through; `getViewportOf`/`setViewportOf`/`getElement` fail with `NotFound id` (`EKC/browser/BrowserExports.cpp:1-12`, `EKC/file/FileExports.cpp:1-6`) | Same stubs (~240 LOC) | none | `elm-html` (4), elm-bugs Browser* |
| elm/virtual-dom, elm/html | Node constructors build Customs in eco/system's `Html.Dom` layout; XSS filters (`XssFilters.cpp`); `lazyThunk`; HTML serialisation (`HtmlWriter.cpp`, 693) used by eco/system `Dom.toString`/`respondHtml` | Customs with the compiled constructor layout; port the filters and HtmlWriter | Constructor layout must agree with the compiled `Html.Dom` types (JVM_REP_004) | `elm-html` (4), eco-system Dom* and HttpServer respondHtml |

A cross-cutting issue: some kernels build elm/core values themselves. Json builds `Array` values and
Http builds header `Dict`s. Those objects must match the JVM's compiled constructor layout.
`Flags.java` already builds Dicts by constructor name and can be reused (Appendix A §0).

## 3. Effect managers

**No Elm effect-module code is compiled.** A manager node becomes a `MonoManagerLeaf`, and the only
generated code is the leaf call `Elm_Kernel_Platform_leaf("<Home>", value)`. Every manager is C++,
registered by its home string: `Compiler/Monomorphize/Monomorphize.elm:4113`, Appendix C §C.2. That
includes elm/time's and elm/http's managers, whose Elm `onEffects`/`onSelfMsg` never run.

| home | registered by | commands / subscriptions | C++ | Java today | Java needs |
|---|---|---|---|---|---|
| `Task` | `EKC/core/TaskEffectManager.cpp:190` | `Perform` cmd | 213 | `TaskManager.java` | — |
| `Time` | `EKC/time/TimeEffectManager.cpp:375` | sub `Every interval tagger` | 399 | — | `TimeManager`, plus callback timers with withdraw |
| `Http` | `EKC/http/HttpEffectManager.cpp:397` | cmds `Request`, `Cancel tracker`; sub `track` progress | 422 | — | `HttpManager`, with a drain after each progress message |
| one per port (port name) | `RT/platform/PortRuntime.cpp` via `registerIncomingPort`/`registerOutgoingPort` | outgoing cmd / incoming sub | 1,033 (whole runtime) | — | `PortRuntime` (§4) |
| `System`, `Terminal`, `FileSystem`, `ChildProcess`, `Socket`, `Socket.Udp`, `Http.Server`, `WebSocket` | `Eco_System_registerManager_<Home>` called from `@__eco_register_ports` (`SKC/eco-system/*/*Manager.cpp`) | listed per module in Appendix B §2 | 181 hook LOC + manager .cpp | — | 8 Java managers plus a lowering rule for the hook symbols |

Registration order natively is Time, Http, Task (`EKC/EffectManagerRegistry.cpp:13-22`). Natively,
dispatch iterates an `unordered_map` (`RT/platform/PlatformRuntime.hpp:280`); Java iterates in
registration order (`JK/platform/Effects.java:46`). With several managers active, the order of
`Debug.log` output can differ, so check it against the CHECK-NEXT tests.

The scheduler must gain the following. All of it is shared by the http, ports and eco/system work, so
it goes in WP01 (§8).
1. A thread-safe inbox with `LockSupport.unpark(ecoThread)`.
2. **Tokened holds**, `HoldKind {Task, Subscription, Item, Host, Port}` (`RT/platform/Liveness.hpp:44`),
   replacing today's exit rule `holds == 0 || timers.isEmpty()` (`JK/platform/EventLoop.java:63,314-344`).
3. `parkResume`: a binding that resolves later from another thread.
4. Registered async sources: drain and ready (`RT/platform/Scheduler.hpp:273`).
5. Callback timers.
6. Quiescence listeners, for `System.onEmptyEventLoop` (`Scheduler.hpp:207`).
7. Hooks so the eco thread can run a NIO `Selector`.

## 4. Ports and flags

Details: Appendix C §B.

- **Registration.** Every worker's `@main` first calls `@__eco_register_ports`. That function calls
  `Elm_Kernel_Platform_registerIncomingPort(name, typeId)` and `registerOutgoingPort(name, typeId)`
  for each port, `registerFlagsType`, and, in eco/system programs, `Eco_System_registerManager_*` and
  `registerFlagsInit`.
- **Port values cross typed.** The value goes across as the Elm value plus its type id; there is no
  JSON codec (`RT/platform/PortRuntime.cpp`, `eco_port_api.inc`).
- **The echo host.** The E2E harness (`test/ElmE2ETestBase.hpp:784-806`, and `test/aot_port_host.cpp`
  for AOT) subscribes to `echoOut` and sends each value back into `echoIn`. A JSON round trip happens
  only when the two port types differ, and then the expected outcome is exit 1 with the JS-target
  error text (`CoreIssue1043PortErrorObjectObjectTest`). `test/TestPort.hpp` is unrelated: it picks a
  free TCP port.
- **What the JVM needs** (Appendix C §B.5):
  1. a `PortRuntime` registry with duplicate-name and manager-collision crashes using the native text;
  2. one manager per port;
  3. a send queue drained as an async source, with a hold per queued item;
  4. a host selected by a system property (`-Deco.port.host=echo`);
  5. a value-to-JSON printer driven by the type table, for the mismatch case.

  This unblocks 29 tests directly (`worker with ports`). It is about 400–500 Java LOC in
  `eco.kernel.platform`.

Flags are already typed on the JVM (`Flags.java`, `registerFlagsType`/`registerFlagsInit`).

## 5. eco/kernel: the compiler's own IO layer and a JVM self-build

Details: Appendix C §D.

- **What eco/kernel contains.** Only five homes: `Crash.crash` (+3 typed variants), `GC.minorGC/majorGC`
  (a 25-field JSON report), `Hash.stringWithSeed/string64`, `MVar.new/read/take/put(+3)/drop` (the
  scheduler parks the process until the MVar fills or empties) and `NativeDriver.lowerAndLink/lowerAndLinkBytes`
  (`eco_native_lower_and_link` in-process, `ECK/eco-kernel/NativeDriver.cpp:23-26`). File, console, process,
  environment and HTTP IO moved to eco/system. `design_docs/theory/kernels/kernels.md` still lists them
  under eco/kernel and is out of date on that point.
- **What a self-build needs.** The compiler is a never-ending `Platform.worker` that uses only the Task
  manager. Compiled to bytecode, it needs these kernels on the JVM (self-gen.mlir, corrected; Appendix C §D.3):
  - **eco/kernel:** all five homes (Crash, GC.majorGC, Hash.stringWithSeed, MVar ×6, NativeDriver.lowerAndLink).
  - **eco/system:** 16 FileSystem functions (`appendFile close currentWorkingDirectory fsync homeDirectory listDirectory makeDirectory open readFile realpath remove rename stat utimes writeFile writeFromOffset`),
    8 Stream (`cancelReadable carryAppend carryLine read readChunk stringToUtf8 utf8ToString write`), System
    (`environment exitWithCode getEnvironmentVariables`), `Terminal.isTerminal`, `HttpStream.send` (package
    downloads, `compiler/src/Builder/Http.elm:168-173`), and FNV `hashed`, plus `hash`/`value` under the profile.
  - **eco/system Bitmap:** `index` is also needed, but it arrives as the op `eco.int.bitmap_index`, not as a kernel call (§7).
  - **elm:** Bytes (12), Json (14), Regex (`fromStringWith findAtMost never`), `Time.now`, and elm/core.
  - **Two compiler-side blockers:** decoder fusion and `eco.int.bitmap_index` (§7).
  - The self-build therefore depends on WP02, WP03, WP04, WP05, WP06, WP07, WP08 and WP09 (§8).
- **NativeDriver on the JVM.** Use a **subprocess**. `Eco.NativeDriver.lowerAndLink` should start
  `eco-boot <in.mlir> -o <out>` with the optimisation flags mapped (`runtime/src/codegen/eco-boot.cpp:1-30`),
  on a worker thread holding a hold. `lowerAndLinkBytes` writes a temporary file first. A non-zero exit
  code becomes `Task.fail`. `--output=x.jar` reaches `eco-jvmc` the same way.
  - **FFM is deferred.** The alternative is an FFM downcall into a new `libeco_native_driver.so` with
    LLVM and MLIR inside, which would bring LLVM global state and signal handlers into the JVM.
  - **JNI** offers nothing over FFM.
- **GC.\*** maps to `System.gc()` plus the MemoryMXBean and GC beans; most report fields become 0, which
  `Eco/GC.elm` tolerates. `Hash` must reproduce the exact algorithms (Appendix C §D.1).

## 6. eco/system: modules, the native concurrency model, Java mapping

Details: Appendix B. Summary:

- **Native model.**
  - **Services.** One eco thread runs Elm and is the only heap mutator (SYS_003/004). An **IoReactor**
    (epoll) thread owns sockets, TLS, HTTP and WebSocket connections and child-process pipes. A
    **SysWorkPool** runs blocking file IO and DNS. A **SignalService** handles signals, and
    **WatchService** (inotify) watches files.
  - **Hand-off.** Kernels return Task bindings (`makeAsyncBinding`/`makeBinding`). Plain C++ results
    are posted back and turned into heap values on the eco thread.
  - **State and liveness.** Resources are Int handle ids into C++ tables (`Registry.hpp`). Liveness is
    tracked by tokened holds, and the program ends when nothing holds the loop.
- **Recommended Java model.** Copy the JS twins' single-threaded shape:
  - **Selector on the eco thread.** A NIO `Selector` driven from the eco thread's loop serves sockets,
    `SSLEngine` TLS, HTTP/1, HTTP/2 and WebSocket, so the one-mutator rule holds trivially.
  - **Daemon or virtual threads** do the blocking work: `java.nio.file`, DNS, `ProcessBuilder` pipes,
    stdin and the `HttpClient` for HttpStream. They post plain values plus a token to the inbox (§3).
  - **Daemon threads plus an explicit `System.exit`** keep a blocked read from stopping the JVM's exit.

| module | native (C++ LOC, deps) | Java facility | hand-port required / fidelity notes |
|---|---|---|---|
| Stream (hub for every IO module) | 3,328; zlib | state machine port (JS twin is a direct port), `Deflater`/`Inflater`, `GZIP*Stream` logic | zlib raw/gzip framing via `Inflater(nowrap)` |
| System, Terminal | 818 + 678; env, termios, signals | `System.getenv`, `System.exit`, `sun.misc.Signal` (via reflection; `-Werror`), FFM or `stty` for raw mode and window size, `System.console()` | isatty, termios and window size need FFM with `--enable-native-access` |
| FileSystem (+Watch) | 2,669; SysWorkPool, inotify | `java.nio.file.Files`, `FileChannel`, `WatchService` (or polling, cf. `ECO_SYSTEM_WATCH_POLL`) | `fchmod`/`fchown`/`futimes` on a handle use the path recorded at open; errno names are mapped from exception types |
| ChildProcess | 1,437 + runtime Spawn 737; posix_spawn, signals | `ProcessBuilder`, `ProcessHandle` | spawn-not-fork (native also spawns); no `setsid` for Detached; exit-by-signal shows as an ambiguous 128+n; no fd inheritance beyond stdio |
| Socket TCP/Unix/UDP | 6,059 + Core ~1,200 | `SocketChannel`, `ServerSocketChannel`, `UnixDomainSocketAddress`, `DatagramChannel` (multicast via `NetworkInterface`), `InetAddress` on a worker thread | Unix peer credentials (pid) are not readable, and a test checks it; errno fidelity |
| Tls | 1,603; OpenSSL 3 (ALPN, SNI, verification, PEM) | `SSLEngine` over NIO, `SSLParameters` (ALPN, SNI), PEM parsed by hand into `KeyStore` | error codes, CA store source, TLS 1.3 tickets, cipher names in `info` differ |
| HttpServer | 4,688; llhttp, nghttp2, TLS | hand-port: strict HTTP/1 parser (llhttp semantics), **HTTP/2 engine with HPACK and Huffman**, upgrade hand-off | `com.sun.net.httpserver` unusable; h2spec baseline natively 137/146, JS 133/146 |
| HttpStream | 1,527; libcurl | `java.net.http.HttpClient` (shared with elm/http) | same HttpClient gaps as elm/http, plus proxy environment variables and lenient parsing |
| WebSocket | 7,713; SHA-1, RAND, zlib, nghttp2 (RFC 8441 over h2) | hand-port of frames, handshake, permessage-deflate (`Deflater`; no window-bits setting, so use `HUFFMAN_ONLY` or no context takeover), h2 client via the shared engine | `java.net.http.WebSocket` hides frames, so it cannot be used. Becomes the third copy of the codec (SYS_005). |
| Bitmap, FNV, SeqDictTrie, Dom | 402 | plain Java; FNV must match native value hashing exactly | `eco.int.bitmap_index` needs a JVM lowering (§7) |

Tests (Appendix B §4):
- **`test/eco-system`:** 320 programs, all of them out today. They run in process-output mode with
  `CHECK`, `EXIT`, `STDIN`, `ENV` and `UNSETENV` directives.
- **Peers:** every peer is a local process (sh, sleep, node `h2.js` and `ws.js`, `curl --http2`). No
  test needs an external network server.
- **Test-only environment hooks:** `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST`, `ECO_IOR_FAIL_INIT_FOR_TEST`
  and `ECO_SYSTEM_WATCH_POLL` must be honoured.
- **Local-only suites:** Autobahn and h2spec run only locally.

## 7. Compiler-side switches and intrinsics for these packages

Details: Appendix C §A.

| switch / intrinsic | effect for non-core packages | profile today | still needed |
|---|---|---|---|
| `bytesFusion.enabled` | off stops **encoder** fusion only (`Compiler/GenerateMlir/Expr.elm:3396`) | off | **Decoder fusion is tried regardless of config** (`Expr.elm:529, 2980-2981, 4604`). It emits `eco.span.{cursor,require,advance,extract,read,read_scalar}` and `eco.string.utf8_decode`, which eco-jvmc rejects while wrongly suggesting `spanIntrinsics=false` (`runtime/src/codegen/jvm/JvmFunction.cpp:181`). Add a native-neutral switch (`bytesFusion.decoders`, hash token only when off), as was done for `spanIntrinsics`. Blocks every elm/bytes test and the self-build. |
| Bitmap intrinsic | `Eco.Kernel.Bitmap.index` → `eco.int.bitmap_index` (`Compiler/IR/Kernel/Intrinsics.elm:488-498`), not gated (`Expr.elm:1418`) | — | add a scalar lowering in eco-jvmc (popcount of a masked bitmap, `SKC/eco-system/Bitmap/BitmapExports.cpp:14-17`); simpler than a switch |
| `hashIntrinsic`, `hashedSpine` | off → `Eco_Kernel_FNV_hash`/`value` kernel calls (181 + 802 sites in the self-build) | off | port FNV exactly |
| `spanIntrinsics` | off → Parser span intrinsics become `Elm_Kernel_Parser_*` calls | off | none |
| `arrayTemplates` | off → JsArray kernel calls | off | none (ported) |
| `kernelGcLeaf` | attribute only | off | none |
| VirtualDom `lazyN` | always `lazyThunk(thunk)` (`Expr.elm:4931-4960`) | — | implement `lazyThunk` (it calls the thunk) |
| typed variants (no switch selects them) | Json `wrap/succeed/decodeNull/addEntry` `_Int/_Float/_Char`; `Platform.leaf_*` (ported); `Crash.crash_*`; `MVar.put_*`; `FNV.hashed_*`; `Stream.write/enqueue/custom_*` (`KernelAbi.elm:321-370`) | — | implement each variant named in the TSV `symbols` column; check them with `test/scripts/jvm-check-kernel-abi.sh` once the census includes these programs |
| kernel binding | eco-jvmc binds only `Elm_Kernel_*` (`JvmSymbols.cpp:131-144`) | — | rule `Eco_Kernel_<Home>_<fn>` → a separate Java package (homes `File`, `Http` and `Process` collide across prefixes; `kernels.md` SD-16), e.g. `eco.kernel.eco.<Home>` for eco/kernel and `eco.kernel.system.<Home>` for eco/system; `Eco_System_registerManager_<H>` → `eco.kernel.system.Managers.register_<H>` |

## 8. Proposed split into 12 work packages

**How the WPs are ordered.** By the number of currently-out E2E tests each unblocks. Each test's
missing kernel modules come from its call sites, corrected as in §0, and the order is a greedy
sequence in which every step adds the package that unblocks the most new tests.
- **Test pool.** There are 814 out tests with corpus data; COMPILE-ERROR and compile-fail tests are excluded.
- **40 tests need no new kernel.** They are out only because of the manifest's package rule or an
  unregistered suite: 28 elm-bugs, plus elm-time TimeParts/TimePosix/TimeEvery and elm-parser.
  The 3 `TimeEvery*` tests also need the Time manager (WP04).
- **8 tests need eco/experimental** (Dynamic/JsonAuto) and are not covered.
- **elm-bugs (126) and elm-bug-fixes (9)** are also out because their suites are not registered
  (manifest). Their counts below are only potential.

Every WP owns disjoint Java packages or classes. "Unblocks" means the tests that become runnable
when this WP lands after the ones above it. "Cum." includes the 40 free tests.

| # | WP | kernels covered (TSV rows) | Java packages / classes (disjoint) | est. Java LOC | depends on | validating suites | unblocks / cum. |
|---|---|---|---|---|---|---|---|
| WP01 | **Platform, ports, binding** | `Platform.registerIncomingPort/registerOutgoingPort`; Time/Http/port/system manager plumbing; holds, inbox, async sources, callback timers, quiescence, selector hook | `eco.kernel.platform.{EventLoop (extend), Holds, Inbox, AsyncSource, PortRuntime, PortHost}`; C++ `JvmSymbols.cpp` rule for `Eco_Kernel_*` and `Eco_System_registerManager_*` | ~1,100 Java + ~100 C++ | — | `test/elm` Port*, eco-elm MsgInt*/Port*, eco-divergence Port*, CoreIssue11xx, eco-kernel MVar*; `jvm/test` | 60 / 463 (lands 4th, but must be merged **first**: every async WP depends on it) |
| WP02 | **elm/bytes + eco/kernel** | Bytes (28), `elm_encoder_*`; Crash, GC, Hash, MVar, NativeDriver (14) | `eco.runtime.Bytes`, `eco.kernel.elm.Bytes`, `eco.kernel.eco.{Crash,GC,Hash,MVar,NativeDriver}`; Printer/Structural hooks for Bytes; compiler switch for decoder fusion | ~1,300 + compiler switch | WP01 for MVar/NativeDriver | elm-bytes (91), eco-elm-bytes (35), eco-kernel (21), eco-mlir Bytes* | 143 / 183 |
| WP03 | **elm/json** | Json (32 rows, 44 symbols) | `eco.kernel.elm.Json`, `eco.runtime.json.{JsonValue…, JsonLexer, JsonWriter}`; Structural equality hook | ~1,800 | — | elm-json (32), eco-elm-json (6), json-test-suite, elm-conformance Json* | 82 / 403 (3rd) |
| WP04 | **Small elm kernels + pure eco/system data** | Time (4) + **Time manager**, Url (2), Parser (7), VirtualDom (19) incl. HtmlWriter/XssFilters, Browser/Debugger/File stubs (43), FNV (3), Bitmap (2) + `eco.int.bitmap_index` lowering, SeqDictTrie (1), Dom (3) | `eco.kernel.elm.{Time,Url,Parser,VirtualDom,Browser,Debugger,File}`, `eco.kernel.platform.TimeManager`, `eco.kernel.html.HtmlWriter`, `eco.kernel.system.{FNV,Bitmap,SeqDictTrie,Dom}` | ~2,500 | WP01 (Time manager) | elm-parser (40), elm-time (4), elm-url (3), elm-html (4), stress-elm (Time.now), eco-system Hash*/Seq*/Dom* | 138 / 321 (2nd) |
| WP05 | **elm/regex** | Regex (7) | `eco.kernel.elm.Regex`, `eco.kernel.regex.*` (engine) | ~3,000–3,800 | — | elm-regex (5), eco-elm-regex (2), elm-conformance Regex*, port the RegexKernelTest cases as Java self-tests | 17 / 806 (last by count, but **needed for the self-build**) |
| WP06 | **HTTP clients** | Http (10) + **Http manager**; eco/system HttpStream (1) | `eco.kernel.elm.Http`, `eco.kernel.platform.HttpManager`, `eco.kernel.net.client.*` (HttpClient wrapper: progress, gzip, timeouts, CA bundle), `eco.kernel.system.HttpStream` | ~2,350 | WP01, WP07, WP08 (HttpStream is a Stream) | elm-http (28) with a JVM-side test server, eco-system HttpStream* (18) | 52 / 626 |
| WP07 | **eco/system core, System, Terminal** | System (6), Terminal (4), managers System/Terminal; shared errno/handle tables | `eco.kernel.system.core.*`, `eco.kernel.system.{System,Terminal}`, managers | ~2,300 | WP01 | eco-system System*, OnEmptyEventLoop*, Env/Args/Exit/Signal/Terminal | 47 / 510 |
| WP08 | **Stream** | Stream (19 rows, 28 symbols) | `eco.kernel.system.stream.*`, `eco.kernel.system.Stream` | ~2,600 | WP07 | eco-system Stream*, Stdin/Stdio, Live{Stream} | 64 / 574 |
| WP09 | **Files and processes** | FileSystem (37) + Watch, ChildProcess (1) + managers | `eco.kernel.system.fs.*`, `eco.kernel.system.process.*` | ~2,500 | WP07, WP08 | eco-system File* (18), Process* (14), Live{Spawned,Detached} | 45 / 716 |
| WP10 | **Net and TLS** | Socket (17 incl. UDP), Tls (3) + managers Socket/Socket.Udp | `eco.kernel.system.net.*`, `eco.kernel.system.tls.*` | ~4,800 | WP07, WP08 | eco-system Socket* (34), Live{Listener,Udp} | 45 / 671 |
| WP11 | **HTTP server** | HttpServer (6) + manager Http.Server; HTTP/1 parser, **HTTP/2 engine (HPACK)**, upgrade hand-off | `eco.kernel.system.http.*`, `eco.kernel.system.h2.*` | ~6,000 | WP10, WP04 (HtmlWriter) | eco-system HttpServer* (27), Live{Http*}, h2spec baseline | 35 / 751 |
| WP12 | **WebSocket** | WebSocket (11) + manager | `eco.kernel.system.ws.*` | ~4,500 | WP10; WP11's `h2` engine and `takeUpgrade` interface | eco-system WebSocket* (~31), HttpServerWebSocket*, conformance WsAutobahnClient, Autobahn (local) | 38 / 789 |

**Totals.** The 12 WPs come to about 35,000 Java LOC: about 9,000 for the elm/* packages, about
24,000 for eco/system, about 1,100 for platform and ports, and about 600 for eco/kernel. The plan as
a whole reaches 806 of the 814 tests; the remaining 8 need eco/experimental.

**Sizes are uneven** because some modules cannot be split cleanly. WP11 and WP12 are the largest.
WP11 can be split once more, into `http` (HTTP/1 + HttpServer) and `h2` (HTTP/2 engine), if a 13th
agent is available. WP04 is many small kernels and suits one agent working through a checklist.

**Parallelisation.**
- **Prerequisite:** WP01 first. Its interfaces (Holds, Inbox, AsyncSource, the binding rule) can be
  frozen in a day.
- **Wave 1:** WP02, WP03, WP04, WP05 and WP07 in parallel.
- **Wave 2:** WP06, WP08, WP09 and WP10 in parallel, once WP07 is in.
- **Wave 3:** WP11, then WP12. The two can overlap once the h2 engine API and the upgrade interface
  are agreed.
- **Self-build on the JVM** needs WP01–WP09 (not WP10–WP12). It also needs eco-jvmc to handle the
  compiler's size (method and constant-pool limits, JVM_CGEN_005).

**Risks per WP.**
- **WP01:** delivery order against native in CHECK-NEXT tests, and the timer deviation that already
  exists (`jvm-backend.md:115`).
- **WP02:** the strict UTF-8 codec, and a compiler change that must not change native output.
- **WP03:** JS member order and number printing.
- **WP04:** the TZ parity tests, and agreement with the compiled `Html.Dom` layout.
- **WP05:** engine fidelity and the backtracking budget. This is the largest single semantic risk.
- **WP06:** HttpClient gaps, and the test server living inside the C++ harness.
- **WP07–WP12:** no-fd APIs, HTTP/2 without nghttp2, SSLEngine fidelity, a third copy of the codecs, and
  exit and liveness with blocked threads.

**Test infrastructure** (`test/scripts/run-jvm-e2e.js`, outside the WPs, or attached to WP01):
- the process-output mode (`EXIT`, `STDIN`, `ENV`, `UNSETENV`);
- a JVM HTTP test server, or reuse of the C++ one as a separate process;
- the native-only directives (`CHECK-MLIR`, `BOXES`, `LINUX-ONLY`, `DIVERGENCE`);
- a `SKIP-JVM` directive with written reasons for the items in §9;
- regenerating `manifest.tsv` and the kernel census with the new gates.

## 9. What cannot be implemented faithfully on the JVM

1. **Processes.**
   - **Spawn, not fork.** Native also spawns, so there is no regression.
   - **No `setsid`.** `ProcessBuilder` cannot create a session, so Detached children stay in the
     JVM's session.
   - **Exit by signal.** A signal exit is reported as an ambiguous 128+n code.
   - **Signals and fds.** There is no way to send arbitrary signals beyond `destroy`/`destroyForcibly`
     (TERM/KILL), and no fd passing beyond stdio.
2. **File descriptors.**
   - **Handles are not descriptors.** Java handles are channels, not raw descriptors.
   - **Path-based handle operations.** `fchmod`, `fchown` and `futimes` must act on the path recorded
     at open, which is wrong after a rename.
   - **Errno text.** errno numbers and names have to be reconstructed from exception types and
     messages.
   - **Unix peer credentials.** The peer pid is not available.
3. **Terminal.**
   - **Raw mode and window size.** termios raw mode, window size and isatty need FFM (and
     `--enable-native-access`) or an `stty` subprocess.
   - **SIGWINCH.** It needs `sun.misc.Signal`, an internal API, which may conflict with `-Werror`.
4. **Signals and exit hooks.** Signal handlers use `sun.misc.Signal`, and there is no
   `sigaction` control. Shutdown hooks run on `System.exit`, but not after `halt`. Exit statuses beyond
   0, 1, 2 and 3 need explicit mapping.
5. **Memory and GC.**
   - **GC reports.** `GC.minorGC`/`majorGC` become hints; the 25-field report is mostly zero.
   - **Native-only settings.** `ECO_HEAP_CONFIG`, the string and rope limits, the exit-time census and
     `ECO_LIVENESS_REPORT` have no JVM equivalent; a hold census could replace the last one.
   - **No rlimit.** No rlimit kernel exists natively either.
6. **Stack depth.** The JVM eco thread has a 1 GiB stack by default (`eco.stack.mb`); native uses 64 MiB.
   Recursion limits differ in both directions, and the self-build's deep recursion needs measuring.
7. **Crypto and TLS.** SSLEngine is not OpenSSL. Error texts, cipher names, session tickets and
   the CA store source all differ, and the JDK has no global switch for hostname-verification
   modes.
8. **HTTP.** HttpClient does not decompress responses and restricts some headers. The only way to
   allow those headers is the `jdk.httpclient.allowRestrictedHeaders` system property. Proxy handling
   from the environment and lenient parsing also differ from libcurl.
9. **WebSocket compression.** Deflater has no window-bits setting, so `server_max_window_bits` and
   `client_max_window_bits` below 15 cannot be honoured exactly. The workaround is `HUFFMAN_ONLY` or
   no context takeover.
10. **Floating point.** Transcendental functions may differ in the last bit (already documented).
    Json and Debug float text must use `JsNumber`.
11. **Time zones.** These are faithful only if the native TZ logic is ported. `ZoneId` alone is not
    faithful.
12. **NativeDriver.** In-process lowering is not available without FFM and a shared LLVM library; a
    subprocess is the faithful substitute.
13. **eco/experimental (Dynamic, JsonAuto).** This tree is not part of this inventory. Its runtime
    type reflection depends on the type table, so it needs its own study (8 tests).

---

# Appendix A: elm/* package kernels (detailed notes)


Slice: json, bytes, regex, time, url, http, parser, file, browser (+Debugger), virtual-dom/html, the Time and
Http effect managers, runtime HttpService/TimerService. All paths absolute; `EKC` = /work/elm-kernel-cpp/src,
`RT` = /work/runtime/src, `JK` = /work/jvm/kernel/src/eco/kernel, `PKG` = ~/.eco/0.2.0/packages/elm.

### A.0. Cross-cutting facts

- Kernel surface (declarations in EKC/KernelExports.h): Json 38 (+ typed siblings `_Int/_Float/_Char` of
  `decodeNull`, `succeed`, `wrap`, `addEntry`), Bytes 26, Regex 7, Time 4, Url 2, Http 8, Parser 7, File 13,
  Browser 22, Debugger 8, VirtualDom 19 (counts by `grep -cE 'Elm_Kernel_<M>_\w+\('`). On the JVM each is a static
  method `eco.kernel.elm.<Module>.<name>` whose descriptor comes from the MLIR declaration
  (/work/design_docs/theory/backend/jvm-backend.md:91, JVM_KERN_001), so the typed siblings must exist only if the
  JVM profile still emits them - derive from the census, check with test/scripts/jvm-check-kernel-abi.sh.
- JVM strings are `java.lang.String` with `Empty.INSTANCE` for "" (JK/elm/Str.java:6-27). Java strings are
  UTF-16 units, lone surrogates allowed: this makes Regex, Parser, Json string handling *easier* than native,
  which has to cope with UTF-8/rope/slice forms (EKC/parser/ParserExports.cpp:30-45).
- Null-cons constants exist on the JVM as interned `eco.runtime.NullCons` (/work/jvm/runtime/src/eco/runtime/
  NullCons.java:1-25), so JSON `null` = `NullCons.of(100)` (natively `json::kNull = 100`,
  RT/allocator/JsonValue.hpp:47).
- Debug printing: Bytes print `<N bytes>` natively (RT/allocator/RuntimeExports.cpp:4489-4490) but
  `<internals>` on the JVM today (/work/jvm/runtime/src/eco/runtime/Printer.java:675-676); Json.Value and Html
  print `<internals>` (pinned: test/elm-html/src/DebugInternalsTest.elm:12-15).
- Packages are stock: elm/bytes 1.0.8 `Decoder (Bytes -> Int -> (Int, a))` (PKG/bytes/1.0.8/src/Bytes/Decode.elm:
  52-53), elm/http 2.0.0 is an `effect module` (PKG/http/2.0.0/src/Http.elm:1), elm/time too
  (PKG/time/*/src/Time.elm:1). Natively the Elm effect-manager code of Time/Http is NOT run: C++ managers are
  registered under the home names (section 11).
- JVM manifest (test/jvm/manifest.tsv, column 4 "class"): 400 currently-excluded tests use only non-eco elm/*
  packages: bytes 127+13+5+1, time 54+4, parser 51+5, json 46+16, bytes+time 21+1, json+time 14, regex 12+4,
  url 5+3, http 3+1+1, html/vdom/browser 11, random 1 (`grep -oE 'class "[^"]*"' | grep -v eco/`).
  `[json-implicit]` = Json kernels referenced only by the compiler's flags decoder or port codecs
  (/work/design_docs/jvm-backend/research/R2-e2e.md:495-497). Another ~400 need eco/system as well.

### A.1. elm/json

#### Native data structures
- One `Json.Value` representation (HEAP_093, RT/allocator/JsonValue.hpp:1-30): null = null-cons word of
  ctor 100; true/false = Bool constants; string = the Elm String itself (Empty is ""); number = `kInt` Custom
  (0xFFF0, one unboxed i64, "an integer that fits i64 (not -0)") or `kFloat` (0xFFF1: -0, fractions, +-Inf);
  NaN is never a Value (becomes null); array = `kArray` (ElmArray of values) or `kArrayChunked` above the
  large-object threshold; object = `kObject {keys array, values array}`; `kView` (0xFFF5) = Json.Auto typed
  view (eco/system); Encode builder cells `kEncArrayCell/kEncObjectCell/...End` (0xFFF6-0xFFF9) that never
  escape `Json.wrap` (JsonValue.hpp:41-66).
- Object member order = JavaScript's: array-index keys ascending first, then insertion order; a repeated key
  keeps its first position and takes its last value (EKC/json/JsonExports.cpp:9-11). `__proto__` is dropped by
  the Encode builder (JS assigns it to the prototype) but kept by the parser (JsonExports.cpp:768-790;
  pinned by elm-conformance JsonValueFormsTest.elm:11-12).
- Decoders are heap values: `DEC_*` Customs ctors 0-22 (JsonExports.cpp:71-93) interpreted by `runDecoder`
  (JsonExports.cpp:2105ff), plus `kDecAuto` = 23 for eco/system's Json.Auto (JsonValue.hpp:62-64).
  A Java port can use private Java classes for decoders (no Elm code inspects them).
- Parser (JsonLex.hpp:1-21): JSON.parse grammar, iterative (depth bounded only by memory); numbers: <=18
  digits exact Int, 19 digits Int if fits i64, otherwise/`-0` Float via fast path or `strtod`
  (JsonLex.hpp:15-18, 396-504); `\uXXXX` lone surrogates kept as one unit (JsonLex.hpp:11-13). Error messages
  (JsonLex.hpp:65,308-351) are suffixed to "This is not valid JSON! " (JsonExports.cpp:2685-2712); the
  message text after that prefix is platform-specific and NOT pinned (elm-conformance
  JsonDecodeErrorTest.elm:16-18).
- Writer = `JSON.stringify(v, null, indent)` (JsonExports.cpp:2716-2735; JsonWrite.cpp): indent clamped 0..10;
  Int printed exactly (`to_chars`, JsonWrite.cpp:112-117); Float via `StringOps::formatFloatShortest`
  (JS Number#toString), non-finite -> `null` (JsonWrite.cpp:119-126); escapes `" \\ \b \f \n \r \t`, other
  <0x20 as `\u00xx` lowercase hex, lone surrogates as `\udXXX`, valid pairs as UTF-8 (JsonWrite.cpp:28-110).
- Decode rules: `int` accepts an integral Float in i64 range, -0.0 -> 0 (JsonExports.cpp:2152-2171);
  out-of-i64 fails (documented divergence, eco-divergence DecodeIntRangeTest.elm:12-17). `float` accepts Int.
  Error strings: "Expecting a STRING/BOOL/INT/FLOAT/null/a LIST/an ARRAY/an OBJECT", "an OBJECT with a field
  named `x`", "a LONGER array. Need index N but only see M entries" (JsonExports.cpp:1926-2335).
- `==` on Values is JSON instance equality (Int 1 == Float 1.0, -0 == 0, objects order-insensitive)
  (EKC/core/Utils.cpp:745-749; /work/design_docs/theory/kernels/elm-kernel.md "Values that stay on the heap").
- `Json.wrap` boxes: Int -> kInt, Float -> kFloat/null, Char -> one-char String, builders finished, others
  unchanged (JsonExports.cpp:2736-2768). `decodeArray` builds an elm/core `Array` tree in the kernel
  (`buildElmArrayFromElements`, JsonExports.cpp:290).

#### Java mapping
- No JSON in the JDK: hand-port JsonLex (~450 LOC) over `String.charAt` (Java strings are already UTF-16, so
  only the `parseUnits` path is needed). Numbers: lex the JSON grammar strictly first, then
  `Long.parseLong` for <=19 digits that fit, else `Double.parseDouble` on the validated text. Never call
  `Double.parseDouble` on raw input: it accepts `Infinity`, `NaN`, hex floats, trailing `d/f`, leading `+`.
  `Double.parseDouble` is correctly rounded like glibc `strtod`, so results agree.
- Float printing: reuse `eco.runtime.JsNumber.toString` (/work/jvm/runtime/src/eco/runtime/JsNumber.java:24),
  which already ports the JS shortest form for `String.fromFloat`; `Double.toString` is wrong
  (`1.0E21` vs `1e+21`, `1.0E-6` vs `0.000001`, `3.0` vs `3`). Pinned: elm-conformance
  JsonEncodeFloatFormatTest.elm:16-27, JsonLargeUnsignedTest.elm:13-16 (2^63 -> "9223372036854776000").
- Value classes (new, in eco.runtime so Structural/Printer can see them): `JsonInt(long)`, `JsonFloat(double)`,
  `JsonArray(Object[])` (no chunking needed), `JsonObject(Object[] keys, Object[] values)` in JS order, null =
  `NullCons.of(100)`. Object ordering needs a custom builder (LinkedHashMap gives insertion order but not
  "array-index keys first, ascending, uint32 < 2^32-1" - pinned in JsonObjectOrderTest.elm:17 incl.
  "4294967294" vs "4294967295").
- `eco.runtime.Structural` must special-case Json values for JSON instance equality (Int/Float cross-compare).
- elm/core Array construction from the kernel must match the JVM's compiled `Array_elm_builtin` Custom layout
  (Flags.java already builds Dicts by ctor name, JK/platform/Flags.java:350-365; do the same for Array).

#### Tests that pin it
elm-json 32 programs, eco-elm-json 6 (root-stack/unboxed-slot stress; GC-irrelevant on JVM but cheap
coverage), elm-conformance Json* 10 (JsonDecodeArrayKind, DecodeError (40 CHECKs of errorToString text),
DecodeIntIntegralFloat, DecodeLoneSurrogate, EncodeFloatFormat, EncodeLoneSurrogate, LargeUnsigned,
ObjectOrder, RawPayload, ValueEquality, ValueForms), eco-divergence DecodeIntRangeTest and
JsonValueEqualityDivergenceTest (DIVERGENCE lines 12). JSONTestSuite: 318 files with node's answers in
/work/test/json-test-suite/expected.tsv, used by the C++ unit test `JsonKernel J8`
(/work/test/json-test-suite/README.md); port it as a Java self-test.

#### Estimate / risks
~1,700 Java LOC (lexer 450, value classes+builders+ordering 350, writer 200, decoder interpreter 550,
equality 100, Array/List building 50). Out of slice but coupled: `Json.Auto`/`kView`/`kDecAuto` (eco/system).
Risks: Elm Array layout from kernel; JSON equality inside Structural; decode of `Value` must keep Int/Float
distinction from the parser.

### A.2. elm/bytes

#### Native data structures
- Bytes = runtime `ByteBuffer` heap object (u32 length, so <4 GiB; EKC/bytes/BytesExports.cpp:396-405), with
  zero-copy slices (`makeByteBufferSlice`, BytesExports.cpp:598-607). `==` compares contents
  (EKC/core/Utils.cpp:610-612).
- Encoder = the Elm `Encoder` tree itself: Customs with ctor `EncoderTag` 0..10 = I8,I16,I32,U8,U16,U32,F32,
  F64,Seq,Utf8,Bytes in declaration order (BytesExports.cpp:126-137); Seq/Utf8 carry their byte width in
  field 0. `encode` sizes then writes once (BytesExports.cpp:154-179, 425-441). The kernel `write_*` exports
  (BytesExports.cpp:756-796) build encoder nodes with a NON-stock arity (`write_i8(value)`) - only the
  compiler's fusion path uses them; stock `Bytes.Encode.write` (Encode.elm:288-298) is never reached
  natively because `encode` walks the tree itself. Java: implement `encode` as the tree walk; `write_*` only
  if the JVM census still references them.
- `elm_encoder_size` / `elm_encoder_write_into` (BytesExports.cpp:407-423) are the walkers that bytes fusion's
  opaque leaves call; the JVM profile turns byte fusion off (jvm-backend.md:21), so not needed.
- Decode: the decoder closure is applied to `(bytes, 0)`, each read returns `Tuple2(newOffset, value)` and a
  failing read or `Bytes.Decode.fail` throws `BytesDecodeFailure`, caught only in `decode` -> `Nothing`
  (BytesExports.cpp:13-17, 443-497, 499-501; KernelExports.h:44-46; elm-kernel.md "Decode failures unwind").
- Reads: bounds-checked, negative offset/length fail; endianness arrives as a Bool `isLE` for reads, as an
  `Endianness` ctor (LE=0, BE=1) in encoder nodes (BytesExports.cpp:19-20). `read_string` length 0 -> ""
  at any offset without bounds check (BytesExports.cpp:609-615); UTF-8 decoded STRICTLY (truncated, stray
  continuation, overlong, surrogate, >U+10FFFF all fail; RT/allocator/ElmBytesRuntime.cpp:253-273) - a
  deliberate divergence from elm/bytes' lenient JS (eco-divergence DecodeStringStrictKernelTest.elm:22,
  DecodeStringNegativeLengthTest.elm:17 `string -1` -> Nothing).
- `getStringWidth` / Utf8 writer: a lone surrogate counts and is written as 3 bytes (generalized UTF-8,
  BytesExports.cpp:335-390 and the ENC_UTF8 writer at :235).
- `getHostEndianness` returns `Task.succeed LE` (BytesExports.cpp:327-333; pinned
  elm-conformance BytesHostEndiannessTest.elm:11 "LE").

#### Java mapping
- New `eco.runtime.Bytes` (final `byte[]`, offset, length; immutable; slices share the array) with content
  equality in Structural and `<N bytes>` in Printer.
- `java.nio.ByteBuffer` with `.order(ByteOrder.LITTLE_ENDIAN/BIG_ENDIAN)` for multi-byte reads/writes, or
  `VarHandle` byte-array views (`MethodHandles.byteArrayViewVarHandle`). Unsigned: `Byte.toUnsignedLong`,
  `Short.toUnsignedLong`, `Integer.toUnsignedLong`; writes truncate the long (`(byte) v`, `(short) v`,
  `(int) v`) - same as native's static_cast.
- f32: `Float.floatToRawIntBits((float) d)` / `(double) Float.intBitsToFloat(bits)`; use the *Raw* variant
  (floatToIntBits canonicalises NaN). NaN/-0/f32 are untested (elm-bytes FloatSpecialValuesTest.elm:9).
- Decode failure: a private static `final class DecodeFailure extends RuntimeException` constructed with
  `(null, null, false, false)` (no stack trace), a singleton, caught only in `Bytes.decode`. No root-stack
  cleanup is needed on the JVM (native must restore root marks, BytesExports.cpp:452-470).
- UTF-8: do NOT use `String.getBytes(UTF_8)` (replaces a lone surrogate by `?`, 1 byte, not 3) nor
  `new String(bytes, UTF_8)` (substitutes U+FFFD instead of failing). Hand-write a ~60 LOC strict decoder and a
  generalized-UTF-8 encoder (or `CharsetDecoder` with `CodingErrorAction.REPORT`, which rejects surrogates and
  overlongs like the native scanner, but still needs a manual encoder).
- `getHostEndianness`: return LE unconditionally or `ByteOrder.nativeOrder()`; the JVM always runs on LE hosts
  in practice; the test pins "LE".

#### Tests
elm-bytes 91 programs (all excluded from JVM today), eco-elm-bytes 35 (15 already in G1 because fusion is
off and they need no Bytes kernel at runtime; 20 out), elm-conformance BytesDecodeStringTest,
BytesHostEndiannessTest, DecodeBytesNegativeLengthTest (bytes -1/huge -> Nothing), eco-divergence
DecodeString* (strict UTF-8, CHECK-MLIR `eco.string.utf8_decode` in DecodeStringNegativeLengthTest.elm:19 is
a native-only directive - the JVM runner must skip/handle CHECK-MLIR).

#### Estimate / risks
~500 LOC (Bytes class 80, encoder walk 120, reads/decode 150, UTF-8 codec 100, width 30). Risk: Printer/
Structural changes in eco.runtime; tests mixing bytes with eco/system ports.

### A.3. elm/regex

#### Native
- Engine: vendored SRELL 4.140 (EKC/../vendor/srell.hpp:3, 24,641 lines) instantiated as
  `basic_regex<char16_t, UnitTraits>` where `UnitTraits` uses `utf_traits_core` so each UTF-16 unit is one
  character (EKC/regex/RegexExports.cpp:14-22, 69-80). Flags: ECMAScript + `icase` + `multiline`; never `u`,
  never `s` (dotAll) (RegexExports.cpp:124-145).
- What it reproduces of JS non-`u` RegExp: `.` = one unit (astral char = 2 matches, pinned
  RegexNonAsciiTest.elm:15 "dot on emoji: 2 [1,1]"); match indexes in UTF-16 units (RegexUtf16IndexTest.elm:
  12-17); lone surrogates are ordinary characters; ES2018 syntax (lookbehind, named groups) as SRELL supports.
- Known differences from JS (documented): icase uses Unicode simple case FOLDING, JS non-u uses
  `toUpperCase` canonicalisation; differ on U+017F, U+212A etc. (RegexExports.cpp:24-27). Backtracking budget:
  SRELL's failure counter `lcounter_defnum_ = 1 << 21` (srell.hpp:17282) throws `error_complexity`; the
  kernel catches it: `contains` -> False, `find` -> [], `replace` -> subject unchanged, `split` -> [subject]
  (RegexExports.cpp:349-550). Pinned by eco-divergence RegexCatchRootingTest.elm:17-22 (`(a+)+b` on a long
  run: "replace len: 130", "split parts: 1").
- Empty-match iteration follows `std::regex_iterator`: after an empty match, retry at the same position with
  `match_not_null|match_continuous`, else advance one unit (srell.hpp:23559-23590). JS elm/regex instead stops
  `findAtMost` at the first repeated empty match (`if (prevLastIndex == re.lastIndex) break`,
  PKG/regex/*/src/Elm/Kernel/Regex.js:44-62) and `splitAtMost` would loop. Native also gives `Just ""` for an
  empty participating capture where JS gives `Nothing` (JS tests truthiness, Regex.js:51-54;
  native `submatchesOf`, RegexExports.cpp:228). Neither difference is pinned by a test.
- Values: `Regex` = Custom ctor 0xFF00 {id, caseInsensitive, multiline} indexing a never-freed side table,
  with pattern+flags interning (RegexExports.cpp:5-12, 66, 82-145). Match record slot order
  index, number, match, submatches (`createMatch`, RegexExports.cpp:249). `never` = `(?!)` (RegexExports.cpp:299-309);
  `infinity` = +Inf (count < 0 / Inf = unlimited). n==0 -> no matches; `split` of "" -> [""].

#### Java mapping - recommendation: do NOT use java.util.regex
Gaps of java.util.regex vs ECMAScript non-u (each would change results):
- Surrogates: Pattern always matches by code point; there is no flag to treat units separately, so `.` and
  `[^x]` consume a whole astral pair -> RegexNonAsciiTest "dot on emoji" fails. Indexes stay UTF-16 but
  counts differ.
- `\s`: Java = `[ \t\n\x0B\f\r]` (no U+00A0, U+FEFF, U+1680, U+2000-200A, U+2028/9, U+202F, U+205F,
  U+3000) unless UNICODE_CHARACTER_CLASS, which also changes `\w`/`\d`/`\b` to Unicode (JS keeps ASCII).
- `.` excludes U+0085 in Java (not in JS); `$` without MULTILINE matches before a final line terminator in
  Java, only at end in JS; MULTILINE treats `\r\n` and U+0085 as terminators.
- Backreferences to a non-participating or later group match empty in JS, fail in Java; `\1` before group 1
  defined; octal escapes, `\0`, Annex-B literal `{`/`]`, `[^]` (any char) and `[]` (never) are errors or
  different in Java; Java-only syntax (`&&` in classes, possessive `*+`, `\Q..\E`, `(?i)` inline, `\p{..}`
  without u, `\h`, `\R`) must be escaped/rejected to keep JS meaning.
- Lookbehind: Java requires bounded length; JS/SRELL allow unbounded.
- Case-insensitive: Java CASE_INSENSITIVE is ASCII-only unless UNICODE_CASE; neither equals SRELL's
  simple case folding.
- No backtracking budget: catastrophic patterns hang or StackOverflowError (Java's matcher recurses).
Pre-translation can fix syntax but not unit-vs-code-point matching, backreference semantics or the budget.
Options: (a) write a dedicated ECMAScript (Annex B, non-u) backtracking engine over `char` units, with an
explicit backtrack stack, SRELL's icase folding table and a 2^21 failure budget: ~2,500-3,500 LOC;
(b) adapt Mozilla Rhino's `NativeRegExp` (MPL-2.0, works on UTF-16 units, ES5 + later additions; verify its
lookbehind/named-group support and strip Rhino deps); (c) GraalVM TRegex/Joni: large dependencies, reject.
Recommend (a) or (b), with the native SRELL behaviour (iterator empty-match rule, `Just ""` captures, icase
folding, budget semantics) as the reference, and a differential test against the C++ RegexKernelTest
(/work/test/kernel/RegexKernelTest.cpp).
- Kernel side: Java `Regex` value = Custom-like object holding the compiled program directly (no side table
  needed; no GC moving) - but equality on Regex values: native compares Customs {id, flags} structurally, and
  interning makes equal patterns equal; keep an intern map so `==` stays consistent.

#### Tests
elm-regex 5, eco-elm-regex 2 (root stack), elm-conformance Regex* 4 (Utf16Index, NonAscii, MatchRecord,
MatchForms incl. a 400,000-char replace "big"), eco-divergence RegexCatchRootingTest.

#### Estimate / risks
Engine 2,500-3,500 LOC + kernel 300. Highest-risk package: semantic fidelity of a new engine, recursion depth,
performance on MatchForms "big" (RegexMatchFormsTest.elm:16).

### A.4. elm/time

#### Native
- `Time.now millisToPosix`: binding task reading the system clock (ms since epoch) each run, resuming with
  `millisToPosix ms` (EKC/time/TimeExports.cpp:209-297). `Time.here ()` / `Time.getZoneName ()`: bindings
  (TimeExports.cpp:251-311). Zone = ctor 0 {offset minutes, []} (eras always empty); ZoneName = `Name String`
  (0) | `Offset Int` (1) (TimeExports.cpp:12-14, 53-78).
- Offset = `tm_gmtoff` of local time now (Linux/macOS) (TimeExports.cpp:80-104). Name: if `TZ` set and
  non-empty it alone decides: strip one ':', a path under `/zoneinfo/` gives the suffix, then accept an
  IANA-shaped id or an existing file under `$TZDIR` or /usr/share/zoneinfo; else empty -> `Offset`
  (TimeExports.cpp:106-160). Without TZ: `/etc/localtime` symlink target after `zoneinfo/`, then first line of
  `/etc/timezone` (TimeExports.cpp:162-206). Pinned: eco-divergence TimeZoneNamePathTzTest.elm:14-16
  (TZ=:/usr/share/zoneinfo/Europe/Paris -> "Name Europe/Paris"), TimeZoneNamePosixTzTest.elm:14-16
  (TZ=CET-1CEST,M3.5.0,M10.5.0/3 -> "Offset 60|120"), elm-time TimeHereTzUtcTest.elm:13 (TZ=UTC0).
- `Time.setInterval` (Elm `Time.setInterval : Float -> Task Never () -> Task x Never`, Time.elm:532-534) is
  exported but builds an `Every` sub (TimeExports.cpp:312-320) and is never reached natively, because the
  C++ manager replaces the Elm `onEffects` that spawns it (Time.elm:507). Time.hpp/Time.cpp are unused
  asserting stubs (EKC/time/Time.hpp:4-8).

#### Java mapping
- `System.currentTimeMillis()` for `now` (same wall clock as native).
- Zone name: port the TZ logic literally (System.getenv("TZ"), Files.isSymbolicLink/readSymbolicLink on
  /etc/localtime, /etc/timezone). Do not rely on `ZoneId.systemDefault()`: the JDK reads TZ at startup with
  its own rules (POSIX rules and unknown ids fall back to GMT/UTC), so the POSIX-rule test would give
  Offset 0. Offset: for a resolved IANA name `ZoneId.of(name).getRules().getOffset(Instant.now())`; for a
  POSIX TZ rule a small parser (std offset, dst name/offset, Mm.w.d/time rules: ~150 LOC); fallback
  `ZoneId.systemDefault()`. Alternative: call out to `date +%z` (avoid: slow, process spawn).
- Timers: the JVM EventLoop already has deadline-ordered timers with holds and `sanitizeDelayMs`
  (JK/platform/EventLoop.java:38-60, 272-312), mirroring TimerService.cpp:26-35.

#### Tests
elm-time 4 (TimeEveryTest 5 ticks then "done", TimeParts, TimePosix, TimeHereTzUtc), elm-kernel-time (C++
unit tests only: ElmKernelTimeTest.cpp 78 + TimeKernelTest.cpp 298 lines), elm-conformance
TimeEveryDuplicateIntervalTest ("same time per round", order A,B,C) and TimeEveryZeroIntervalTest (0,
negative, Inf intervals bounded, still tick), eco-divergence TimeZoneName* (LINUX-ONLY + ENV directives the
JVM runner must honour).

#### Estimate
Kernel 120 + TZ logic 250 (incl. POSIX parser) + manager 180 (section 11) = ~550 LOC. Risk: TZ parity.

### A.5. elm/url
- Native (EKC/url/UrlExports.cpp:1-176): `percentEncode` = `encodeURIComponent` over the UTF-8 of the
  string: keep `A-Za-z0-9-_.!~*'()`, escape every other byte as `%XX` uppercase (UrlExports.cpp:22-34,
  110-124). `percentDecode` = `decodeURIComponent`: `+` kept, `%` + <2 chars or non-hex -> Nothing, decoded
  bytes must be strict UTF-8 (overlong, surrogate, >10FFFF, truncated -> Nothing) (UrlExports.cpp:44-96,
  126-151).
- Java: `URLEncoder`/`URLDecoder` are form-encoding (space<->`+`, encode `*`, decode `+` to space, lenient)
  - wrong. Hand-write ~80 LOC; strict decode via the same UTF-8 decoder as Bytes. Edge: a lone surrogate
  in `percentEncode` - JS throws URIError; native goes through `toStdString` (check its replacement policy
  and copy it).
- Tests: elm-url 3, elm-conformance UrlPercentDecodeInvalidUtf8Test, UrlPercentDecodePlusTest,
  UrlPercentEncodeReservedTest. ~100 LOC, low risk.

### A.6. elm/parser
- Native (EKC/parser/ParserExports.cpp:1-373): offsets in UTF-16 units; row/col: `\n` -> next row col 1,
  any other char incl. a surrogate pair = one column (ParserExports.cpp:6-13). Primitives:
  `isAsciiCode(code, off, s)` (178-187); `isSubChar(pred, off, s)` -> -1 fail / -2 newline / next offset;
  any surrogate unit advances 2 even at the last unit, the Char passed is the decoded pair or the lone unit
  (189-233); `isSubString(t, off, row, col, s)` -> (off'|-1, row, col) with JS's surrogate quirk
  (234-269); `findSubString` naive search, empty target found at `offset` if <= len, position advanced to the
  match end or end of string (271-309); `chompBase10` (311-324); `consumeBase(base, off, s)` and
  `consumeBase16` wrap modulo 2^64 (documented divergence D16, ParserExports.cpp:326-372; pinned
  eco-divergence ParserIntOverflowTest.elm:17-24).
- Java: trivial over `String.charAt`; `long` arithmetic wraps natively. Predicate call via
  `Closure.apply1(pred, ElmChar)` (Char boxed in kernel Object params, jvm-backend.md:41). ~150 LOC.
- Tests: elm-parser 40, elm-conformance ParserLoneLowSurrogate, ParserRopeAlternation, ParserRopeSource,
  ParserSpanKernels (rope/slice forms irrelevant on JVM but cheap). Low risk.

### A.7. elm/http

#### Native kernel (EKC/http/HttpExports.cpp, 1,023 lines)
- Stock arity kept: `emptyBody`, `pair`, `toTask(router, resultToTask, request)`, `expect(type, toBody,
  toValue)`, `mapExpect`, `bytesToBlob`, `toDataView`, `toFormData` (HttpExports.cpp:852-1017). Kernel-private
  shapes: Body ctor 0 empty / 1 pair / 2 form / 3 blob, Expect ctor 0 {type, toBody, toValue}
  (HttpExports.cpp:67-85). Response ctors BadUrl_ 0, Timeout_ 1, NetworkError_ 2, BadStatus_ 3, GoodStatus_ 4
  (HttpExports.cpp:87-101). Request record slots alphabetical, all boxed
  (EKC/http/HttpRequestLayout.hpp:1-53) - same as JVM canonical record order (JK/platform/Effects.java:92-96).
- Flow: `toTask` returns a binding; when stepped it extracts the Request into plain data, parks a
  continuation bundle under a hold, submits to `HttpService` and returns a kill handle
  (HttpExports.cpp:15-23, 761-846). Results come back on the eco thread via an async-source drain
  `httpDrain`, which first delivers queued progress ticks as self-messages `(tracker, progress)` (one
  `Scheduler::drain()` after each), then builds body (Bytes if expect type is "arraybuffer", String
  otherwise), Metadata `{headers, statusCode, statusText, url}` and Response, applies toBody/toValue/
  resultToTask and resumes (httpDrainProgress HttpExports.cpp:467, httpDrain :517). Headers -> elm/core Dict built as a balanced red-black
  tree, last duplicate wins, names lower-cased (HttpExports.cpp:241-300, buildHeadersDict :289, buildMetadata :301; RT/platform/HttpService.cpp headerCb).
  statusText always from an 11-entry reason table when empty (HttpExports.cpp:224-239, 308).
- Body: String/json -> UTF-8; Bytes raw; multipart serialized by the kernel with fixed boundary
  `EcoBoundary7MA4YWxkTrZu0gW` (HttpExports.cpp:657-695); File bodies never occur natively -> "".
  Timeout `Just t` truncated to whole ms (HttpExports.cpp:629, 707). `allowCookiesFromOtherDomains` ignored.
- Tracking/cancel: tracker String -> latest request; a cancel before the binding ran is caught by a spawn
  ticket; reused tracker re-pointed, older request uncancellable (HttpExports.cpp:24-31, 132-160).
  Drop-delivery: a cancelled request's result is discarded, hold released exactly once.

#### Native service (RT/platform/HttpService.cpp, 374 lines)
- One detached worker thread, requests performed serially with libcurl easy handles (HttpService.cpp:36,
  342ff). Options: FOLLOWLOCATION, ACCEPT_ENCODING "" (decode every encoding libcurl has), progress callback
  always on (also the abort hook), TIMEOUT_MS whole transfer, SSL_VERIFYPEER/HOST, CA bundle from
  `caInfo` or env `CURL_CA_BUNDLE`, SUPPRESS_CONNECT_HEADERS, NOSIGNAL (`HttpService::perform`, HttpService.cpp ~200-306).
  Quirks: a GET with a body goes out as POST; POST/PUT/PATCH with empty body send Content-Length: 0;
  non-token method -> BadUrl (`isHttpToken`) (HttpService.hpp:88-117). Error mapping: OPERATION_TIMEDOUT ->
  Timeout; URL_MALFORMAT or UNSUPPORTED_PROTOCOL with no status -> BadUrl; anything else incl. abort ->
  NetworkError (HttpService.cpp:320-336). Headers accumulate across redirects (headerCb comment).
  Abort: `RequestControl` atomic state Queued/Running/AbortRequested/Aborted (HttpService.hpp:68-86).
  Final URL = CURLINFO_EFFECTIVE_URL (HttpService.cpp:306).

#### Java mapping
- `java.net.http.HttpClient` (`sendAsync` with a single-thread executor to keep native's serial order, or
  an explicit worker thread + `send`). Gaps to handle explicitly:
  - Compression: HttpClient never decompresses. Send `Accept-Encoding: gzip, deflate` only if the app did
    not, and inflate with `GZIPInputStream`/`InflaterInputStream`; no brotli/zstd.
  - Timeout: `HttpRequest.timeout` only bounds until response headers; wrap with
    `CompletableFuture.orTimeout`/a deadline on the body subscriber for whole-transfer parity -> Timeout_.
  - Redirects: `Redirect.ALWAYS` (NORMAL refuses https->http, curl follows); HttpClient returns only the final
    response's headers (curl accumulates all - only matters with duplicates).
  - Restricted headers (`Host`, `Connection`, `Content-Length`, `Expect`, `Upgrade`) throw
    IllegalArgumentException unless `-Djdk.httpclient.allowRestrictedHeaders=...`.
  - HTTP/2: force `Version.HTTP_1_1` (default HTTP_2 sends an h2c `Upgrade` on plain http).
  - Invalid method / bad URI / unsupported scheme: `IllegalArgumentException` from the builder or `URI` ->
    BadUrl (HttpInvalidMethodTest.elm:24-26 pins "BadUrl (request url)" for injected/space/empty methods).
  - GET with body: Java can send it as GET; native sends POST - copy native (`method("POST", ...)`).
  - Progress: no callbacks in the JDK; use a counting `BodyPublisher` (wrap `ofByteArray` in a
    Flow.Subscriber relay) for upload and `BodySubscribers` with a counting `Flow.Subscriber<List<ByteBuffer>>`
    for download; total from `Content-Length` (0 -> `Nothing` size).
  - Cancel: `CompletableFuture.cancel(true)` aborts the exchange on JDK >= 16; also keep a state flag like
    RequestControl so a late result is dropped.
  - TLS: `CURL_CA_BUNDLE` PEM -> `CertificateFactory` -> `KeyStore` -> `TrustManagerFactory` ->
    `SSLContext` per client; verifyPeer=false needs a trust-all manager AND hostname verification off, which
    the JDK only offers globally via `-Djdk.internal.httpclient.disableHostnameVerification` (gap; native
    path seems to use verifyPeer=true for elm/http). IP SAN 127.0.0.1 verifies fine in the JDK.
  - Proxies: libcurl honours `http_proxy`/`https_proxy` env; the JDK uses system properties/ProxySelector -
    map env to a ProxySelector if parity matters.
  - Reason phrase: the JDK exposes none; reuse the 11-entry table (same as native in practice).
- Result to eco thread: a `ConcurrentLinkedQueue<Completion>` plus `LockSupport.unpark(ecoThread)`; the
  EventLoop drains it (section 11).

#### Tests
elm-http 28 programs + TestServerConfig.elm. They need eco/system's `System.environmentVariables`
(TestServerConfig.elm reads ECO_TEST_HTTP_URL / ECO_TEST_HTTPS_URL), so the suite is blocked on the eco/system
kernel slice. The server (/work/test/TestHttpServer.hpp, 656 lines: /anything, /status/{n}, /echo-headers
(?dup=1), /bytes/{n}, /slow ~3s, /redirect, /drip, /drip-chunked, /truncate, TLS with throwaway self-signed
cert) runs in the C++ test parent; the JVM runner (test/scripts/run-jvm-e2e.js) would need a standalone
server process and to export ECO_TEST_HTTP(S)_URL and CURL_CA_BUNDLE. Notable: HttpTimeoutTest (/slow),
HttpCancelTest, HttpTrackProgressTest / HttpTrackChunkedTest (progress), HttpsGetTest (CA bundle),
HttpRedirectTest, HttpInvalidMethodTest, HttpNetworkErrorTest, HttpResponseHeadersDictTest (Dict validity
after inserts/removes - the kernel-built tree must be a valid RB tree; reuse Flags.java's Dict builder,
JK/platform/Flags.java:350-365), HttpExpectBytesTest (66051 = sum of /bytes/n?).

#### Estimate / risks
Kernel 600 + manager 250 + service (HttpClient glue, progress, TLS, decompression) 500 + EventLoop async
source 80 = ~1,450 LOC. Risks: exact Timeout vs NetworkError classification, progress tick parity, ordering
of concurrent requests (native is strictly serial), hold accounting on cancel.

### A.8. elm/file
All 13 kernels end the program with "<Elm function> is not supported natively", exit 1
(EKC/NotSupportedNatively.hpp:1-20, `unsupportedNatively`; EKC/file/FileExports.cpp header), except
`makeBytesSafeForInternetExplorer` = identity. Java: ~60 LOC of stubs printing the same text and exiting 1
through the JVM's crash/exit path (exit code 1 as `Debug.todo`, jvm-backend.md:97). No tests found.

### A.9. elm/browser (+Debugger)
- `element`/`document`/`application` return their argument; `getViewportOf`, `setViewportOf`, `getElement`,
  `call` (focus/blur) return a Task failing with `NotFound id` (ctor 0, one boxed field); everything else
  (`load`, `reload`, `pushUrl`, `replaceUrl`, `go`, `getViewport`, `setViewport`, `on`, `decodeEvent`, `doc`,
  `window`, `withWindow`, `rAF`, `now`, `visibilityInfo`) ends with "... is not supported natively"
  (EKC/browser/BrowserExports.cpp:1-140). Debugger: all 7 abort except `unsafeCoerce` = identity
  (BrowserExports.cpp:146-185). Java: ~180 LOC of stubs; zero risk. Manifest: 5 browser+vdom tests excluded.

### A.10. elm/virtual-dom and elm/html

- Native nodes are ordinary Customs in eco/system's `Html.Dom.Node`/`Fact` layout, all fields boxed
  (EKC/virtual-dom/VirtualDomLayout.hpp:1-56): Node ctors Text 0, Element 1 (ns Maybe, tag, facts, kids),
  KeyedElement 2, Mapped 3 (tagger, node); Fact ctors Attribute 0, AttributeNS 1, Property 2 (value a
  Json.Value), Style 3, Event 4 (name, handler, taggers - outermost first).
- `map` builds a Mapped node, `mapAttribute` conses the tagger onto an event's list; `lazyThunk` applies the
  thunk at once (no memoisation); codegen passes `lazyN f a..` as `lazyThunk (lazyApplyN ...)`
  (EKC/virtual-dom/VirtualDomExports.cpp:11-21, 99-205). XSS filters return what virtual-dom 1.0.5's
  production build returns, with JS `\s` semantics for `javascript:` detection
  (EKC/virtual-dom/XssFilters.hpp: isJsSpace U+0009-000D, 0020, 00A0, 1680, 2000-200A, 2028/9, 202F, 205F,
  3000, FEFF; isScriptTag, isOnOrFormAction, isInnerHtmlOrFormAction, isJavaScriptUri,
  isJavaScriptOrHtmlUri).
- HtmlWriter (EKC/virtual-dom/HtmlWriter.cpp, 647 lines) serialises a node to HTML byte-identically with
  eco/system's Elm `Html.Dom.toString` (VDOM_005; HtmlWriter.cpp:1-17): facts organised as the browser would
  apply them, `className` joining, style key camelCase->kebab with vendor prefixes, property reflection with
  JS `String(v)` and truthiness, text escaping `& < > " '`, attribute escaping without `'`, `</` -> `<\/`
  inside style. Only eco/system uses it (system-kernel-cpp/src/eco-system/HttpServer/HttpServer.cpp:338,
  Dom/DomExports.cpp:49) - not needed for elm/* alone.
- JVM today: only `VirtualDom.text` stub returning an opaque TextNode (JK/elm/VirtualDom.java). Port: build
  `eco.runtime.Custom` with the same ctor tags (so eco/system's Elm `Html.Dom` code works once compiled),
  ~250 LOC (+120 XSS). HtmlWriter in Java ~500 LOC only when eco/system's server/Dom kernels are ported (it
  could also be dropped in favour of the Elm serializer, since the JVM has no GC-safety reason for it).
- Tests: elm-html 4 (DebugInternalsTest `<internals>`; HtmlApiCoverageTest builds everything + decoders "ok";
  HtmlLazyTest / LazyThunkTest with `BOXES: 0` - a native-only directive the JVM runner must ignore or the
  runner already handles; JVM_TEST_001 rejects unknown directives).

### A.11. Effect managers in this slice and the Java scheduler

Registration: EKC/EffectManagerRegistry.cpp:13-22 registers Time, Http, Task (in that order) by home string
via `PlatformRuntime::registerManager` ("Time": EKC/time/TimeEffectManager.cpp:396; "Http":
EKC/http/HttpEffectManager.cpp:419). Logic is C++ (closures init/onEffects/onSelfMsg/cmdMap/subMap); the
compiled Elm manager code of the stock packages is not used. JVM equivalent: `Effects.registerManager(home,
Manager)` (JK/platform/Effects.java:59-69), today only TaskManager.

#### Time manager (TimeEffectManager.cpp, 399 lines)
- No commands; `MySub = Every Float (Posix -> msg)` ctor 0 (EKC/time/TimeCtors.hpp; Time.elm:427-428).
  onEffects keeps one entry per distinct interval (-0 folded to +0, NaN skipped), taggers in subscription
  order; a surviving interval keeps its generation and tick chain with taggers/router replaced; a dropped one
  is erased and its pending tick withdrawn (releasing its hold) (TimeEffectManager.cpp:1-30, onEffects :241, subMap :333).
- Each tick: one `Posix` for the current time, apply every tagger, `sendToApp` each, schedule next tick
  `max(1, sanitize(interval))` ms later (TimeEffectManager.cpp:126-129; sanitize = NaN/Inf/>Node max -> 1,
  RT/platform/TimerService.cpp:26-29). subMap composes `mapper . tagger`. State is always `[]`.
- Java: a `TimeManager implements Manager` (~180 LOC) with a `HashMap<Double, Entry>`; ticks via
  `EventLoop.schedule(delay, resume)` / `EventLoop.withdraw(timer)` (JK/platform/EventLoop.java:283-299) - but
  `schedule` parks a *process* Resume; a tick needs a callback timer instead (add a `scheduleCallback(double,
  Runnable)` variant with the same hold accounting), and `sendToApp` through the Router
  (JK/platform/Router.java). Also `Time.now/here/getZoneName` need `Task.binding` bodies (JK/platform/
  Binding.java).

#### Http manager (HttpEffectManager.cpp, 422 lines)
- MyCmd: `Cancel tracker` ctor 0, `Request r` ctor 1; MySub: `MySub tracker toMsg` ctor 0; State = sub list
  (HttpEffectManager.cpp:9-14). onEffects handles commands last-first (PORT_005), spawns each Request's task
  (`Eco_Http_toTaskForSpawn`), cancels by tracker, spawns a bare Task command with result to app
  (HttpEffectManager.cpp:121-143 onEffects, :231 onSelfMsg, :299 cmdMap). onSelfMsg `(tracker, progress)` -> `toMsg progress` for every matching
  sub, last first. cmdMap wraps `expect` via `mapExpect`; subMap composes toMsg.
- Java: `HttpManager implements Manager` (~250 LOC) with `hasCmdMap/hasSubMap = true`
  (JK/platform/Manager.java:25-43).

#### What the Java scheduler must add
1. An async-source mechanism: a thread-safe completion queue drained on the eco thread, and a general hold
   counter. Today `holds` counts only timers and `runEventLoop` returns when `holds == 0 || timers.isEmpty()`
   and otherwise `parkNanos` until the next deadline (JK/platform/EventLoop.java:314-343). Needed: exit only
   when run queue empty AND holds == 0; when idle with holds but no due timer, park until the next deadline
   or indefinitely, and have worker threads `LockSupport.unpark(ecoThread)` after enqueueing.
2. Callback timers (not only process resumes) for Time ticks, with withdraw.
3. `drain()` after each progress self-message (native does `Scheduler::drain()` per tick,
   HttpExports.cpp httpDrainProgress comment) to keep delivery order.
4. Registration of Time and Http managers in `registerCoreManagers` order Time, Http, Task (native order;
   manager order is observable in effect dispatch order).
5. Kill handles: `Binding.start` returns a Runnable kill (Binding.java) - fits Http cancel/kill directly.

### A.12. Summary of LOC estimates and risks

| package | Java LOC | main risk |
|---|---|---|
| json | ~1,700 | JS member order, number grammar, Elm Array/Structural integration |
| bytes | ~500 | strict/generalized UTF-8 (JDK codecs differ), Printer/equality hooks |
| regex | ~2,800-3,800 | new ECMAScript non-u engine; java.util.regex unusable as-is |
| time | ~550 | TZ name/offset parity (POSIX TZ, path TZ) |
| url | ~100 | none (avoid URLEncoder/URLDecoder) |
| http | ~1,450 | HttpClient gaps (timeout, gzip, progress, restricted headers), test infra needs eco/system + server |
| parser | ~150 | none |
| file | ~60 | none |
| browser+debugger | ~180 | none |
| virtual-dom/html | ~370 (+500 HtmlWriter if eco/system) | ctor-layout agreement with eco/system Html.Dom |
| scheduler additions | ~200 | exit rule with async holds, cross-thread wakeups |
Total ~8,000-9,000 Java LOC; regex alone is ~40%.

Runner/infra notes: native-only directives in these suites (`CHECK-MLIR` in DecodeStringNegativeLengthTest,
`BOXES:` in HtmlLazyTest/LazyThunkTest, `LINUX-ONLY`, `ENV:` in TZ tests, `DIVERGENCE:`) must be understood by
run-jvm-e2e.js (it rejects unknown directives, jvm-backend.md:103). C++-only unit tests (JsonKernelTest,
BytesKernelTest, RegexKernelTest, VirtualDomKernelTest in /work/test/kernel/, elm-kernel-time/) have no JVM
counterpart; the JSONTestSuite corpus and RegexKernelTest cases are worth porting as Java self-tests.

# Appendix B: eco/system (detailed notes)


Read-only research, 2026-12-12. Abbreviations used in citations:
- `S/` = `/work/system-kernel-cpp/src/eco-system/` (C++ kernels)
- `E/` = `/work/system-kernel-cpp/src/` (Elm package sources; JS twins under `E/Eco/Kernel/`)
- `T/` = `/work/test/`, `TE/` = `/work/test/eco-system/src/`
- `D/` = `/work/design_docs/theory/`, `J/` = `/work/jvm/kernel/src/eco/kernel/platform/`
LOC = `wc -l` including comments (the C++ is heavily commented, roughly 40-50% comment lines).

### B.0. Headline facts that shape the port

1. The JVM backend today binds only `Elm_Kernel_*` kernels: any other kernel is rejected at
   lowering (`/work/runtime/src/codegen/jvm/JvmSymbols.cpp:133-135`, binding rule
   `eco/kernel/elm/<Mod>` at :141). eco/system needs a second rule `Eco_Kernel_<Home>_<fn>` ->
   e.g. `eco/kernel/system/<Home>.<fn>`, plus `Eco_System_registerManager_<Home with . -> _>`
   (symbol built at `/work/compiler/src/Compiler/GenerateMlir/Functions.elm:422-424`, emitted as
   kernel calls in `@__eco_register_ports`, Functions.elm:205-300; the JVM lowers that preamble like
   any function, `/work/runtime/src/codegen/jvm/JvmLowering.cpp:101-103`). Also
   `Elm_Kernel_Platform_registerFlagsInit` (Functions.elm:413-416), which eco/system programs need
   (flags = Environment, `D/kernels/system-libraries.md:29`).
2. The JVM event loop has no external async sources yet: holds are a bare `int` counting only
   timers (`J/EventLoop.java:63`, :286-299), the loop exits when `holds == 0 || timers.isEmpty()`
   and otherwise `parkNanos` to the next deadline (:329-344). eco/system needs: tokened holds
   (`parkResume`/`acquireHold`/`release`, native `runtime/src/platform/Scheduler.hpp:138-142`,
   `HoldKind {Task, Subscription, Item, Host, Port}` `runtime/src/platform/Liveness.hpp:44`),
   registered async sources (drain + ready, Scheduler.hpp:273), quiescence listeners
   (Scheduler.hpp:207, for `System.onEmptyEventLoop`), and a thread-safe inbox + wake. This is
   shared platform surgery (`eco.kernel.platform`), coordinate with the elm/http and ports slices.
3. Kill handles already exist: `Binding.start(Resume)` returns a `Runnable` kill handle or null
   (`J/Binding.java:10-14`); `Resume.resume(Task)` only enqueues (`J/Resume.java:9-20`).
4. No third-party Java libraries: "plain Java 27 ... no build tool and no third-party library"
   (`/work/jvm/README.md:4-5`; `/work/jvm/CMakeLists.txt:2`), javac runs with
   `-Xlint:all -Werror` (CMakeLists.txt:42). So llhttp, nghttp2 (incl. HPACK), the WebSocket
   codec and the HTTP/1 client must be hand-ported; `sun.misc.Signal` use may trip `-Werror`
   ("internal proprietary API" warning) -> use reflection or verify.
5. eco/system tests are all currently `out` of the JVM manifest: 298 eco-system rows
   (`T/jvm/manifest.tsv`), classes such as "eco/system+time [json-implicit]" (122),
   "eco/system+bytes+time" (92), "+url" (27), "+http" (~30), "+virtual-dom/html" (5). So the port
   also depends on the elm/bytes, elm/time, elm/url, elm/http(+Header types), elm/json
   (implicit) and virtual-dom slices.
6. The JS twins are a full single-threaded event-loop implementation of the same Elm API and pass
   the same suite except `-- SKIP-JS:` cases (16 total, `grep SKIP-JS TE/`): strong evidence a
   one-thread design (eco thread + selector) can be conformant. The Stream JS twin is an explicit
   port of the C++ state machine (`E/Eco/Kernel/Stream.js:1-11`); the WebSocket JS twin ports the
   C++ codec section by section (`E/Eco/Kernel/WebSocket.js:140,291,630,827,2086`); but
   HttpServer.js uses Node `http`/`https`/`http2` (`HttpServer.js:278,859,1160`) and
   ChildProcess.js uses Node `child_process` (require list), so for those the C++ is the model.

### B.1. Module inventory

Kernel homes (14): Bitmap, ChildProcess, Dom, FileSystem, FNV, HttpServer, HttpStream,
SeqDictTrie, Socket (TCP+Unix+UDP; `udp*` live under home Socket, `S/Socket/UdpExports.cpp:26-68`),
Stream, System, Terminal, Tls, WebSocket. Export counts from `S/*/*Exports.cpp` (unique
`Eco_Kernel_*` symbols, typed `_Int/_Float/_Char` variants included):

| Home | # | Exports | C++ LOC (dir) | JS twin LOC | Elm LOC (main modules) |
|---|---|---|---|---|---|
| Bitmap | 2 | index popCount32 | 21 | 18 | 26 |
| FNV | 6 | hash hashed hashed_{Char,Float,Int} value | 129 | 220 | 8+47 (Hash.elm) |
| SeqDictTrie | 1 | remap | 197 | 40 | 20 (+SeqDict 1111) |
| Dom | 3 | fromAttribute fromNode toString | 55 | 143 | 986 (Html/Dom.elm) |
| System | 6 | environment environmentNow exitWithCode getEnvironmentVariables rearmEmptyEventLoop setExitCode | 818 | 172 | 821 |
| Terminal | 4 | getConfiguration isTerminal setStdInRawMode setTitle | 678 | 169 | 340 |
| Stream | 28 | cancelReadable cancelWritable carryAppend carryLine closeWritable compressor custom(+3) decompressor enqueue(+3) identity pipeThrough pipeTo read readChunk stringToUtf8 textDecoder textEncoder utf8ToString write(+3) | 3328 | 2863 | 812+377+106 |
| FileSystem | 37 | access appendFile chmod chown close copyFile currentWorkingDirectory devNull fchmod fchown fdatasync fstat fsync ftruncate futimes homeDirectory link listDirectory makeDirectory makeTempDirectory open readFile readFileStream readFromOffset readLink realpath remove rename stat symlink tmpDirectory truncate unlink utimes writeFile writeFileStream writeFromOffset | 3363 (694 Win32) | 983 | 1499+555+118 |
| ChildProcess | 1 | run (spawn is a manager command) | 1437 | 470 | 660 |
| Socket | 12+5 | accept close closeListener lookup peerCredentials reset setKeepAlive setNoDelay tcpConnect tcpListen unixConnect unixListen; udpBind udpClose udpMembership udpReceive udpSend | 6059 | 1280 | 715+314+198+484+638+245 |
| Tls | 3 | connect info listen | 1603 | 472 | 599 |
| HttpServer | 6 | closeServer createServer createServerWith respond respondHtml takeUpgrade | 4746 (58 Win32) | 1596 | 1178+128+52 |
| HttpStream | 1 | send | 1527 | 839 | 559 |
| WebSocket | 11 | abandon acceptFor close closed dial handshakeKey open openOutgoing ping readUpgrade reject | 7713 | 3168 | 1819+1320+207 |
| Core (shared) | - | (services) | 5296 | 62 (Liveness.js) | - |

The Elm effect modules also reference JS-only kernels (manager bodies run only on JS,
`D/kernels/system-libraries.md:37`): `attach*Listener`, `hold*`, `ChildProcess.spawn`
(grep of `Eco.Kernel.<Home>.*` in `E/`): e.g. Socket uses `attachConnectionListener
attachMessageListener holdConnection holdDatagram`, HttpServer `attachRequestListener
holdRequest`, WebSocket `attachCloseListener attachMessageListener holdClose`, System
`attachEmptyEventLoopListener attachSignalListener`, Terminal `attachResizeListener`,
FileSystem `attachWatchListener`. The JVM consumes the native MLIR, so it should implement the
**native** surface (exports + `Eco_System_registerManager_*`), not these.

#### 1.1 Pure / representation kernels (no IO)
- Bitmap: popcount helpers; compiler normally emits `eco.int.bitmap_index`/`popcount32` ops,
  exports serve function-value uses (`S/Bitmap/BitmapExports.cpp:3-7`). Java: `Long.bitCount`.
- FNV: `FNV.hash`/`Hash.hash` is eco's value hash defined in the runtime
  (`runtime/src/allocator/ValueHash.cpp`, `D/runtime/value-hash.md`), `hashed`/`value` build/read
  `Hash.Hashed` objects (HEAP_089/091) (`S/FNV/FNVExports.cpp:3-13`). Java needs a bit-exact port
  of ValueHash over JVM values (observable: hash returns an Int) and a `Hashed` value class;
  TestHash/HashIdentity tests pin it (19 `Hash*` tests; several `ENV: ECO_HASH_INLINE=0`).
- SeqDictTrie.remap: copies a SeqDict hash trie replacing entries, reading tagged-word or Custom
  slots (`S/SeqDictTrie/SeqDictTrieExports.cpp:3-22`). On the JVM profile tagged words are off,
  so only the Custom form applies; ~60 Java LOC. 14 `Seq*` tests (`ENV: ECO_SEQDICT_VALIDATE=1`).
- Dom: native VirtualDom node == `Html.Dom.Node` layout, so `fromNode`/`fromAttribute` are
  identity; `toString` renders HTML via `VirtualDom::writeHtml` (`S/Dom/DomExports.cpp:3-14`).
  JVM: requires a real VirtualDom port (today `VirtualDom.text` is a stub,
  `D/backend/jvm-backend.md:93`). Also used by `Http.Server` `respondHtml`.

#### 1.2 System (C++ 818; Elm `E/System.elm` 821)
- `environment` = one plain value `((platform, arch, appPath), (argv, startMillis), (stdinId,
  stdoutId, stderrId))`, stdio stream pairs made once per heap and pinned
  (`S/System/System.hpp:12-30`). exitWithCode flushes C stdio and `std::exit`s
  (System.hpp:48-53); setExitCode records the code (:54-56).
- Manager "System" (`S/System/SystemManager.cpp:297`): `MyCmd = Execute (Task Never ())`,
  `MySub = OnEmptyEventLoop | OnSignalInterrupt | OnSignalTerminate` (`E/System.elm:548-562`).
  SIGINT/SIGTERM listeners exist exactly while their list is non-empty; quiescence listener added
  on first OnEmptyEventLoop, never removed; arming is explicit via `rearmEmptyEventLoop`
  (`S/System/SystemManager.cpp:3-14`, `D/kernels/system-libraries.md:107`).

#### 1.3 Terminal (C++ 678)
- getConfiguration = `Maybe (colorDepth, columns, rows)` from `TIOCGWINSZ` and TERM/COLORTERM
  (`S/Terminal/Terminal.cpp:52,64,75`); isTerminal(fd) = isatty; setTitle writes an escape only if
  a tty; raw mode is hand-set termios: `iflag &= ~(BRKINT|ICRNL|INPCK|ISTRIP|IXON)`, `oflag |=
  ONLCR`, `cflag |= CS8`, `lflag &= ~(ECHO|ICANON|IEXTEN|ISIG)`, VMIN 1 VTIME 0
  (Terminal.cpp:132-137); original mode restored on exit and on SIGINT/SIGTERM unless another
  listener exists (`S/Terminal/Terminal.hpp:6-12`).
- Manager "Terminal": `MySub = OnResize ((Int,Int) -> msg)` (`E/Terminal.elm:219-220`); listens
  for SIGWINCH via SignalService while subscribed; no hold (`S/Terminal/TerminalManager.hpp:9-14`).

#### 1.4 Stream (C++ 3328; JS 2863) - the hub every IO module builds on
- A *pair* (writable side + readable side + mover) lives in one eco-thread table; six kinds:
  Identity, Custom (Elm action closure), Codec (C++ engine), ChannelSource, ChannelSink
  (optionally mapped), MappedSource (tagged chunks, read-ahead 1, subscription reader)
  (`S/Stream/StreamTable.hpp:3-28`). Errors are SErr `(Int kind, String reason)` with kinds
  Closed 0 / Cancelled 1 / Locked 2 (StreamTable.hpp:75-79).
- Pipes have no thread: items on the pump driver's work list, WHATWG pipeTo propagation rules
  (`S/Stream/StreamPipe.cpp:3-22`).
- Codecs: zlib gzip/deflate/raw (output chunks <= 64 KiB; fail on trailing data or early flush),
  UTF-16 -> UTF-8 encoder with carried surrogate, WHATWG-lenient UTF-8 decoder dropping a leading
  BOM (`S/Stream/StreamCodec.hpp:3-26`, constants :63-68); zlib input sliced <= 1 GiB
  (`S/Stream/ZlibFeed.hpp:3-8`).
- How other modules hand transports to Elm: `ByteChannel` -> channel source/sink pair
  (`S/Stream/Stream.hpp:3-25`).

#### 1.5 FileSystem (+WatchService) (C++ 3363 incl. 694 Win32; JS 983)
- Almost every kernel is P-mode: copy args to `FsArgs`, park, submit one op to SysWorkPool,
  complete on eco thread; the four directory getters are synchronous
  (`S/FileSystem/FileSystem.hpp:3-12`); FErr `(code, message)` in Node style
  "ENOENT: no such file or directory, open '/x'" (:13-15). Handle ids count up, never reused;
  EBADF for unknown/closing ids; close waits for in-flight ops (:20-26).
- Watch: manager "FileSystem", `MySub = Watch String Bool ((Int, Maybe String) -> msg)`
  (`E/FileSystem.elm:1135-1136`); same (path, recursive) subs share one watch; an active watch
  holds the program; unwatchable path = silent (`S/FileSystem/FileSystemManager.hpp:3-22`).
  WatchService: inotify (or poll when `ECO_SYSTEM_WATCH_POLL`), kinds Changed 0 / Moved 1,
  recursive tree add with re-scan of new dirs, overflow = Moved with no path for every watch,
  watched path gone = Moved no-path then silence (`S/FileSystem/WatchService.hpp:3-30`).

#### 1.6 ChildProcess (C++ 1437 + runtime Spawn)
- `run program args (shell) (cwd) (env, (maxBytes, runDurationMs))` -> collects stdout/stderr on
  a detached collector thread per run (`S/ChildProcess/ChildProcess.cpp:7`, :510-519); runDuration
  expiry sends SIGTERM (:637; ChildProcess.hpp:14-17); output over maxBytes or `Process.kill`
  kills (SIGKILL :552); a killed run fails with exit code -1; RunErr shape `(kind, code, (exit,
  stdout, stderr))` (`S/Core/Core.hpp:13`). Exit waits come from runtime WaitService lane EcoSystem
  (`S/ChildProcess/ChildProcess.hpp:8-11`).
- Manager "ChildProcess": `MyCmd = Spawn spec onInit onExit`, spec `((program,args),
  ((shellKind,customShell),(inheritCwd,cwd)), ((envMode,pairs), runDurationMs, connectionKind))`
  (`E/ChildProcess.elm:572-576`, `S/ChildProcess/ChildProcessManager.hpp:9-24`); connection kinds
  Integrated 0 / External 1 (three pipes -> stream ids) / Ignored 2 (/dev/null) / Detached 3
  (Ignored + new session, no hold) (`E/ChildProcess.elm:356-375,502-503`;
  `S/ChildProcess/ChildProcessManager.cpp:135-172`, `POSIX_SPAWN_SETSID`
  `runtime/src/platform/Spawn.hpp:141`). Spawn never forks (SYS_007, system-libraries.md:97).

#### 1.7 Socket: TCP / Unix / UDP (C++ 6059 + Core reactor/util ~1200; JS 1280)
- Completion modes S/P/R/A (sync, pool, reactor, accept-park) (`S/Socket/Socket.hpp:5-15`).
  Listen = pool job producing `ListenResult`, then `completeListen` on eco thread (:16-19).
- `Conn` = transport (plain or TLS, tracks wantRead/wantWrite) + connection (IoHandler: fd,
  write queue, connect/close/timers) + protocol (`ConnProtocol`, starts as FaceProtocol, can be
  handed off with leftover bytes, `setProtocol`) (`S/Socket/Conn.hpp:3-17`). Demand-driven reads
  (:18-20). Eight per-conn timers (connect, drain, idle, headers, request, heartbeat, pong,
  close-handshake) (Conn.hpp:224-240); `kLowWatermark` 64 KiB, `kFaceDrainMs` 2000 (:244-247).
- FaceProtocol: read face queue, oversize chunk buffering, EOF/err fan-out, write face =
  `Conn::write`, close = shutdownWrite (FIN; TLS close_notify first), late-request rules, graceful
  close when both faces end (`S/Socket/FaceProtocol.hpp:3-25`).
- Listener: credit-driven accept, unlimited mode, max 64 concurrent handshakes, 120 s handshake
  timeout, 100 ms backoff on EMFILE etc., callback mode for HTTP server; ListenerClosed posted
  only after unlink so the port is reusable (`S/Socket/Listener.hpp:3-29,65-69`).
- SocketTables (eco thread): listeners (parked accepts FIFO, held-connection FIFO, close
  tokens), connections (two stream faces), pending connects by token; holds: parked accept,
  close token, pending connect, OpDone each one, listener with onConnection sub one more
  (`subHold`); held connections hold nothing (`S/Socket/SocketTables.hpp:3-30`).
- Manager "Socket": `MySub = OnConnection Int (ConnArg -> msg)`, ConnArg `(connId, (readableId,
  writableId), (localEp, remoteEp))`, endpoint `(kind, text, port)` (`S/Socket/SocketManager.hpp:3-20`,
  `E/Socket.elm:537-538`).
- UDP: UdpHandler on reactor, credit per parked receive / unlimited while subscribed, 64 KiB
  max datagram (larger dropped), held FIFO max 64 (drops oldest), sends ordered, multicast
  membership as commands, subscription hold (`S/Socket/Udp.hpp:3-31`, consts :79,213).
  Manager "Socket.Udp": `OnMessage Int ((Bytes,(String,Int)) -> msg)` (`S/Socket/UdpManager.hpp:3-16`).
- peerCredentials: `SO_PEERCRED` (Linux) / `LOCAL_PEERCRED`+`LOCAL_PEERPID` (macOS)
  (`S/Socket/Conn.cpp:408-419`).

#### 1.8 Tls (C++ 1603; JS 472) - OpenSSL 3
- Connect = pool job builds client config, then hand-off starts the TCP connect with a TLS
  transport factory under the same token; kill semantics per phase (`S/Tls/Tls.hpp:5-15`).
  Payload `(target=(addr,port,timeoutMs), settings=(noDelay,keepAliveSec), tls=(serverName,
  (mode,pem), alpn list))` (Tls.hpp:24-29).
- Verify modes: 0 system CAs (honours `SSL_CERT_FILE`/`SSL_CERT_DIR`, else OpenSSL default paths,
  else a list of bundle paths; shared context), 1 caller PEMs only (`ERR_SSL_NO_CERTIFICATES` if
  none), 2 no verification (`S/Tls/TlsContext.hpp:5-17`). Server ctx: chain+key PEM, server
  ALPN list, first-of-own-list selection, `no_application_protocol` alert unless NoAck fallback
  (:18-24). No TLS 1.3 session tickets (`S/Tls/TlsContext.cpp:366`); TLS >= 1.2, no renegotiation,
  no compression, FIN without close_notify = EOF (TlsContext.cpp:48-51).
- Transport over memory BIOs, flight-at-a-time handshake, <= 64 KiB plaintext per write,
  close_notify then SHUT_WR, "broken" on send failure, error mapping incl. ECONNRESET message
  "Client network socket disconnected before secure TLS connection was established"
  (`S/Tls/TlsTransport.hpp:3-25`). Error codes produced: CERT_HAS_EXPIRED, CERT_NOT_YET_VALID,
  CERT_REVOKED, CERT_VERIFY_FAILED, DEPTH_ZERO_SELF_SIGNED_CERT, SELF_SIGNED_CERT_IN_CHAIN,
  UNABLE_TO_GET_ISSUER_CERT_LOCALLY, UNABLE_TO_VERIFY_LEAF_SIGNATURE, ERR_TLS_CERT_ALTNAME_INVALID,
  ERR_SSL_* (grep `S/Tls/TlsContext.cpp`). `info` returns (version, alpn, cipher).

#### 1.9 HttpServer (C++ 4746; JS 1596 via Node http/http2)
- Kernels: createServer (pool listen, then `httpTablesStartServer`), createServerWith
  `((addr,port),(protocols bits h1=1,h2=2, maxConnections)), tls Maybe (chain,key),
  ((keepAliveMs,headersMs,requestMs),(maxBodySize,maxHeaderSize,maxConcurrentStreams))`
  (`S/HttpServer/HttpServer.hpp:13-31`). Request body is whole `Bytes` (no streaming).
- Http1Protocol: llhttp strict mode, one request in flight per conn, pause/resume for
  pipelining, state machine Idle->Reading->AwaitingElm->..., 64 KiB pipeline buffer, header-size
  431, body 413 before 100-continue, Host validation 400 (`S/HttpServer/Http1.hpp:3-30`, :194-196).
- Http2Protocol (TLS + ALPN "h2" only): nghttp2 server session over memory; manual
  WINDOW_UPDATE, max 8 CONTINUATION, reset-rate limit 1000 burst / 33 per s, 1000 outbound ack
  cap, 32 settings/frame; SETTINGS MAX_CONCURRENT_STREAMS, MAX_HEADER_LIST_SIZE, ENABLE_PUSH 0,
  ENABLE_CONNECT_PROTOCOL 1, INITIAL_WINDOW 64 KiB, NO_RFC7540_PRIORITIES; header-list size rule
  (name+value+32); :authority vs Host 400; CONNECT delivered at end of headers
  (`S/HttpServer/Http2.hpp:3-30`, :144-148).
- HttpTables: reactor<->eco via `HttpEvent` queue (Request, RespondDone, ConnGone,
  ServerClosed); parked requests when unsubscribed (bounded 4x maxBodySize, else 503; 503 on
  close); holds: server holds only while subscribed, delivered request holds until answered or
  upgrade-taken; upgrade tombstones (`S/HttpServer/HttpTables.hpp:3-30`).
- Upgrade hand-over to WebSocket tables (H1: `HoldProtocol` with leftover bytes; H2: extended
  CONNECT stream via `H2Upgrade`/`ServerTunnel`) (`S/HttpServer/HttpUpgrade.cpp:1-25`).
- Manager "Http.Server": `MyCmd = Respond (Task Never ())`, `MySub = OnRequest Int
  (((method,url),(headers,body),(responseKey,flags,upgradeToken)) -> msg)`
  (`E/Http/Server.elm:957-972`; `S/HttpServer/HttpServerManager.hpp:9-20`).
- Node-style listen errors "listen EADDRINUSE: Address already in use 127.0.0.1:8080",
  ERR_SOCKET_BAD_PORT, ENOTFOUND (`S/HttpServer/HttpServerService.hpp:5-12,24-30`).

#### 1.10 HttpStream (C++ 1527 on libcurl; JS 839 on Node http)
- `Http.Stream.send` = request with Bytes or stream body; answers with head while body streams;
  task never fails (outcome number in the success value) (`S/HttpStream/HttpStream.hpp:3-25`).
- One detached thread per transfer driving a curl easy handle in a private multi (abort via
  `curl_multi_wakeup`), upload/download sides as ByteChannels bounded at 4 x 64 KiB, one answering
  event (`S/HttpStream/HttpTransfer.hpp:3-24`). Curl options used: FOLLOWLOCATION, MAXREDIRS,
  REDIR_PROTOCOLS, ACCEPT_ENCODING (auto-decompress), CAINFO, CONNECTTIMEOUT_MS, SSL_VERIFYPEER/
  HOST, SUPPRESS_CONNECT_HEADERS (proxy) (grep `S/HttpStream/HttpTransfer.cpp`). JS twin does the
  proxy CONNECT by hand (`E/Eco/Kernel/HttpStream.js:314-342`) and reads `CURL_CA_BUNDLE` (:366).

#### 1.11 WebSocket (C++ 7713; JS 3168 hand-ported codec)
- Ids: handshake ids (from dial, readUpgrade, Http.Server upgrades) and WebSocket ids (from
  open); only `dial` and `closed` are cancellable (`S/WebSocket/WebSocket.hpp:12-22`).
- WsFrame: incremental decoder (header rules checked before payload, fail codes 1002/1007/1009),
  serializer + masking, strict UTF-8 validator, close payload rules (`S/WebSocket/WsFrame.hpp:3-25`,
  opcodes/codes :54-84).
- WsHandshake (C++ does bytes only; Elm decides meaning): SHA-1 accept, random key, HTTP head
  find/parse/write (max 64 KiB head), DialJob, UpgradeReadProtocol, HoldProtocol (park conn
  between head and Elm decision) (`S/WebSocket/WsHandshake.hpp:3-17`, kMaxHead :64).
  Elm side `E/WebSocket/Internal/Handshake.elm` (1320 LOC) holds all handshake rules: URL parsing,
  header grammar, request/response checks, permessage-deflate negotiation (Handshake.elm:9-40).
- WsCore/WsProtocol: transport-independent state machine via `WsPort`; readable (tag 1 text,
  2 binary; streamed 3/4 + body channel id), writable, fail-the-connection, CloseInfo first-wins;
  backpressure 1 MiB / 1024 msgs read high, 64 KiB write high, 256 KiB fragments, 2 s drain
  (`S/WebSocket/WsProtocol.hpp:3-25,164-174`).
- WsDeflate: raw DEFLATE, sync flush minus `00 00 ff ff`, context takeover on/off, 8-bit window
  deflated as 9 (zlib refuses 8), inflater always 15 bits, 64 KiB inflate steps (bomb guard)
  (`S/WebSocket/WsDeflate.hpp:3-25,45`).
- Http2Client + H2StreamPort: RFC 8441 extended CONNECT over nghttp2 client session when ALPN
  chose h2; check server ENABLE_CONNECT_PROTOCOL, else GOAWAY + redial HTTP/1.1; held stream
  credits window only on consumption (`S/WebSocket/Http2Client.hpp:3-25`, kInitialWindow 64 KiB
  :76; `S/WebSocket/H2StreamPort.hpp:3-20`).
- WsChannel: four channels (read face, write face, body, out-fragment) (`S/WebSocket/WsChannel.hpp:3-20`).
- WsTables: handshakes, websockets (entry outlives end for `closed`; 4096-entry recently-closed
  FIFO for late OnClose delivery), pending dials (`S/WebSocket/WsTables.hpp:3-20`).
- Manager "WebSocket": `OnMessage Int ((Int,String,Bytes) -> msg) | OnClose Int ((Int,String,Bool)
  -> msg)` (`E/WebSocket.elm:1523-1525`); attaches a subscription reader to the readable; close
  delivered after all earlier messages, at most once, held for a later subscriber
  (`S/WebSocket/WsManager.hpp:3-27`).
- Rule: framing rules must agree across targets (SYS_005; system-libraries.md:95,140). A Java
  third codec makes three copies.

#### 1.12 External dependencies (native)
- OpenSSL 3 (TLS, SHA-1/base64/random for WS keys), vendored llhttp 9.2.1
  (`/work/system-kernel-cpp/CMakeLists.txt:142-168`), nghttp2 1.70.0 (:173-194), libcurl, zlib
  (:75-91), libzip (system-libraries.md:154); OS: epoll/kqueue (`S/Core/IoReactor.hpp:39-40`),
  inotify (WatchService.hpp:17), posix_spawn+setsid (Spawn.hpp:36-39,141), self-pipe signals
  (`S/Core/SignalService.hpp:14-22`), termios/ioctl (Terminal.cpp:52,132), SO_PEERCRED.

### B.2. Native concurrency model

- **Rule**: only the eco thread touches the heap; services see POD + tokens
  (`D/runtime/scheduler-and-services.md:182-186`; plan G1 `/work/plans/eco-system-library.md:212`).
  Handle id (resource, table index) vs token (one wait) (system-libraries.md:43).
- **Async body order**: copy args out -> `parkResume` (token + hold) -> hand POD+token to service
  -> return kill handle; drain on eco thread builds result, resumes, releases hold exactly once
  (system-libraries.md:45-52; example `fsPoolSubmit` :56-75). Guards `ECO_SYSTEM_ASYNC_GUARD`/
  `ECO_SYSTEM_BODY_GUARD` turn C++ exceptions into the kernel's error shape (FErr, SErr, RunErr,
  Never) (`S/Core/Core.hpp:10-17`, decls :163-212). Rules G1-G15 (plans/eco-system-library.md:212-226)
  are mostly GC rooting rules that vanish on the JVM (G4-G9, G14-G15); G1, G2, G10, G12, G13 remain.
- **Bindings**: `makeBinding` (sync), `makeAsyncBinding` (parks), raw variants for one Int/Float/Char
  payload (scheduler-and-services.md:288-294; `runtime/src/platform/TaskBinding.hpp:14,26,160`).
- **AsyncSources**: one scheduler async source multiplexing all eco/system drains; drain list
  eco-thread only; ready predicates lock-free (`S/Core/AsyncSources.hpp:3-25`).
- **SysWorkPool**: worker threads (hardware_concurrency-based, `S/Core/SysWorkPool.cpp:70-81`) run
  `work` -> `PoolResult` (no heap refs, compile-time check), `complete` on eco thread; kill:
  `cancel` before start -> handle releases hold, else drain releases and skips resume
  (`S/Core/SysWorkPool.hpp:3-17`).
- **KillHandle**: captures (token, CancelFn) raw; takes pending resume first, then cancel(token)
  decides who releases the hold (`S/Core/KillHandle.cpp:3-14`).
- **ByteChannel / ChannelDrain**: requests read/write/close carry a token, exactly one
  `ChannelResult` each; one process-wide mutex+deque queue with atomic count, drained on eco
  thread, then `Scheduler::drain()` once (`S/Core/ByteChannel.hpp:3-27`, `S/Core/ChannelDrain.cpp:3-10`).
- **FdChannel**: one detached thread per fd (stdio, child pipes, file streams), poll on fd + wake
  pipe, fds 0-2 never closed, refcounted shared state (`S/Core/FdChannel.hpp:3-25`).
- **IoReactor**: one detached thread, epoll+eventfd / kqueue+EVFILT_USER; handlers keyed by
  (slot, generation) not fd; level-triggered, interest starts empty and only while someone waits
  (SYS_004); per-iteration: quiesce check, wait, timers, events, commands; `submit` from any thread
  (`S/Core/IoReactor.hpp:3-40`; system-libraries.md:91). Results back via SocketEvent queue
  (`S/Socket/SocketEvents.hpp:3-20`), HttpEvent queue (HttpTables.hpp:7-14), WsEvent queue
  (WsProtocol.hpp:9-13), ChannelResult queue.
- **SignalService**: refcounted subscriptions per signal, listeners, self-pipe + reader thread,
  `pollReady` drains pipe and pending signals; no holds; disabled in embed mode
  (`S/Core/SignalService.hpp:3-30`).
- **Registry**: eco-thread tables storing encoded heap words, external root scanner, reset on heap
  generation change (`S/Core/Registry.hpp:3-20`). JVM: unnecessary (Java GC sees fields); heap
  reset/generation logic also disappears.
- **Managers** (`Eco_System_registerManager_*`): C++ implementations of the Elm effect managers,
  registered by the compiler-generated preamble only for managers a program uses
  (system-libraries.md:37). Each registers five closures (init, onEffects, onSelfMsg, cmdMap,
  subMap) under the home string (`S/System/SystemManager.cpp:279-300`). They read Elm constructor
  layouts by tag/field index (e.g. `S/Socket/SocketManager.hpp:11-16`). Homes:
  | Home key | Register (file:line) | Commands | Subscriptions |
  |---|---|---|---|
  | "System" | SystemManager.cpp:297 | Execute task | OnEmptyEventLoop, OnSignalInterrupt, OnSignalTerminate |
  | "Terminal" | TerminalManager.cpp:207 | - | OnResize |
  | "FileSystem" | FileSystemManager.cpp:287 | - | Watch path recursive |
  | "ChildProcess" | ChildProcessManager.cpp:337 | Spawn spec onInit onExit | - |
  | "Socket" | SocketManager.cpp:200 | - | OnConnection listenerId |
  | "Socket.Udp" | UdpManager.cpp:195 | - | OnMessage socketId |
  | "Http.Server" | HttpServerManager.cpp:278 | Respond task | OnRequest serverId |
  | "WebSocket" | WsManager.cpp:415 | - | OnMessage wsId, OnClose wsId |
  Handlers must stay synchronous (LIVE_004; scheduler-and-services.md:330,399); deliveries from
  drains send-to-app then drain once per message (G12, plan :223).
- **Holds / exit**: program runs exactly while some wait holds it; sources that merely exist hold
  nothing (listener, bound UDP socket, open server); subscriptions that can deliver hold
  (listener with onConnection, Http server with onRequest, WebSocket with subs, Watch, spawned
  non-detached child); signals/resize subs do not hold; hold released after delivery
  (system-libraries.md:99-107; scheduler-and-services.md:296-304). JS equivalent: ref/unref'd Node
  handles + one keep-alive interval (`E/Eco/Kernel/Liveness.js:4-50`). Pinned by 29 `Live*` tests.

### B.3. Java mapping

#### 3.1 Platform core (shared prerequisite)
- Extend `EventLoop`: `long parkResume(Resume, HoldKind, String site)` with a token->Resume map;
  `acquireHold/release(token)`; `registerAsyncSource(Runnable drain, BooleanSupplier ready)`;
  `addQuiescenceListener(BooleanSupplier)`; a `ConcurrentLinkedQueue<Runnable>`-style inbox of
  **plain-data** completions, with wake = `LockSupport.unpark(ecoThread)` or `Selector.wakeup()`.
  Exit rule: queue empty && holds == 0 && no source ready && no quiescence listener delivered.
  All service threads must be daemon (virtual threads are daemon) and program end must
  `System.exit` explicitly, since a blocked stdin reader thread cannot be interrupted.
- Recommended architecture (mirrors the JS twin, which passes the suite): run the **NIO Selector
  on the eco thread** as the loop's wait primitive (`select(timeoutToNextTimer)`), so sockets,
  TLS (SSLEngine), HTTP/1, HTTP/2, WebSocket protocols run as eco-thread callbacks with no locking;
  everything blocking (files, DNS, process waits, stdio, child pipes, HttpStream, TLS context
  build, SSLEngine delegated tasks optional) runs on virtual/daemon threads that post POD results
  + token to the inbox and `selector.wakeup()`. One-mutator rule holds trivially because protocol
  objects never hold Elm values off the eco thread. Alternative (faithful to native): a separate
  reactor thread with `submit` commands and event queues (port of IoReactor) - more code, more
  ordering surface, only worth it for throughput.
- Errno: Java exceptions carry no errno. Map `NoSuchFileException`->ENOENT,
  `FileAlreadyExistsException`->EEXIST, `DirectoryNotEmptyException`->ENOTEMPTY,
  `NotDirectoryException`->ENOTDIR, `AccessDeniedException`->EACCES (EPERM indistinguishable),
  `NotLinkException`->EINVAL, `FileSystemException.getReason()` strerror text -> reverse map
  (glibc strings; fragile), `ConnectException`->ECONNREFUSED, `UnknownHostException`->ENOTFOUND,
  `BindException`->EADDRINUSE/EADDRNOTAVAIL by message, `SocketTimeoutException`->ETIMEDOUT.
  Native table: `S/Core/ErrnoNames.cpp` (509 LOC).
- Kill handles: `Binding.start` returns the cancel `Runnable` (exists, `J/Binding.java:13`).

#### 3.2 Per module
| Module | Java facility | Not faithful / risk |
|---|---|---|
| Bitmap | `Long.bitCount` | none |
| FNV/Hash | port of `ValueHash.cpp` over JVM value classes + `Hashed` class | must be bit-exact; JVM value classes differ from heap layout (views HEAP_091) |
| SeqDictTrie | Custom-slot branch only | depends on JVM SeqDict repr |
| Dom | needs Java VirtualDom + `writeHtml` port | blocked on html slice |
| System | `System.getenv()`, `System.exit`, `ProcessHandle.current()`, flags init | no C argv: argv[0]/appPath must be synthesized (ArgsTest needs argv0 non-empty, appPath absolute, `TE/ArgsTest.elm:8-10`); `os.name/os.arch` -> Node spellings |
| Signals | `sun.misc.Signal.handle` (INT, TERM, WINCH) returns previous handler for chaining/restore | jdk.unsupported API, `-Werror` warning; JVM's default INT/TERM handler runs shutdown hooks and exits 130/143 instead of dying by signal; embed-mode refusal N/A |
| Terminal | FFM (`java.lang.foreign`, final since 22): `isatty`, `ioctl(TIOCGWINSZ)` (winsize is 4 x u16, request constant differs Linux 0x5413 / macOS 0x40087468), `tcgetattr/tcsetattr` (termios layout differs per OS) **or** `stty -g` / `stty <flags>` / `stty size` subprocess with inherited stdin; restore via shutdown hook | FFM needs `--enable-native-access=ALL-UNNAMED` or JDK prints a warning on stderr (breaks CHECK-NOT on stderr); stty only sees stdin |
| Stream | hand port of StreamTable/Pipe (use the JS twin's structure), `java.util.zip.Deflater/Inflater(nowrap)` + manual gzip header/trailer + CRC32 for incremental multi-member gzip; own UTF-8 encoder/decoder (WHATWG lenient), `CharsetDecoder` not WHATWG-exact | zlib output may differ in version (JDK bundles zlib) only if tests compare compressed bytes |
| stdio channels | `FileInputStream(FileDescriptor.in)` on a daemon platform thread (not `System.in`, which is buffered), `FileOutputStream(FileDescriptor.out/err)` unbuffered | an in-flight stdin read cannot be cancelled (as Windows natively, FdChannel.hpp:27-34) |
| FileSystem | `java.nio.file.Files`, `FileChannel` (positional read/write, `force(true/false)`=fsync/fdatasync, `truncate`), attribute views `unix:*` (ino, dev, nlink, uid, gid, mode, ctime), `Files.setAttribute(p,"unix:uid",n)` for chown, `PosixFilePermissions`, `BasicFileAttributeView.setTimes`, `createLink/createSymbolicLink/readSymbolicLink/toRealPath`, `createTempDirectory`; ops on virtual threads | fd-only ops `fchmod/fchown/futimes/fstat` have no Java fd API -> emulate via the path recorded at open (wrong after rename/unlink); open flags subset (O_NOFOLLOW via LinkOption, O_SYNC/DSYNC ok, no O_NONBLOCK/O_NOCTTY); errno fidelity; special files (`FileSpecialFilesTest` LINUX-ONLY) |
| Watch | `WatchService` (Linux impl is inotify + background thread); register each dir for recursive; single file = watch parent + filter; ENTRY_CREATE/DELETE -> Moved, ENTRY_MODIFY (includes IN_ATTRIB) -> Changed, OVERFLOW -> rescan event, invalid key -> watched path gone | no rename cookies, event coalescing differs; poll mode env switch must be emulated; 6 `FileWatch*` tests pin ordering details (new tree, rename dir, move out) |
| ChildProcess | `ProcessBuilder` (spawns via posix_spawn/vfork on Linux = no heap fork), `.directory`, `.environment()` (inherit/replace/merge), `Redirect.INHERIT` (Integrated), pipes -> `getOutputStream/getInputStream/getErrorStream` on daemon threads (External), `Redirect.DISCARD` + `Redirect.from(/dev/null)` (Ignored), `Process.onExit()` future -> inbox, `ProcessHandle.destroy()` = SIGTERM, `destroyForcibly()` = SIGKILL, timer for runDuration | Detached needs a new session: no Java API -> prefix `setsid` (util-linux, absent on macOS) or FFM `posix_spawn`; exit-by-signal reported by JDK as `128+sig` exit value, so `(exitCode, signal)` is ambiguous for real exits >128; shell kinds via `/bin/sh -c` |
| Socket TCP | `SocketChannel`/`ServerSocketChannel` non-blocking + Selector; `SelectionKey.interestOps` = demand-driven interest; `setOption(TCP_NODELAY)`, `SO_KEEPALIVE` + `jdk.net.ExtendedSocketOptions.TCP_KEEPIDLE/INTERVAL`, `SO_LINGER 0` + close = reset, `shutdownOutput` = FIN, `InetAddress.getAllByName` on a virtual thread for lookup/connect | DNS order/`ENOTFOUND` codes; connect timeout via selector timer; IPv6 scope ids |
| Socket Unix | `UnixDomainSocketAddress` (Java 16+), `StandardProtocolFamily.UNIX`; delete path on close | peerCredentials: `ExtendedSocketOptions.SO_PEERCRED` gives `UnixDomainPrincipal` (user/group names, **no pid**) -> pid not obtainable without fd access (NIO hides fd; `--add-opens` hack or FFM on a raw fd); uid/gid need name->id lookup (`TE/SocketUnixPeerCredentialsTest.elm:12-13` checks pid == self); abstract namespace unsupported |
| UDP | `DatagramChannel` + Selector, `receive` with 65537-byte buffer to detect >64 KiB, `SO_BROADCAST`, `join(group, NetworkInterface)` -> `MembershipKey.drop()` | "leave again" must be synthesized from own membership table (`TE/SocketUdpMulticastTest.elm:10` expects AddressNotAvailable); broadcast-without-flag error text mapping (`TE/SocketUdpBroadcastTest.elm:9`) |
| Tls | `SSLEngine` as the `Transport` (wrap/unwrap state machine, `getDelegatedTask`), `SSLParameters.setApplicationProtocols` (client ALPN), `SSLEngine.setHandshakeApplicationProtocolSelector` (server pick-first-of-own-list + NoAck fallback), `setServerNames(SNIHostName)`, `setEndpointIdentificationAlgorithm("HTTPS")` for name/IP SAN checks, protocols TLSv1.2/1.3; mode 0 = KeyStore built from `SSL_CERT_FILE`/`SSL_CERT_DIR` or OS bundle paths (NOT JDK cacerts), mode 1 = KeyStore of given PEMs, mode 2 = trust-all TM + no endpoint id; PEM parsing by hand (base64 -> `CertificateFactory`, PKCS#8 -> `KeyFactory`; fixtures are PKCS#8 EC, `T/eco-system/scripts/gen-tls-fixtures.sh:33`) | error code mapping from `CertPathValidatorException.BasicReason` / `CertificateExpiredException` / `SunCertPathBuilderException` (tests need Expired, SelfSigned, NameMismatch, IssuerNotTrusted\|LeafNotVerifiable, `TE/SocketTlsVerifyTest.elm:18-23`); cipher names IANA vs OpenSSL; JDK server sends TLS 1.3 NewSessionTickets (native sends none, TlsContext.cpp:366 - reset-on-close risk); close_notify/FIN-as-EOF semantics; renegotiation off via `jdk.tls.rejectClientInitiatedRenegotiation` |
| HttpServer | hand-port Http1 (llhttp-strict request parser: ~600-800 LOC Java) + Http1Protocol + HttpTables + manager + serializer; `com.sun.net.httpserver` is NOT usable (no strict limits/pipelining control/upgrade hand-off, own threads, h1 only) | HTTP/2 server: no JDK server; hand-write frames + HPACK (static/dynamic table, Huffman) + flow control + stream states + the nghttp2 options listed in 1.9; h2spec baseline (native 137/146, JS 133/146, `T/conformance/h2spec-baseline.txt:5`) becomes a new Java baseline |
| HttpStream | either `java.net.http.HttpClient` (streaming via `BodyPublishers.ofInputStream`, `BodyHandlers.ofInputStream`, `Redirect.NORMAL`, `ProxySelector.of` from `https_proxy` env) or a small HTTP/1.1 client on the Java Conn+TLS layer (like the JS twin) | HttpClient: restricted headers (Host, Connection, Content-Length, Expect, Upgrade) unless `jdk.httpclient.allowRestrictedHeaders`; no auto gzip decode (curl ACCEPT_ENCODING); NORMAL redirect never https->http; strict header parsing (`TE/HttpStreamFallbackBodyTest.elm:23` already SKIP-JS for this); proxy env vars not honoured by default (`TE/HttpStreamProxyTest.elm:24-26`) |
| WebSocket | hand-port WsFrame/WsCore/WsProtocol/WsChannel/WsTables/manager (follow the JS twin, which is a section-by-section port); `MessageDigest("SHA-1")`, `Base64`, `SecureRandom`; `Deflater(level, nowrap=true)` + `SYNC_FLUSH`, `Inflater(nowrap)`; `java.net.http.WebSocket` unusable (client only, hides frames, no server) | Java `Deflater` has **no windowBits**: when the peer limits our window (< 15 bits; `TE/WebSocketDeflateMatrixTest.elm` "window bits 8,9") use `Deflater.HUFFMAN_ONLY` (no back-references, valid for any window) or level 0; RFC 8441 h2 client needs the same hand-written H2 engine (JDK HttpClient cannot send extended CONNECT) |

### B.4. Conformance-sensitive tests

#### 4.1 `/work/test/eco-system/src` (320 .elm; process-output mode with `-- CHECK`, `-- EXIT`,
`-- STDIN`, `-- ENV`; stdin /dev/null unless `-- STDIN:`, `T/eco-system/EcoSystemTest.hpp:3-11`)
Test counts by prefix (helpers/fixtures excluded):
- HttpServer 27 (+HttpsServerWebSocket 1, HttpMethodOptions 1): close, connect, endpoint,
  expect/HTTP1.0, Host strict, html, HTTP/2 authority/close/concurrency/limits, json, keep-alive,
  limits, methods, 1xx, pipeline, smuggling, start errors, timeouts, TLS, upgrade declined/unknown,
  WebSocket.
- HttpStream 18 (+TestHelp): 404, bad URL, download, drip, empty Location, fallback body
  (SKIP-JS), headers, kill, method validation, proxy (`ENV https_proxy=${ECO_TEST_PROXY_URL}`),
  redirect, timeout, truncated, upload consumed/error.
- Socket 34: Tcp 13 (accept task, both, close, connect-to-host, echo, held, in-use, IPv6,
  kill-accept, options, refused, reset, timeout SKIP-JS), Tls 10 (ALPN, ALPN empty, bulk, echo,
  info, reset, timeout, trusted corrupt/empty, verify), Udp 7 (+UdpBindNoReactor 1, LINUX-ONLY,
  `ENV ECO_IOR_FAIL_INIT_FOR_TEST=1`), Unix 3 (path errors, peer creds SKIP-JS, basic), plus
  CloseListener, Lookup, Smoke.
- WebSocket ~31: close/order/churn/timeout (`ENV ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST=2000`),
  deflate (+matrix, bomb, streamed), early frame, echo, exit, fragments, framing errors,
  handshake client/server, heartbeat, HTTP/2 client/server/many/streamed, late OnClose, send-stream
  interleave, smoke, streamed (+cancel, memory, utf8), subscription, TLS, URL, UTF-8.
- Live 29 (liveness/exit rule): detached child, run duration, HTTP cancel/kill/tracker, HTTP
  server unanswered/unsubscribed/onRequest/close, upgrade gone/late, listener accept/held/
  subscribed/unsubscribed/killed, resize-only, signal-only (must exit), sleep killed, spawned
  child, stream cancel/read killed, Time.every drop, UDP onMessage/unsubscribed.
- Stream 22 (backpressure, cancel, codecs gzip/multi-member/text, fromList, identity, Int no-box,
  pipes, readLine, readUntilClosed, transforms), FlateNative 1.
- File 18 (copy/move, directory, handle (+stale), links, metadata, read/write, remove, special
  files LINUX-ONLY, special paths, stream (+failure LINUX-ONLY), watch x5, write options).
- Process 14 (kill, kill-exited-run LINUX-ONLY, run concurrent/duration/echo/empty-arg/env-cwd/
  exit-code/huge-duration LINUX-ONLY/init-error/large-output/max-bytes, spawn external/integrated).
- System 7 + OnEmptyEventLoop 9 + Args/Env/EnvVars/EnvironmentStartTime/ExitWithCode/Signal
  Interrupt/Stdin echo/Stdio close/Stderr/Terminal 2.
- Non-IO package tests also in this suite: Seq* 14, Hash*/Hashed* 19, Dynamic 9 (eco/experimental),
  Kv 2, Dom 4, Json 2.
- Helper processes: `sh` (19 uses), `sleep`, `echo`, `printf`, `yes`, `head`, `env`, `cat`,
  `true/false` via ChildProcess; `node` (HttpServerH2Help.elm:387 `h2.js`, WebSocketH2Help.elm:475
  `ws.js`, LiveTestHelp.elm:25, WebSocketExitTest.elm:86) and `curl --http2`
  (`TE/HttpServerH2Help.elm:13,294`). External servers: none on the network; servers are made
  in-process with Http.Server/Socket and the peers are spawned. Proxy test needs
  `ECO_TEST_PROXY_URL`. Test-only env hooks the Java side must honour:
  `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST`, `ECO_IOR_FAIL_INIT_FOR_TEST`, `ECO_SYSTEM_WATCH_POLL`.
- Directive totals over the suite: 1507 CHECK, 249 EXIT, 77 CHECK-NOT, 69 CHECK-NEXT, 19 ENV,
  16 SKIP-JS, 7 STDIN, 5 LINUX-ONLY. A JVM runner needs a `SKIP-JVM` style directive for
  irreducible differences (theory: mark differences in tests, never hide in Elm,
  system-libraries.md:111,137).

#### 4.2 Other suites
- `T/eco-system-core/` (17 files, 8068 LOC): C++ unit tests of Core services, FdChannel, Signal,
  Socket, Tls, Http server, WebSocket, Zlib, Watch, Terminal, HeapReset. Not reusable as code;
  mine them for edge cases (WsFrame/Http1 parsing, zlib slicing ZLIB-01 `S/Stream/ZlibFeed.hpp`).
  Helpers: `T/ChildScenario.hpp:1-16` (self-spawned scenarios via posix_spawn, never fork),
  `T/ChildStdin.hpp:1-15` (stdin /dev/null or pre-filled pipe for E2E children, 64 KiB limit),
  `T/ForkedChild.hpp:1-4` (fork-based crash capture for the `test` binary). Equivalent Java
  harness: the JVM E2E runner (`test/scripts/run-jvm-e2e.js`) must do the STDIN/ENV/UNSETENV and
  process-output CHECK semantics.
- `T/conformance/`: `autobahn.sh` (Autobahn 25.10.1, server via `examples/system/src/WsEchoServer.elm`,
  client via `src/WsAutobahnClient.elm`; local only, downloads PyPy+OpenSSL 1.1.1,
  `T/conformance/autobahn.sh:2-33`), `h2spec.sh` (h2spec 2.6.0 vs baseline, local only,
  `h2spec.sh:2-15`). Variants test compression defaults/takeover/off.
- `T/stress-elm/src/EcoSystem*.elm` (13): FileManySmall, FileStreams, HttpServerHtml/KeepAlive/
  Sequential, ProcessKill/Run, Socket, StreamBackpressure/IdentityRoundTrip/ReadUntilClosed,
  TransformChain, WebSocket.

### B.5. Estimates, work packages, risks

#### 5.1 Java LOC estimate (code + Javadoc, by analogy to C++ minus rooting/Win32 and JS twin size)
| Module | Java LOC | Basis |
|---|---|---|
| Platform extensions (holds/tokens/inbox/sources/quiescence/selector hook) | 500 | EventLoop 345 today |
| system.core (ByteChannel, channel results, pool, errors/errno, kill handles, thread channels, signals) | 1300 | Core 5296 C++, most is rooting/epoll |
| Bitmap, FNV/Hash (+ValueHash port), SeqDictTrie, Dom glue | 600 (+Dom renderer in html slice) | 400 C++ |
| Stream (table, pipes, codecs) | 2600 | 3328 C++ / 2863 JS |
| System + Terminal + managers | 1000 | 1496 C++ |
| FileSystem + Watch + manager | 1700 | 2669 C++ non-Win32 / 983 JS |
| ChildProcess + manager | 800 | 1437 C++ / 470 JS |
| Socket (reactor glue, Conn, Face, Listener, tables, manager, Unix, UDP+manager, lookup) | 3500 | 6059+~1200 C++ / 1280 JS |
| Tls (SSLEngine transport, contexts, PEM, verify/error map, info) | 1300 | 1603 C++ |
| HTTP/1 server (parser, protocol, serializer, tables, manager, upgrade) | 2600 | Http1 1012 + tables 730 + rest |
| HTTP/2 engine shared (frames, HPACK+Huffman, flow control, settings, stream FSM) | 2500 | replaces nghttp2 (C, ~30k LOC) |
| HTTP/2 server protocol | 900 | Http2 1354 C++ |
| HttpStream client | 900 | 1527 C++ / 839 JS |
| WebSocket (frame, deflate, core/protocol, handshake helpers, channels, tables, manager, h2 client + stream port) | 4500 | 7713 C++ / 3168 JS |
| **Total** | **~24,000** | vs ~36,700 C++ incl. comments |

#### 5.2 Work packages (disjoint Java packages)
- **WP1 Core + Stream + System** - `eco.kernel.platform` (EventLoop/holds/inbox extensions, owned
  jointly with the platform slice), `eco.kernel.system.core`, `eco.kernel.system.stream`,
  `eco.kernel.system.sys` (System, Terminal, Signals), managers "System", "Terminal"; lowering
  rule for `Eco_Kernel_*` and `Eco_System_registerManager_*` + flags init (C++ in
  `runtime/src/codegen/jvm/JvmSymbols.cpp`). ~5,400 LOC. Gate: System*, OnEmptyEventLoop*, Stream*,
  Stdin/Stdio/Stderr/Args/Env/Exit/Signal/Terminal, Live{Signal,Resize,Sleep,Stream,TimeEvery}.
  Everything else depends on it; must land first (or its interfaces must be frozen first).
- **WP2 Files + Processes** - `eco.kernel.system.fs`, `eco.kernel.system.process`, managers
  "FileSystem", "ChildProcess". ~2,500. Depends on WP1 (channels, streams). Gate: File*, Process*,
  Live{Spawned,Detached}*.
- **WP3 Net + TLS** - `eco.kernel.system.net` (Selector reactor, Conn/Transport/ConnProtocol,
  FaceProtocol, Listener, SocketTables, UDP), `eco.kernel.system.tls`; managers "Socket",
  "Socket.Udp". ~4,800. Depends on WP1. Gate: Socket*, Live{Listener,Udp}*. Freezes the
  `Conn`/`ConnProtocol`/`Transport` API that WP4/WP5 plug into.
- **WP4 HTTP** - `eco.kernel.system.http` (h1 parser/protocol/tables/manager "Http.Server",
  upgrade hand-off), `eco.kernel.system.h2` (shared HTTP/2 engine + HPACK, server protocol),
  `eco.kernel.system.httpstream`. ~6,900. Depends on WP3 (and WP1). Gate: HttpServer*, HttpStream*,
  Live{Http*}, h2spec baseline.
- **WP5 WebSocket** - `eco.kernel.system.ws` (frame, deflate, core, channels, tables, manager
  "WebSocket", h2 client + stream port). ~4,500. Depends on WP3, on WP4's `h2` engine (client
  side) and on WP4's upgrade interface (`takeUpgrade` -> WS handshake table). Gate: WebSocket*,
  HttpServerWebSocket*, Autobahn.
- **WP6 Data kernels** - `eco.kernel.system.data` (Bitmap, FNV/Hash, SeqDictTrie) + Dom glue.
  ~600. Independent of WP1-5; depends on the JVM runtime's value classes (ValueHash port) and the
  html/virtual-dom slice for Dom. Gate: Seq*, Hash*, Kv*, Dom*.
- Cross-slice prerequisites: elm/bytes (Bytes everywhere), elm/time, elm/url, elm/http (Header
  values used by Http.Stream, `S/HttpStream/HttpStream.hpp:17-21`), elm/json implicit, ports
  infrastructure is not needed.
- Suggested order: WP1 -> (WP2 || WP3 || WP6) -> WP4 -> WP5; WP4 and WP5 can overlap once the h2
  engine API and upgrade interface are agreed.

#### 5.3 Main risks
1. **Platform loop surgery** (holds with tokens, async sources, quiescence, cross-thread wake,
   selector-in-loop) touches the shared scheduler; ordering of deliveries vs native affects
   CHECK-NEXT tests; the JVM already notes timer-ordering deviations (`D/backend/jvm-backend.md:115`
   "Timers" bullet). Using the JS twin's single-thread shape reduces but does not remove this.
2. **HTTP/2 without nghttp2**: HPACK + flow control + nghttp2's protective limits and strict
   checks (h2spec). Shared by server and WS-over-h2 client. Largest single item.
3. **TLS on SSLEngine**: error-code fidelity, CA store source, session tickets, close semantics,
   cipher naming in `info`, ALPN NoAck fallback, SNI/IP literal verification.
4. **No-fd Java APIs**: peer pid, fchmod/fchown/futimes, setsid (Detached), exit-by-signal, termios/
   winsize/isatty (FFM + `--enable-native-access` or stty), signals (`sun.misc.Signal`, javac
   `-Werror`).
5. **Third codec copy** (C++, JS, Java) of WebSocket framing and HTTP parsing: SYS_005 says codecs
   must agree; any fix must now be made three times (system-libraries.md:140).
6. **Exit/liveness**: JVM won't exit with blocked non-daemon threads; stdin reads uncancellable;
   holds must be released exactly once on kill paths (29 Live tests).
7. **Process-wide state & env**: `System.getenv` snapshot (fine, no setenv kernel), argv/appPath
   synthesis, Node-style `platform`/`arch` names.
8. **Upstream slices**: eco/system tests cannot compile for the JVM until elm/bytes, time, url,
   http and (for Dom/respondHtml) virtual-dom/html kernels exist.
9. **Test runner**: the JVM runner must support the eco-system process-output mode and gain a
   SKIP-JVM directive (JVM_TEST_001 says unknown directives are rejected, `D/backend/jvm-backend.md:103`) for the irreducible items
   in 3.2.

# Appendix C: compiler side, ports, effect managers, eco/kernel (detailed notes)


Research notes, 2026-12-12. Read-only. All paths are relative to /work unless absolute.
Evidence MLIR: `/tmp/jvm-plan/self-gen.mlir` (self-build, default config, **stale**: it still calls
`Elm_Kernel_Platform_registerFlagsDecoder` and has `eco.flags_schema`, both retired) and
`/tmp/jvm-plan/mlirtext/<suite>/*.mlir` (**very stale**: no `eco.span.*` at all, `eco.array.get`,
`eco.string.length`, `registerFlagsDecoder`; usable only for kernel-name census, not op census).
Op claims below are therefore made from compiler source, with self-gen as a cross-check.

---------------------------------------------------------------------------------------------------
### A. Compiler switches and intrinsics that affect non-core packages

#### A.0 Where the decisions live
- Switch record and defaults: `compiler/src/Compiler/Config.elm:131-163` (record), `:700-752` (default:
  `bytesFusion.enabled=True` :729, `arrayTemplates` :745, `spanIntrinsics` :746, `hashIntrinsic` :748,
  `hashedSpine` :749, `kernelGcLeaf` :751). Hash tokens: bytesFusion :1360, arrayTemplates :1604,
  spanIntrinsics :1610 (token only when off), hashIntrinsic :1617, hashedSpine :1623, kernelGcLeaf :1641.
- What a call *could* become: `compiler/src/Compiler/IR/Kernel/Intrinsics.elm:211-240`
  (`kernelIntrinsicOn`, keyed on bare home; **prefix not consulted**, so `Eco.Kernel.Bitmap` and
  `Elm.Kernel.Parser` are matched by home only). Homes: Basics, Bitwise, **Bitmap** (:219, eco/system),
  Utils, JsArray, List, Char, String, **Parser** (:237, elm/parser).
- Whether it may be used: `compiler/src/Compiler/GenerateMlir/Expr.elm:1374-1421` (`gateIntrinsic`);
  `spanIntrinsic` list :1431-1491 (Array*, StringSlice/Reverse/Affix/Case/ToInt/Cons, AppendString,
  the five Parser* ops). Everything not listed falls to `_ -> Just intrinsic` (:1418) = **always on**.
- Special kernel call sites (not intrinsics): `Expr.elm:4354-4660` (`generateKernelCall` case on
  `(home, name, args)`): Basics.logBase :4354, Debug.log :4394 (`eco.dbg`), FNV.hashed :4445,
  FNV.hash :4458, FNV.value :4469, Dynamic.from :4515, Dynamic.witnessFor :4524, Debug.toString :4532,
  Bytes.encode :4587, Bytes.decode :4604, VirtualDom.* :4641, else array/string/parser templates
  (`generateArrayTemplate` :8672; JsArray gated by arrayTemplates :8724, String by spanIntrinsics :8744,
  Parser.isSubChar by spanIntrinsics :8798-8801 -> `eco.parser.is_sub_char`).
- Symbol (typed-variant) choice: `compiler/src/Compiler/GenerateMlir/KernelAbi.elm:160-430`
  (`kernelInstanceSymbol`), `selectsByResult` :619-621, argument-selected list :630-641; boxed-ABI
  exceptions `compiler/src/Compiler/IR/Kernel/Abi.elm:71-100` (`suffixSelectingKernels`).
  **No config switch affects typed-variant selection**: every variant below is emitted under the profile.
- eco-jvmc gate: only `Elm_Kernel_*` kernels bind (`runtime/src/codegen/jvm/JvmSymbols.cpp:16,131-144`;
  `Elm_Kernel_<Mod>_<fn>` -> `eco/kernel/elm/<Mod>.<fn>`). `Eco_Kernel_*` and `Eco_System_registerManager_*`
  are rejected at lowering ("kernel @X is not available on the JVM"). Unknown-op hints:
  `runtime/src/codegen/jvm/JvmFunction.cpp:171-200` (`profileHintFor`).

#### A.1 bytesFusion (elm/bytes)
- **Encoder** fusion is gated by `bytesFusion.enabled` (`Expr.elm:3396`); the profile turns it off, so
  `Bytes.Encode.encode` stays `Elm_Kernel_Bytes_encode` (`Expr.elm:4587-4602`), and the encoder ops
  `eco.span.alloc/write/write_scalar/copy/finish`, `eco.bytes.encoder_width`/`encoder_write`
  (call targets `elm_encoder_size`/`elm_encoder_write_into`: `elm-kernel-cpp/src/bytes/BytesExports.cpp:410,416`,
  declared in `runtime/src/codegen/Passes/SpanToLLVM.cpp:247-248`), `eco.string.utf8_encode`/`utf8_width`
  (`BytesFusion/Emit.elm:137-915`) disappear.
- **GAP: decoder fusion is NOT gated by any switch.** `Expr.elm:2980-2981` ("Unlike encoder fusion, this
  is attempted whatever the configuration's `bytesFusion` flag says"); `design_docs/theory/compiler/bytes-fusion.md:91`
  says the same. Two entry points: `tryInlinedDecodeFusion` from every `MonoLet` (`Expr.elm:529`,
  :2984-2988, :3158) and the saturated `Bytes.decode` case (:4604-4620, `resolveDecoderNode` :3283-3285,
  no config read). Neither checks `spanIntrinsics` either. A fused decoder emits
  `eco.span.cursor` (Emit.elm:1173), `eco.span.require` (:1322,1471,1578,1691,1802,2535,2731),
  `eco.span.advance` (:1402), `eco.span.extract` (:1488,1708), `eco.span.read` / `eco.span.read_scalar`
  (:2272-2276), `eco.string.utf8_decode` (:1598,1822), plus `scf.if`/`scf.while` nests and Just/Nothing
  constructs. Self-gen has them (`eco.span.require=16`, `eco.span.read_scalar=1`, `eco.string.utf8_decode=5`).
  eco-jvmc would reject them with the misleading hint "spanIntrinsics=false" (JvmFunction.cpp:181-183).
  **Needed:** a new native-neutral switch (e.g. `bytesFusion.decoders`, default on, token only when off,
  pattern of SPAN_020) checked in `tryDecodeFusionWithBindings` and the :4604 case; or make
  `bytesFusion.enabled=false` also cover decoders behind a hash token (would change native default hash
  unless added as a separate key). Then decoders become `Elm_Kernel_Bytes_decode` + the `read_*` kernels.
- Under the profile the elm/bytes kernel surface the JVM must provide is therefore the whole interpreter:
  self-gen/mlirtext show `Elm_Kernel_Bytes_{decode, decodeFailure, encode, getStringWidth, width,
  read_bytes, read_f32, read_f64, read_i8, read_i16, read_i32, read_string, read_u8, read_u16, read_u32}`
  (mlirtext/elm-bytes census), plus whatever `write_*` the C++ BytesExports exports for the encoder tree.

#### A.2 hashIntrinsic / hashedSpine (eco/system Hash, FNV, HashedDict)
- Off in the profile. Effects: FNV.hashed -> kernel call instead of `eco.hashed.view` construct
  (`Expr.elm:4445-4456`); FNV.hash -> `Eco_Kernel_FNV_hash` instead of `eco.hash` (+`eco.hash.mix/walk/finish`
  emitted by `generateHashOp`, Expr.elm:8357,8403,8545,8628) (:4458-4467); FNV.value -> `Eco_Kernel_FNV_value`
  instead of `eco.hashed.value` (:4469-4513); no `$hashed` workers (`HashedSpine.elm:446-451`, `Expr.elm:4016`).
  Construct-side hash slot attr `eco.hash_slot` (StringSpan.elm:140) only under spanIntrinsics.
- Remaining kernel calls (all `Eco_Kernel_*`, so need a JVM eco/system kernel binding):
  `Eco_Kernel_FNV_hash`, `Eco_Kernel_FNV_value`, `Eco_Kernel_FNV_hashed`,
  `Eco_Kernel_FNV_hashed_{Int,Float,Char}` (KernelAbi.elm:410-411; C++ in system-kernel-cpp FNV).
  `Eco_Kernel_FNV_hashed_*` stores the value raw with its kind; on JVM it is just a boxed field.
- Self-gen default-config op counts showing what the profile removes from a self-build: `eco.hashed.value=802`,
  `eco.hash=181`, `eco.hash.mix=23`, `eco.hash.walk=13`, `eco.hash.finish=11`, `eco.hashed.view=6`.

#### A.3 Bitmap (eco/system HAMT) — **not gated**
- `Bitmap.index` -> `eco.int.bitmap_index`, `Bitmap.popCount32` -> `eco.int.popcount32`
  (`IR/Kernel/Intrinsics.elm:488-498`), admitted unconditionally (`Expr.elm:1418`).
- eco-jvmc lowers `eco.int.popcount32` (`JvmOpsScalar.cpp:210`) but has **no lowering and no hint for
  `eco.int.bitmap_index`** (not in the op list). Self-gen: `eco.int.bitmap_index=130`, `popcount32=2`; the
  eco-system suite: 366. Fix on the JVM side (trivial scalar op): semantics
  `popcount((u32)bitmap & ((1u << (i & 31)) - 1))` (`system-kernel-cpp/src/eco-system/Bitmap/BitmapExports.cpp:14-17`).
  Note the C++ export name mismatch (`Eco_Kernel_Bitmap_popCount` in one header vs `popCount32` in
  BitmapExports.cpp:19); irrelevant while the intrinsic is unconditional.

#### A.4 spanIntrinsics / Parser span intrinsics (elm/parser, String, JsArray)
- Off in the profile: the five `Parser*` intrinsics (`isAsciiCode`, `chompBase10`, `consumeBase`,
  `consumeBase16`, `isSubString`, Intrinsics.elm:731-750, emitted by `GenerateMlir/ParserSpan.elm`) and the
  `isSubChar` template (`Expr.elm:8798-8801`) become ordinary `Elm_Kernel_Parser_*` calls
  (C++ `elm-kernel-cpp/src/parser/ParserExports.cpp`). JVM needs the full elm/parser kernel:
  `isSubString, isSubChar, isAsciiCode, chompBase10, consumeBase, consumeBase16, findSubString`.
- Same switch turns JsArray get/set/length/push/singleton/slice/appendN and String slice/reverse/affix/case/
  toInt/cons and String `++` into kernel calls (already handled for elm/core G1).
- `stringLengthOp` stays on: `eco.span.length` of a String remains (profile.md §2 table).

#### A.5 Json typed variants (elm/json) — not affected by any switch
- `Elm_Kernel_Json_wrap_{Int,Float,Char}` (KernelAbi.elm:274-282), `Json_succeed_{Int,Float,Char}` (:284-291),
  `Json_decodeNull_{Int,Float,Char}` (:293-300), `Json_addEntry_{Int,Float,Char}` (:414-415, selected by the
  entry's type, arg-selected list :638). Self-gen uses `Elm_Kernel_Json_wrap_Int`.
- Self-gen elm/json surface: `addEntry addField decodeField decodeInt decodeString emptyArray emptyObject
  encode encodeNull map2 runOnString succeed wrap wrap_Int`. Workers no longer use Json for flags
  (profile.md §5), so Json is only reached by programs that import it.

#### A.6 eco/kernel and eco/system typed variants (complete list, non-core)
From `KernelAbi.elm:386-425` cross-checked against C++ exports (grep of `*_Int|_Float|_Char` in
elm-kernel-cpp, system-kernel-cpp, eco-kernel-cpp, experimental-kernel-cpp):

| Symbol family | selected by | C++ |
|---|---|---|
| `Elm_Kernel_Json_{wrap,succeed,decodeNull,addEntry}_{Int,Float,Char}` | arg / entry type | elm-kernel-cpp/src/json |
| `Elm_Kernel_Platform_leaf_{Int,Float,Char}` | port payload (KernelAbi.elm:406) | PlatformExports.cpp:142-148 (Java has them: Platform.java:37-47) |
| `Eco_Kernel_Crash_crash_{Int,Float,Char}` | call's result type (:396, `selectsByResult` :619) | eco-kernel-cpp CrashExports.cpp |
| `Eco_Kernel_MVar_put_{Int,Float,Char}` | value arg (:386-393) | eco-kernel-cpp MVarExports.cpp:38-50 |
| `Eco_Kernel_FNV_hashed_{Int,Float,Char}` | value (:410) | system-kernel-cpp FNV |
| `Eco_Kernel_Stream_{write,enqueue}_{Int,Float,Char}` | value, 2nd arg Int id (:418-422) | system-kernel-cpp Stream |
| `Eco_Kernel_Stream_custom_{Int,Float,Char}` | initial state (:425) | system-kernel-cpp Stream |
| `Eco_Kernel_Dynamic_unsafeValue_{Int,Float,Char}` | result type (:402) | experimental-kernel-cpp Dynamic |
| `Eco_Kernel_Dynamic_from_typed[_Int/_Float/_Char]`, `Eco_Kernel_Dynamic_witnessFor_typed` | emitted directly with an extra `i64` type id (Expr.elm:4515-4530) | experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:246-278 |
| (core, for completeness) `Elm_Kernel_Debug_todo_*`, `Debug_toString_typed[_*]`, `Scheduler_{succeed,fail}_*` | | Java already has (Debug.java, Scheduler.java) |

Variant ABI rule: the suffix only changes how the type-variable slot crosses (raw i64/f64/i32); all
other args keep `monoTypeToAbi` (KernelAbi.elm:50-53). On the JVM a `_Int` variant takes `long`, `_Float`
`double`, `_Char` `int`, and must store/return the value boxed (JVM_REP_004). `Crash_crash_*` return the
primitive (never returns).

#### A.7 kernelGcLeaf
- Only adds the `eco.gc_leaf` attribute to kernel declarations (`GenerateMlir/Functions.elm:2118-2119`).
  Off in profile; eco-jvmc knows the attribute name anyway (string in its op list). No kernel change.

#### A.8 VirtualDom lazyN -> lazyThunk; Debug; Html
- `VirtualDom.lazy..lazy8` saturated calls become `Elm_Kernel_VirtualDom_lazyThunk thunk` where thunk is a
  generated one-`()`-param PAP capturing `[f, a1..an]` (`Expr.elm:4641-4652`, `lazyArity` :4937-4955,
  `generateLazyThunk` :4957-5075, home "VirtualDom", name "lazyThunk" :5071-5072). **No switch**; JVM
  VirtualDom.java has only `text`, so any elm/html program needs `lazyThunk` and the rest of the
  VirtualDom kernel (node, attribute, style, on, map, keyedNode, ...) for headless `Html` output.
- `Debug.log` -> `eco.dbg` op (lowered already); `Debug.toString` -> `Elm_Kernel_Debug_toString_typed[_*]`
  with an `i64` type id (`Expr.elm:4532-4585`); a closure value uses 1-arg `Elm_Kernel_Debug_toString`.
- `Basics.logBase` special case (:4354) is core.

#### A.9 What eco-jvmc would see for non-core programs under the current profile (source-derived)
| package | ops still emitted that eco-jvmc rejects | kernels beyond elm/core |
|---|---|---|
| elm/bytes | decoder fusion: `eco.span.{cursor,require,advance,extract,read,read_scalar}`, `eco.string.utf8_decode` (**no switch**) | `Elm_Kernel_Bytes_*` (A.1) |
| elm/json | none known | `Elm_Kernel_Json_*` + `_Int/_Float/_Char` variants (A.5) |
| elm/parser | none (spanIntrinsics off) | `Elm_Kernel_Parser_*` |
| elm/regex | none | `Elm_Kernel_Regex_{fromStringWith,never,infinity,contains,findAtMost,replaceAtMost,splitAtMost}` (self-gen uses findAtMost, fromStringWith, never) |
| elm/time, elm/http | none | `Elm_Kernel_Time_{now,here,getZoneName,setInterval}`, `Elm_Kernel_Http_*`, and the Time/Http managers (C) |
| eco/system | `eco.int.bitmap_index` (**no switch**, no JVM lowering) | all `Eco_Kernel_*` (rejected by JvmSymbols.cpp:133-135) and `Eco_System_registerManager_*` in `@__eco_register_ports` |
| eco/kernel | none | `Eco_Kernel_{Crash,MVar,Hash,GC,NativeDriver}_*` |
| elm/html | none | `Elm_Kernel_VirtualDom_*` incl. `lazyThunk` |

JVM binding decision needed: `Eco_Kernel_<Home>_<fn>` -> e.g. `eco/kernel/eco/<Home>.<fn>` (separate
package from `eco/kernel/elm`, because homes `File`, `Http`, `Process` collide between Elm and Eco prefixes:
`design_docs/theory/kernels/kernels.md:119-132`), and `Eco_System_registerManager_<H>` ->
`eco/kernel/system/Managers.register_<H>` (or similar). Extend JvmSymbols.cpp:131-144 accordingly.

---------------------------------------------------------------------------------------------------
### B. Ports and flags natively, and what the JVM lacks

#### B.1 Compiler side
- A port node holds only its type; "native ports carry Elm values, with no encoder or decoder"
  (`compiler/src/Compiler/LocalOpt/Typed/Module.elm:25-26`, `addPort` :373-393). Its body is generated like a
  define (`GenerateMlir/Functions.elm:630-634`) and calls `Elm_Kernel_Platform_leaf(name, value)` — the
  `_Int/_Float/_Char` variant when the payload is a primitive (`KernelAbi.elm:406-407`;
  `test/eco-elm/src/PortLeafRawFloatCharTest.elm` CHECK-MLIR pins `leaf_Float` `(!eco.value, f64)` and
  `leaf_Char` `(!eco.value, i32)`).
- `@__eco_register_ports` (`Functions.elm:207-228` doc, `generateRegisterPorts` :229-300): in order
  (1) one `Eco_System_registerManager_<Home>` per eco/system manager reached (`Set` order; symbol
  `ecoSystemRegisterManagerSymbol` :422-424, recorded by `recordEcoSystemManager` :432-438 from
  `MonoManagerLeaf`, :623-628); (2) `Elm_Kernel_Platform_registerFlagsType(i64 typeId)` if flags;
  (3) `Elm_Kernel_Platform_registerFlagsInit(closure)` for an eco/system Environment program
  (`System.environmentInit`, PORT_007); (4) per port `Elm_Kernel_Platform_registerIncomingPort(name, i64)`
  / `registerOutgoingPort(name, i64)`. `@main` calls it first and carries `eco.flags_type` (Functions.elm:195-204).
- The type id names an entry in the program's `eco.type_table`; the JVM already transcribes the table
  (`JvmTypeTable.cpp`) and Flags.java builds values from it.

#### B.2 Runtime side
- Kernel entry points: `elm-kernel-cpp/src/core/PlatformExports.cpp:155-175` -> `PortRuntime::registerIncoming/
  registerOutgoing` (`runtime/src/platform/PortRuntime.cpp:406-408`), `setFlagsType`, `setFlagsInit`.
- A port is an effect manager keyed by its bare name (`PortRuntime.cpp:380-404`: collision with an existing
  manager or a duplicate name -> `portCrash`). Manager closures (`buildPortManager`, PortRuntime.cpp:210-245):
  init -> state `[]`; incoming `onEffects` stores the composed taggers as the port's subscriptions
  (`setIncomingSubs`); outgoing `onEffects` delivers each command's value to subscribers
  (`deliverOutgoing`, PortRuntime.hpp:176-179); outgoing `cmdMap` is identity and `cmdMapIsIdentity=true`
  so a raw Int/Float/Char command is gathered raw (PORT_002); incoming `subMap` = `composeTaggers(f,g)`.
- Incoming sends from a host (any thread) are queued with a hold and drained on the eco thread by an async
  source (`PortRuntime.cpp:319-320`, `drainPendingSends` :524): copy into heap, apply every subscribed tagger,
  `sendToApp`. A send made inside a subscriber callback is queued too and handled after the current drain
  (scheduler-and-services.md "Ports and embedding", last paragraphs).
- Values cross **typed, not JSON**: host reads with cursors (`eco_value_*`), builds with builders
  (`eco_begin_*`, `eco_put_*`), type-checked against the port's type id; Bytes/Char/Dict/Set/custom allowed
  (scheduler-and-services.md ports section; replaced JSON on 2026-12-07/08, `plans/native-port-values.md`).
  C host API: `runtime/src/platform/eco_port_api.inc` (compiled weak in PortRuntime.cpp, strong in
  eco_embed.cpp): `eco_port_get/type/kind/subscribe_value/send_value/send_builder/send_buffer/emit`,
  `eco_last_error` (send result 0 queued, 2 rejected).
- Before the first subscriber, outgoing payloads are kept off-heap and flushed on subscribe; host callbacks
  run through `callHostWithBoundary` (PortRuntime.hpp:310) — GC-specific, no JVM equivalent needed.

#### B.3 How the E2E tests drive ports
- JIT harness: `test/ElmE2ETestBase.hpp:784-806` `portEchoBounce` subscribed to `echoOut` by
  `installPortEchoBounce` (:996-1010, before any program registers, on a placeholder entry). Each outgoing
  value is sent to `echoIn`: as-is when both ports have the same type id; otherwise converted through JSON
  (`ecojson::toJson` then `fromJson(want, ..., {"echoIn"})`, test/support/EcoJsonDriver.hpp); on refusal prints
  the error and `exit(1)`. Also installs `directharness::install()` (direct-builder hosts), a no-CFI host and
  the `emitOut` emit harness (`emit_harness::onRequest`, used only by `eco-divergence/PortBytesEmitTest`).
- Flags: `-- FLAGS: <json>` (`extractFlagsDirective`, ElmE2ETestBase.hpp:1014-1034) -> flags producer
  (`produceFlags`, :814, installed :832) builds by type with the JSON driver; refusal -> stderr + exit 1.
- AOT: `test/aot_port_host.cpp` dlopens the program `.so`, re-implements the same echo with the embed API,
  flags from `ECO_AOT_FLAGS_JSON`, stops on the idle hook (file header :1-24). `test/TestPort.hpp` is
  **unrelated** (a free TCP port for socket tests, `ECO_TEST_PORT`).
- The 29 tests out with "worker with ports" (`test/jvm/manifest.tsv`): 27 use exactly `echoOut`/`echoIn`
  (types Int, Float, Char, String, Bool, Unit, Maybe Int, Maybe record, List Int, List record DAG, Tuple2/3,
  Array String, nested, alias, Dict/Set record); `eco-elm/PortLeafRawFloatCharTest` adds outgoing `charOut`
  with no subscriber; `elm/OutgoingPortTuple3Test` and `elm-conformance/OutgoingPortTuple3Test` have only an
  outgoing `out3` and check `"sent"` (no subscriber needed). Directives in that set: CHECK 164, CHECK-NOT 2,
  CHECK-MLIR 3, DIVERGENCE 10, ENV 4, EXIT 1, FLAGS 1 (`WorkerIntModelTest`: `-- FLAGS: 10`, SKIP-AOT).
  Error path: `elm-bugs/CoreIssue1043PortErrorObjectObjectTest` (echoOut Int, echoIn String) expects
  `-- EXIT: 1` and stderr `Trying to send an unexpected type of value through port \`echoIn\`` + `1337`.
  Ordering: `elm/CmdBatchOrderTest` pins port delivery `[5,4,3,2,1]` and Task order `[3,2,1]`.

#### B.4 Java today
- `jvm/kernel/src/eco/kernel/elm/Platform.java:22-86`: batch, map, leaf(+_Int/_Float/_Char), worker,
  sendToApp, sendToSelf, registerFlagsType, registerFlagsInit. **No `registerIncomingPort` /
  `registerOutgoingPort`**; the preamble lowers anyway and fails at link time when run
  (`JvmLowering.cpp:101-103`).
- `Flags.java:51-78`: flags from `-Deco.flags` / `-Deco.flags.file`, built by type with the driver rules
  (Array, Json.Value, Bytes, Dynamic refused).
- `EcoMain.java`: entry thread, `eco.stack.mb`, exit code; no port host.

#### B.5 What a JVM port runtime needs (minimal for the 29 tests)
1. `Platform.registerIncomingPort(Object name, long typeId)` / `registerOutgoingPort(...)` -> a Java
   `PortRuntime`: registry by name (crash on duplicate or manager-name collision, same text as
   PortRuntime.cpp:380-397), a `Manager` per port (B.2 semantics: outgoing `hasCmdMap`=identity; incoming
   `subMap`=compose; incoming onEffects stores the tagger list; outgoing onEffects calls each subscriber
   synchronously in gathered order).
2. A send queue drained by `EventLoop` as an async source (applies every tagger, `Effects.sendToApp`), with a
   hold per queued item; a send from inside a subscriber is queued, not delivered inline.
3. A test host selected by a system property (e.g. `-Deco.port.host=echo`): subscribe `echoOut` -> send to
   `echoIn`; same type id -> pass the value; different -> JSON round trip with the JVM flags/JSON builder
   and the JS-target error text, exit 1 (CoreIssue1043). The value is an immutable Java object, so "keeping"
   it is free (no snapshot space).
4. Port value representation: just the Elm object; the type id is only needed for the mismatch check and the
   JSON fallback (reuse `Flags` value builder; add a value->JSON printer by type table).
5. Ordering parity (see C.4): native dispatch iterates an `unordered_map` of managers; Java uses insertion order.

---------------------------------------------------------------------------------------------------
### C. Effect managers

#### C.1 Every native manager (all C++), with home strings
| home | registered by | file |
|---|---|---|
| `Task` | `eco_register_task_effect_manager` | `elm-kernel-cpp/src/core/TaskEffectManager.cpp:191-211` |
| `Time` | `eco_register_time_effect_manager` | `elm-kernel-cpp/src/time/TimeEffectManager.cpp:372-396` |
| `Http` | `eco_register_http_effect_manager` | `elm-kernel-cpp/src/http/HttpEffectManager.cpp:419` |
| (the three above) | `eco_register_all_effect_managers` at eco-thread start | `elm-kernel-cpp/src/EffectManagerRegistry.cpp`; called from `runtime/src/codegen/eco_entry.cpp:112`, `ecoc.cpp:441`, `EcoRunner.cpp:270` |
| `System` | `Eco_System_registerManager_System` | `system-kernel-cpp/src/eco-system/System/SystemManager.cpp:292,297` |
| `FileSystem` | `..._FileSystem` | `FileSystem/FileSystemManager.cpp:282,287` |
| `Terminal` | `..._Terminal` | `Terminal/TerminalManager.cpp:202,207` |
| `Socket` | `..._Socket` | `Socket/SocketManager.cpp:195,200` |
| `Socket.Udp` | `..._Socket_Udp` | `Socket/UdpManager.cpp:190,195` |
| `WebSocket` | `..._WebSocket` | `WebSocket/WsManager.cpp:410,415` |
| `Http.Server` | `..._Http_Server` | `HttpServer/HttpServerManager.cpp:269,278` |
| `ChildProcess` | `..._ChildProcess` | `ChildProcess/ChildProcessManager.cpp:332,337` |
| `<port name>` | `PortRuntime::registerPort` | `runtime/src/platform/PortRuntime.cpp:404` |
No native manager exists for `Browser.Events` although `Visibility.managerUses` lists it
(`compiler/src/Compiler/IR/Kernel/Visibility.elm:526-540`).

#### C.2 Does eco compile the Elm `effect module` code? **No — every manager is C++.**
- The typed optimizer emits a `Manager` node for an effect module; monomorphization turns it into
  `Mono.MonoManagerLeaf home monoType` (`compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm:4113-4114`),
  and codegen emits only the `command`/`subscription` leaf function: `Elm_Kernel_Platform_leaf("<Home>", arg0)`
  (`GenerateMlir/Functions.elm:1940-1990`, `generateManagerLeaf`). The Elm `init`/`onEffects`/`onSelfMsg`/
  `cmdMap`/`subMap` of elm/core Task, elm/time, elm/http and eco/system modules are never demanded and never
  compiled. The C++ managers read `MyCmd`/`MySub`/`Posix`/`Request`/`Event` by known layout, which is why
  those types are pinned against representation changes (`Visibility.managerUses`, :526-540; the
  manager reads by kernel layout — on the JVM: by Java `Custom` ctor tag and field index).
  `design_docs/theory/kernels/system-libraries.md:37` states it for eco/system.
- Consequence for the JVM: each manager must be hand-ported to Java as a `Manager` (Manager.java:12-43);
  there is no "compile the Elm manager" shortcut unless the compiler is changed to emit the effect
  module's functions and a registration (a large, native-affecting change).

#### C.3 Native dispatch path
- Table: `PlatformRuntime::registerManager` (PlatformRuntime.cpp:219); `ManagerInfo` = init, onEffects,
  onSelfMsg, cmdMap, subMap, cmdMapIsIdentity (PlatformRuntime.hpp:81-90); maps are
  `std::unordered_map<std::string, ...>` (`managers_` :280, `managerStates_` :290, `effectsScratch_` :303).
- `initWorker` (PlatformRuntime.cpp:873-): flags, init, sendToApp closure, `setupEffects` (:228-): per manager
  spawn a self-process whose root is `Receive(onSelfMsg)`, build router `Custom(CTOR_Router){sendToApp,
  selfProcId:Int}`, `registerSelfProcess(id, handleSelfMsg)` (Scheduler.cpp:161-165), run init (a Task or a
  0-arity closure producing one), drain, read state by id.
- Dispatch (PlatformRuntime.cpp:402-480): gather cmd bag then sub bag into per-home lists (`gatherEffects` :482),
  then for **every** manager (even with empty lists) call `onEffects(router, cmds, subs, state)`, spawn,
  `keepResultOnFinish`, drain, `takeFinishedProcess`, read the Succeed value as new state.
- Self-messages: `sendToSelf` (:669) enqueues to the self-process mailbox; in the stepper a `Receive` whose
  process id has a registered handler calls `handleSelfMsg(home,msg)` instead of the Receive callback
  (`Scheduler.cpp:1096-1112`), which runs onSelfMsg, spawns, drains, stores state (PlatformRuntime.cpp:693-).
- Scheduler knows nothing else about managers; it dispatches only through the self-process handler table.

#### C.4 Java today and what must be added
- `jvm/kernel/src/eco/kernel/platform/Effects.java`: `LinkedHashMap` manager table (:46), `registerManager` (:60),
  `registerCoreManagers` registers **only `Task`** (:64-70, `TaskManager.java:14-16`), `initWorker` (:96-124),
  `setupEffects` (:136-), `dispatchEffects` (:179-205, every manager, spawn+drain, read Succeed state),
  gather (:213-), `sendToApp` (:278), `sendToSelf` (:283), `handleSelfMsg` (:292). `EventLoop.java`: run queue,
  self-process handlers (:107), timers + `holds` counter (:63, `schedule` :286, `withdraw` :295,
  `fireDueTimers` :302, `runEventLoop` :328-344, exits when no queue and no hold).
- Missing pieces:
  1. **Generic park/resume with named holds** (`parkResume`/`takePendingResume`/`releaseHold`, used by MVar,
     Http, eco/system) — today only timers take holds. Add a token table + hold kinds, and an
     `registerAsyncSource(drain, ready)` hook in `runEventLoop` with a blocking wait (condition variable
     instead of `parkNanos` only) so worker threads (HTTP, process wait, file watch, port sends) can wake it.
  2. **Time manager** (`Time.every`): port TimeEffectManager.cpp semantics: one entry per interval with
     taggers+router+generation; each tick parked on a timer, delay `max(1, interval)` ms, builds one `Posix`,
     applies every tagger, `sendToApp`, schedules next; dropped interval withdraws its timer.
     Plus `Elm_Kernel_Time_now/here/getZoneName`.
  3. **Http manager** + HttpService worker (plain data across threads; progress subscriptions via self
     messages/`Http.track`), elm/http kernels.
  4. **Port managers** (B.5).
  5. **eco/system managers** (8 homes, C.1) and `Eco_System_registerManager_*` binding.
  6. **Dispatch order parity**: native iterates `unordered_map` (libstdc++ hash order of the home strings),
     Java iterates registration order. With one manager (Task) it is moot; with Task+ports+Time order of
     `onEffects` calls can change Debug.log interleaving. Either reproduce the libstdc++ bucket order
     (fragile) or prove/declare order-independence per test (CmdBatchOrderTest orders within one manager
     only). Also `setupEffects` init order follows the same map.
  7. Sending during dispatch must only enqueue (native: "a delivery that happens during dispatch only adds
     to the queue"), already modelled by `effectsQueue` (Effects.java:47-48).

---------------------------------------------------------------------------------------------------
### D. eco/kernel (the compiler's private IO) and the self-build kernel set

#### D.1 Package and kernels
`eco-kernel-cpp/elm.json`: package `eco/kernel` 1.0.0, modules `Eco.Crash, Eco.GC, Eco.Hash, Eco.IO.Error,
Eco.MVar, Eco.NativeDriver`; deps elm/core, json, bytes, time. All file/console/process/HTTP IO moved to
eco/system (kernels.md:79 still describes the older wider eco/kernel; it is stale). C exports:
`eco-kernel-cpp/src/eco-kernel/KernelExports.h` (extern "C" block from :76):
- `Eco_Kernel_Crash_crash(HPtr) -> HPtr` and `_Int/_Float/_Char`. Prints `Eco crash: <msg>` + backtrace to
  stderr, `eco_terminate_process(1)` (Crash.cpp; `Eco/Crash.elm:16-18 crash : String -> a`).
- `Eco_Kernel_GC_minorGC()`, `Eco_Kernel_GC_majorGC()` -> `Task Never String`: a Binding that runs
  `Allocator::collectMinor` / `collectMajorAndRelease` (incl. `malloc_trim`, Allocator.cpp:1400) and
  succeeds with a JSON report (25 fields: kind, collected, totalNs, gcNs, sweepNs, shrinkNs, discardNs, trimNs,
  rssBefore/AfterDiscard/After, oldInUse*, oldPending*, oldHighWater, liveAfterMark, releasedBytes,
  shrinkReleasedBytes, discardedBytes, nurseryCommitted, minorCount, majorCount, majorsRun, trimResult)
  (GC.cpp toJson; `Eco/GC.elm:65-136` decodes with a `zero` fallback). Used by `Builder/GcPoints.elm:42-60`
  (`preLink`, report line `[gc-report] v=1 ...` only when `gc.report`).
- `Eco_Kernel_Hash_stringWithSeed(i64 seed, HPtr str) -> i64`: narrow hash over UTF-16 code units,
  `h0 = ((seed % 2^26)+2^26) % 2^26; h = (h*33 + (c mod 2^26) + 7) mod 2^26`, result in [0,2^26)
  (Hash.hpp header, Hash.cpp:`mix`, `kBase=67108864`). Used by `Builder/File.elm:331-333` (seeds 23, 7919) and
  `Eco.Hash.string` (seed 23). Must be bit-exact (cache keys/JS twin).
  `Eco_Kernel_Hash_string64(i64 seed, HPtr str) -> i64`: 64-bit FNV-1a over UTF-16 code units from
  `0xcbf29ce484222325 ^ seed`, prime `1099511628211`, wrapped to signed. Java: iterate `String.charAt`.
- `Eco_Kernel_MVar_new() -> Task x Int` (Binding, `MVarExports.cpp:24-29`); `read/take(u64 id)`,
  `put(u64 id, HPtr)`, `put_{Int,Float,Char}`, `drop(u64 id)` -> Binding Tasks (`MVar.hpp` semantics):
  ids from 1, never reused; empty read/take or full put **parks the fiber** (`parkResume(resume,
  HoldKind::Task, "MVar.wait")`, MVar.cpp:201,234,268) on three FIFO queues (readers all woken with the next
  value; first taker consumes; putters wait until a take empties it, then put and resume with ()); a put
  wakes all readers then the first taker (stays full only with no taker); wake = `takePendingResume` +
  `callClosure1(resume, succeed v)` + release hold (MVar.cpp:99-115). Unknown id: read/take/put fail with
  `(0, "", "MVar not found: <id>")` -> `IOError`; drop of unknown id succeeds; drop discards parked
  fibers and releases their holds. Values stored raw with kind (no boxing). The Elm encoder/decoder args
  are ignored (`Eco/MVar.elm:47-90`). Each Task performs its action each time it is run.
  `Eco_Kernel_MVar_register_gc_roots`, `Eco_Kernel_register_all_gc_roots` are GC-root plumbing (no JVM need).
- `Eco_Kernel_NativeDriver_lowerAndLink(i64 opt, i64 split, i64 par, HPtr mlirPath, HPtr outPath,
  HPtr rootModule) -> Task String ()` and `lowerAndLinkBytes(HPtr bytes, HPtr outPath)` (NativeDriver.cpp):
  a Binding that calls `eco_native_lower_and_link(...)` / `_bytes` **in-process on the eco thread**
  (`runtime/src/codegen/EcoNativeDriver.cpp:1486,1502`; contract `EcoNativeAPI.h`); weak stubs return -1
  (`eco_native_stub.cpp:20,30`) -> Task fails `"...lowering/linking failed (rc=-1)"`. The link runs the
  bundled `ld.lld` (native-drivers.md "The link"). Caller: `Terminal/Make.elm:587` after writing the MLIR to a
  temp file and `GcPoints.preLink`.

#### D.2 Packages the compiler depends on (eco build)
`compiler/cmake/bootstrap/build-kernel/elm.json`: eco/kernel, **eco/system**, elm/{bytes,core,http,json,regex,
time,url}, folkertdev/elm-flate, the-sett/elm-mlir, ... indirect elm/{file,parser,random,virtual-dom}.
(`compiler/elm.json` is the stock-Elm Stage-1 view; `src-stage1/` holds stubs of eco/system/eco/kernel
modules, and `src-stage1/kernels.json` lists every wrapped kernel: eco/kernel Crash, GC{major,minor},
Hash{string64,stringWithSeed}, MVar{drop,new,put,read,take}, NativeDriver{lowerAndLink,lowerAndLinkBytes};
eco/system Bitmap, FNV{hash,hashed,value}, FileSystem(33 fns), HttpStream.send, JsArray, SeqDictTrie.remap,
Stream(14), System(9), Terminal(6).) Direct kernel imports in compiler sources: none besides docs
(`grep import (Eco|Elm).Kernel.` -> doc comments only).
Program shape: `System/IO.elm:96-120` — `Platform.worker` with flags `()`, Msg = `Task Never ()`, runs forever
(re-performs `Task.succeed ()`), exits via `Eco_Kernel_System_exitWithCode`. So it uses only the `Task`
manager; no subscriptions, no eco/system managers (self-gen has no `Eco_System_registerManager_*`).

#### D.3 Kernel set reached by a self-build (self-gen.mlir, 109 symbols, default config, stale)
- eco/kernel: `Crash_crash, GC_majorGC, Hash_stringWithSeed, MVar_{new,read,take,put,put_Int,drop},
  NativeDriver_lowerAndLink`.
- eco/system: `FileSystem_{appendFile,close,currentWorkingDirectory,fsync,homeDirectory,listDirectory,
  makeDirectory,open,readFile,realpath,remove,rename,stat,utimes,writeFile,writeFromOffset}`,
  `Stream_{cancelReadable,carryAppend,carryLine,read,readChunk,stringToUtf8,utf8ToString,write}`,
  `System_{environment,exitWithCode,getEnvironmentVariables}`, `Terminal_isTerminal`, `HttpStream_send`
  (package download, `Builder/Http.elm:168-173` via `Http.Stream.task`), `FNV_hashed`.
- elm/*: Bytes(12: decode, decodeFailure, encode, getStringWidth, read_bytes/f64/i32/string/u16/u32/u8, width),
  Char_toLower, JsArray(empty, foldl, initializeFromList_Int[_Char/_Int], removeIndex, unsafeInsert),
  Json(14, A.5), List(fromArray, sortBy, toArray), Platform(batch, leaf, worker, registerFlagsDecoder*),
  Regex(findAtMost, fromStringWith, never), Scheduler(andThen, fail, onError, spawn, succeed, succeed_Int),
  String(17: cons contains endsWith fromList indexes join lines split startsWith toFloat toInt toLower toUpper
  trim trimLeft uncons words), **Time_now** (FEStats, Registry), Utils_append. (*now `registerFlagsType`.)
- Additional kernel calls the **JVM profile** would add (intrinsics turned into calls): `Eco_Kernel_FNV_hash`,
  `Eco_Kernel_FNV_value` (hashIntrinsic off; 181+802 sites); JsArray `unsafeGet/unsafeSet/length/push/
  singleton/slice/appendN` (+`_Int/_Float/_Char` variants per KernelAbi.elm:321-370) and `map/indexedMap/
  initialize/foldl/foldr` (arrayTemplates off); String `slice/reverse/startsWith/endsWith/toUpper/toLower/toInt/
  cons/foldl/foldr/any/all/map/filter` and `Utils_append` for String `++`; Bytes encoder kernels
  (`encode` + whatever the encoder tree needs; bytesFusion off); `Elm_Kernel_Parser_*` only if elm/parser is
  reached (indirect dep via glsl/parser-combinators).
- Ops that would still block a self-build on eco-jvmc: decoder fusion span ops (A.1, **no switch**),
  `eco.int.bitmap_index` (A.3, **no lowering**), plus core-profile items already handled.
- Not needed for self-build: Http/Time/Port managers, Process.sleep, elm/http kernels, eco/system sockets etc.

#### D.4 NativeDriver on the JVM (proposal)
- A JVM-hosted compiler cannot call `eco_native_lower_and_link` in-process unless the LLVM backend is loaded
  as a shared library. Options:
  (a) **Subprocess (recommended first):** `Eco.NativeDriver.lowerAndLink` -> `ProcessBuilder` running the
      native backend CLI on the temp MLIR file: `eco-boot <in.mlir> -o <out> [--opt..]` already lowers
      `.mlir` -> exe/.so/.o and links (`runtime/src/codegen/eco-boot.cpp:1-30`), honouring output-by-extension.
      Map `optLevel/splitCodegen/parallelOpt` to its flags (or add a tiny `eco-lower` driver that just wraps
      `eco_native_lower_and_link` with argv). `lowerAndLinkBytes`: write to a temp file first. rc != 0 ->
      `Task.fail "...(rc=N)"`, stderr inherited. Run in a Binding on a worker thread with a hold
      (the native one blocks the eco thread; on the JVM blocking the eco thread is also acceptable since no
      other Elm work is pending, but a worker keeps the loop responsive).
  (b) **FFM (java.lang.foreign, final since Java 22; fine on Java 27):** load a new `libeco_native_driver.so`
      (EcoNativeDriverStatic + LLVM + MLIR, built `-fPIC`, glibc profile) and downcall
      `eco_native_lower_and_link(char*,char*,char*,int,int,int)`. No JNI glue, but a ~100+ MB library, LLVM
      global state and its signal handlers inside the JVM, and the driver's runtime-library path discovery
      (bundle runtime dir) must work from a JVM process. Defer.
  (c) JNI: same as (b) with more glue; no advantage.
- `--output=x.jar` (sub-plan 08) is the natural sibling: subprocess `eco-jvmc <in.mlir> -o x.jar`
  (`runtime/src/codegen/jvm/eco-jvmc.cpp:1-11`) — eco-jvmc is a native executable, so a JVM-hosted compiler
  reaches both backends the same way; a natively-hosted compiler could use the same subprocess or link
  eco-jvmc's library in-process like the native driver.

---------------------------------------------------------------------------------------------------
### E. Native heap/GC/stack/exit knobs with no JVM mirror

| knob | native | JVM |
|---|---|---|
| `Eco.GC.minorGC/majorGC` reports | GC.cpp (collectMinor / collectMajorAndRelease + malloc_trim, Allocator.cpp:1400), 25-field JSON | `System.gc()` + MemoryMXBean/GarbageCollectorMXBean; most fields 0 (`Eco/GC.elm` `zero` tolerates missing). rss via `/proc/self/statm` |
| heap config | `ECO_HEAP_CONFIG` JSON (`runtime/src/allocator/HeapConfigJson.cpp`), e.g. `compiler/cmake/bootstrap/build-kernel/heap-config.json` (max_heap_size 24G, nursery, rope/string limits, GC threads) | only `-Xmx`/`-Xss`/GC flags on the `java` line; string/rope limits have no analogue (Java strings flat) |
| eco-thread stack | 64 MiB `ECO_DEFAULT_STACK_SIZE` (`runtime/src/codegen/eco_entry.cpp:57,377`), embed `ECO_EMBED_STACK_SIZE` (`runtime/src/embed/eco_embed.cpp:327`) | `eco.stack.mb` (default 1 GiB) dedicated thread (`EcoMain.java:28,67-75,106`); overflow -> own exit status. Self-build recursion needs measuring |
| exit code / termination | `eco_set_exit_code/get_exit_code` (RuntimeExports.cpp:228-232), `eco_terminate_process` (:3202) avoiding static destructors/Windows locks; detached never-joined workers | `EcoMain.setExitCode/exitCode` (EcoMain.java:36-43), `System.exit`/`halt` |
| exit-time reports | atexit census (`allocator/P1Census.cpp:356-371`), GC helper pool stop (`GCHelperPool.cpp:582`), `ECO_GC_EXIT_MAJOR`, `ECO_LIVENESS_REPORT=1` (open holds by site), ~100 `ECO_*` debug env vars (getenv census in runtime/src) | none; a JVM hold census could mirror `ECO_LIVENESS_REPORT` |
| rlimits / rusage | no `setrlimit`; `getrusage(RUSAGE_THREAD)` only in GC phase profiling (NurserySpace.cpp:454,1065; ThreadLocalHeap.cpp:956) | n/a |
| Debug memory reports | none as kernels: `Elm_Kernel_Debug_*` are only log/todo/toString(+typed) | n/a |
| compiler `gc` config | `gc.preLink`, `gc.report` (Config.elm:728) drive `GcPoints.preLink` before the native link | keep; majorGC becomes a JVM GC hint |

---------------------------------------------------------------------------------------------------
### Key actionable findings
1. Decoder bytes fusion is ungated (Expr.elm:2980-2981, 529, 4604): elm/bytes programs and the self-build
   emit `eco.span.*`/`eco.string.utf8_decode` under the JVM profile. Needs a new compiler switch.
2. `eco.int.bitmap_index` (eco/system Bitmap) is an unconditional intrinsic with no JVM lowering.
3. eco-jvmc binds only `Elm_Kernel_*`; Eco_Kernel_* / Eco_System_registerManager_* need a binding rule
   and a Java package (homes File/Http/Process collide across prefixes).
4. All effect managers are C++; the Elm manager code is never compiled (MonoManagerLeaf). Java must port
   Time, Http, ports, and 8 eco/system managers by hand, plus a generic park/hold/async-source facility.
5. Ports: add registerIncoming/OutgoingPort + Java PortRuntime + an echo test host keyed off a property;
   values cross typed (no JSON) except the harness's type-mismatch fallback.
6. Manager dispatch order: native `unordered_map` vs Java `LinkedHashMap`.
7. Self-build needs eco/kernel (Crash, GC, Hash, MVar, NativeDriver) + eco/system FileSystem/Stream/System/
   Terminal/HttpStream/FNV + elm Bytes/Json/Regex/Time.now; NativeDriver -> subprocess eco-boot / eco-jvmc.
