# JVM backend: kernels and platform

The Java kernels of the JVM backend and the platform they run on: the kernel surface and its
conventions (§1), the scheduler, tasks, effect managers, ports and flags (§2), the I/O service layer that
ports the native system kernels (§3), and the contracts between kernel owners (§4). §1.4 and §1.5
summarise the porting studies R3 (elm/core) and RA (everything else) and which of their recommendations
were taken.

Related: [README.md](README.md), [lowering.md](lowering.md) (binding table, type table),
[values-and-shapes.md](values-and-shapes.md), [closures-and-calls.md](closures-and-calls.md),
[strings-bytes-lists.md](strings-bytes-lists.md). The native design is
`design_docs/theory/runtime/scheduler-and-services.md`; documented differences from native are tabled in
`design_docs/theory/backend/jvm-backend.md` (JVM_E8_001). Code: `<lib>-kernel/jvm/src/eco/kernel/`, with
`EcoMain`, `Rt` and `Closure` in `runtime/jvm/src/eco/runtime/`; self-tests in `test/jvm/selftest/kernel/`,
`test/jvm/selftest/eco/kernel/` and `test/jvm/hosts/`.

## 1. The kernel surface

### 1.1 What the JVM must implement

Every kernel the native build has: the **elm/\*** packages (core, json, bytes, regex, time, url, parser,
http, virtual-dom, and the native stubs of file, browser and the Debugger); **eco/kernel**, the compiler's
private kernels (`Crash`, `GC`, `Hash`, `MVar`, `NativeDriver`); **eco/system**, its data kernels
(`Bitmap`, `FNV`, `SeqDictTrie`, `Hashed`, `Dom`) and I/O modules (`System`, `Terminal`, `Stream`,
`FileSystem`, `ChildProcess`, `Socket` with UDP, `Tls`, `HttpServer`, `HttpStream`, `WebSocket`); and
**eco/experimental** (`Dynamic`, `JsonAuto`). Also **every effect manager**: the compiler never compiles an
`effect module`'s Elm `onEffects` (a manager leaf is `Platform.leaf("<Home>", value)`), so as natively
every manager is C++, on the JVM each is Java (§2.5). Retired kernels and the native intrinsic targets
(`elm_array_*`, `eco_string_*`, ...) need no Java body.

### 1.2 Packages and classes

| Package | Contents |
|---|---|
| `eco.kernel.elm` | a class per elm/\* kernel module; helpers `bytes`, `json`, `regex`, `time`, `http`, `html` |
| `eco.kernel.eco` | a class per eco/kernel module |
| `eco.kernel.system` | a class per eco/system module; `Managers`, `Hashed` |
| `eco.kernel.experimental` | a class per eco/experimental module; helper `dynamic` |
| `eco.runtime.platform` | scheduler, tasks, managers, ports, port JSON, flags (§2) |
| `eco.kernel.system.io` | `Errno`, `HandleTable`, `Ref`, `Signals`, `Args`; `stream`, `fs`, `proc`, `net`, `http`, `httpclient`, `ws` (§3) |

`kernelBindingRules` (`runtime/src/codegen/jvm/JvmSymbols.cpp`) binds `Elm_Kernel_<Module>_<name>` to
`eco.kernel.elm.<Module>.<name>`, `Eco_Kernel_<Module>_<name>` to `eco.kernel.<lib>.<Module>.<name>` (`<lib>` the package of the library that
owns the module, by the table's module rows) and
`Eco_System_registerManager_<Home>` to `eco.kernel.system.Managers.registerManager_<Home>` (JVM_KERN_001,
JVM_KERN_002; see [lowering.md](lowering.md)). RA proposed a separate `eco.kernel.system` package because
`File`, `Http` and `Process` exist under both prefixes; but the prefixes already map to different packages
and the eco modules' names are disjoint, so one package serves all three eco trees.

### 1.3 Conventions for a kernel author

- **A kernel is a port of its C++ file** (E6, JVM_KERN_002), not of the JavaScript original or the nearest
  JDK call, and cites it by file and line. Where the JDK differs (regex, JSON numbers, float text, errno and
  TLS texts, directory order, hashes, HTTP behaviour) the kernel carries its own code. Output is byte-exact.
  What cannot be reproduced is commented and tabled, never silently approximated (JVM_E8_001).
- **Signatures** follow the compiler's declaration, the sole arbiter of kernel ABI types (KERN_006): `i64`
  is `long`, `f64` `double`, `i32` (Char) an `int` code point, all else, Bool included, `Object`. Typed
  variants are methods sharing one body; twins add primitive positions (JVM_KERN_005,
  [closures-and-calls.md](closures-and-calls.md)).
- **Values** are the D4 forms ([values-and-shapes.md](values-and-shapes.md)): `Empty.INSTANCE` for `()`,
  `[]`, `Nothing`, `{}`, `""` (JVM_REP_002); only `Boolean.TRUE`/`FALSE` (JVM_REP_003); Strings through
  `EStrs` ([strings-bytes-lists.md](strings-bytes-lists.md)). Kernels build with `Shapes` and `Rt`,
  matching the compiled layout of elm/core types they build (Maybe, Dict, Array, `Html.Dom`). State that
  may hold a primitive is a `KSlot` (word plus kind); argument tuples are read with `io/Args`' typed
  getters, so nothing boxes.
- **Callbacks** go through the closure's entries (`call1`..`callN`, typed `call_<kinds>`), never assuming
  its staging. **Threads**: Elm values only on the eco thread (§2.1).
- **No rooting.** Native kernels root every pointer across allocations and callbacks; the Java collector
  sees every field, so rooting, root-scanned registries and heap-generation checks vanish. Of the native
  eco/system body rules, those on threads, holds, synchronous handlers and delivery order remain.
- **Errors.** An expected failure is a value: `Task.fail` with the native shape (§3.2), or `Nothing`/`Err`;
  elm/bytes' failing read throws the stackless `DecodeFailure`, caught only by `Bytes.decode`. A runtime
  error flushes stdout and exits 1 (`Rt.crash`, `Debug.todo`, `Crash.crash`, the "is not supported
  natively" stubs). A native `abort` (port collision, refused flags) is 134. An escaping Java exception is
  a defect, exit 3; stack overflow exits 2 (JVM_SCHED_001).

### 1.4 Research: the elm/core surface (R3)

The phase-1 kernel research (R3) asked what a Java elm/core kernel must answer to. Its findings as they stand: the
compiler owns the convention (ABI types from `monoTypeToAbi`, typed variants chosen per call site);
intrinsics are ops the backend lowers ([lowering.md](lowering.md)); most runtime entry points (allocation,
field access, GC) disappear. R3's minimum platform was a port of `Scheduler.js`; the JVM ported the native
scheduler instead (§2), because `Debug.log` order must equal native. JDK calls wrong for Elm, all
avoided: `Double.toString` (Float text is JavaScript's, `JsNumber`), `trim`/`strip` (JavaScript's `\s`),
`toUpperCase` in either class (eco's own simple case tables), `parseLong`/`parseDouble` without a grammar
check, `Collections.sort` (TimSort throws on an inconsistent comparator; `sortWith` is a stable merge
sort), `Double.equals` for Elm equality, and `/`, `%`, `floorMod` throwing on zero where Elm gives 0.

### 1.5 Research: the inventory of everything else (RA)

The phase-2 kernel inventory (RA-kernels) extracted every kernel definition of the three C++ trees by script, checked them
against the headers, mapped each package to Java and split the port into work packages with disjoint
classes. **Hard:** eco/system's exports sit on a reactor, an HTTP/1 parser, an HTTP/2 engine with HPACK, a
WebSocket codec, TLS and stream state machines, none available under "plain Java and the JDK only";
elm/regex needs an ECMAScript engine over UTF-16 units; zones, errno texts, directory order, hashes and HTTP
client behaviour are pinned by tests or compiler output. **Reused:** the C++ throughout. The eco/system
JavaScript twins port the same API single-threaded, but the HTTP server and child-process twins use Node
libraries, so only the C++ was a complete model. Vendored behaviour was ported, not wrapped (SRELL, llhttp,
nghttp2, libcurl, zlib's gzip framing). **Chosen:**

| Question | RA recommended | The design |
|---|---|---|
| Regex | port SRELL, never `java.util.regex` | SRELL 4.140, checked against a native oracle corpus (JVM_KERN_003) |
| HTTP client | `java.net.http` | rejected (its redirects, headers, proxies and errors differ, raw header lines hidden); `CurlEasy` (§3.6) |
| Socket I/O | a NIO `Selector` on the eco thread, as the JS twins | a reactor thread porting `IoReactor` (JVM_IO_007), so native protocol code ports line by line |
| Terminal, spawn | FFM into libc | FFM with fallbacks first, then no native calls (E7 amended, JVM_IO_003) |
| Manager order | registration order | the native `unordered_map` order, simulated (§2.5) |
| Time zones | port the native TZ logic | glibc's `tzset` rules (`LocalZone`, `PosixTz`, `Tzif`), never `ZoneId` |
| `NativeDriver` | subprocess `eco-boot` | native output out of scope (E9); `lowerToJar` runs `eco-jvmc` (§3.8) |
| Watching | `WatchService` or polling | the native poll mode; inotify not ported |

RA also made the platform's holds, async sources and quiescence listeners a prerequisite of every async
kernel (§2). The gaps of RA §9 (processes, descriptors, terminal control, GC reports, TLS and HTTP texts,
the stack: `eco.stack.mb`, 1 GiB by default, against native's 64 MiB) are documented JVM values
(JVM_E8_001), noted per module in §3.

## 2. The platform

`eco.runtime.platform` ports `Scheduler.cpp`, `TimerService.cpp`, `PlatformRuntime.cpp` and `PortRuntime.cpp`.
Its public API is frozen: additions only.

### 2.1 Threads

- **The eco thread** (`eco-main`) runs the program and, inside `Platform.worker`, the event loop. Only it
  touches Elm values, processes, the run queue, timers, managers and ports (JVM_SCHED_001).
- **Service threads** (§3.1) handle plain data, build only `String`, `Long`, `Double`, `Boolean`,
  `Empty.INSTANCE`, and return results with `EventLoop.post` (JVM_SCHED_002, a convention, unchecked).
- **Any thread** may call `post`, `wake`, `acquireHold`, `Hold.release`, `requestStop`,
  `ServiceCall.cancel`, `Tasks.Completion`, `Ports.send` and the port queries, `HandleTable`, and
  `EcoMain.addExitHook`. Nothing else is synchronised.

### 2.2 The event loop and liveness

Each pass of `EventLoop.runEventLoop()` (`Scheduler::runEventLoop`): drain the run queue; return on a
requested stop (running stop hooks); fire due timers (earliest first), run the runnables posted so far in
order, drain each async source in registration order; go round if anything is runnable or posted; else,
with no live hold and no ready source, return unless a quiescence listener delivers; else park until a
deadline, post, release or wake. A program lives exactly while a hold is live (JVM_SCHED_003,
LIVE_001..006). Holds are taken by sleep and `schedule` timers (TASK) and callback timers (SUBSCRIPTION),
until fired or withdrawn; by parked async Tasks (TASK) until resumed or killed; by `runOnService` (ITEM)
until its callback ran; by queued port payloads (PORT) until delivered; by whatever a kernel keeps open
that can deliver (a subscribed server, a watch, a child, a stdin reader) until it closes; and by an
embedder that will send later (HOST). What merely exists holds nothing: an unsubscribed listener, an
incoming-port subscription, a signal listener.

**Exit.** When the loop returns, `EcoMain` flushes stdout then stderr, runs exit hooks (latest first, no
Elm code), flushes again and halts with the recorded code (default 0). `System.exitWithCode` calls
`EcoMain.exit`, which does the same at once whatever holds remain (`throw EcoMain.exit(c)`). An unhandled
`Task.fail` prints the native `[eco-runtime] unhandled top-level Task.fail ...` line and ends only its
process (SCHED_002).

### 2.3 Holds and posting

`EventLoop.acquireHold([kind,] why)` returns a `Hold` whose `release()` is idempotent, wakes the loop and
works from any thread. A posted runnable keeps the loop alive, but code that will post *later* must hold a
hold meanwhile and release it after delivering. `runOnService(work, onEcoThread, onError)` packages that
on a virtual thread; `ServiceCall.cancel()` interrupts and drops the result; a null `onError` rethrows on
the eco thread (exit 3). `registerAsyncSource(drain, ready)` adds a queue drained every pass whose `ready`
reports work that holds no hold; `addQuiescenceListener` serves `System.onEmptyEventLoop`.

### 2.4 Tasks and asynchronous kernels

A kernel returning a `Task` builds it with `Tasks`; nothing runs when built, and the work restarts each time
the Task is stepped. `Tasks.sync(body)` runs on the eco thread when stepped (`Time.now`).
`Tasks.blocking(work, onResult[, onError])` runs `work` on a service thread and builds the continuation on
the eco thread; a kill interrupts the thread and drops the result. `Tasks.binding(done -> { ...; return
kill; })` (native `makeAsyncBinding` + `parkResume`) runs its body under a TASK hold; the `Completion` is
completed once from any thread (plain data, or `completeWith(Supplier<Task>)` to build on the eco thread),
the first completion wins, a completion after a kill is ignored, and the hold is released after the resume.

```java
public static Object readFile(Object path) {
    String p = Rt.str(path);                                   // eco thread: unwrap
    return Tasks.blocking(() -> Files.readString(Path.of(p)),  // service thread: plain Java
        text -> Tasks.succeed(Rt.fromJavaString(text)),        // eco thread: build
        err -> Tasks.fail(ioError(err)));
}
```

Underneath, `Binding.start(Resume)` returns a kill `Runnable` and `Resume.resume(Task)` only enqueues.
`scheduleCallback(ms, Runnable)` and `schedule(ms, Resume)` return a `Timer` that `withdraw` cancels; delays
pass through `sanitizeDelayMs` (NaN, infinite or beyond 2^31-1 ms is 1 ms; 0 and below fire next pass).

**The system kernels' style** is the native one: copy the arguments to plain data, park the resume under a
token with a TASK hold (`WsPark`, the stream and socket tables), hand data and token to a service, and
drain a queue of plain events on the eco thread (an async source) that builds the result, resumes,
releases the hold and drains the run queue. Modes are native: S (sync), P (service thread), R (reactor
event), A (parked on a listener or socket).

### 2.5 Effect managers

A manager implements `Manager`: `init()` (default succeeds with `[]`), `onEffects(router, cmds, subs,
state)`, `onSelfMsg` (default keeps the state), and optional `cmdMap`/`subMap` with `hasCmdMap`/`hasSubMap`.
It registers with `Managers.register(home, m)` on the eco thread before `Platform.worker`, or
`Managers.registerBuiltin("Time" | "Http", factory)`.

- `onEffects` runs on every dispatch for every manager, empty lists included (so dropped subscriptions
  stop there), with `Cmd.map`/`Sub.map` taggers applied through `cmdMap`/`subMap` (one composed tagger,
  innermost first) or to the leaf value.
- Elm 0.19.1 hands a batch's commands reversed (PORT_005): ports of stock managers iterate `cmds` from the
  end (`TaskManager`, `HttpManager`, ports); eco/system managers keep gather order, as their C++ does.
- The returned Task must succeed with the new state without parking (LIVE_004); real work is spawned
  (`EventLoop.rawSpawn`) or handed to a service. State may live in Java fields.
- `router.sendToApp(msg)` runs update, stores the model, re-evaluates `subscriptions` and dispatches now
  (queued behind a running dispatch; JVM_SCHED_006); `sendToSelf` mails `onSelfMsg`. Drains send each
  message and drain the run queue after each.
- `KeyedSubs<K,S>` diffs subscriptions by key (`start`, `update`, `stop`). A running subscription that can
  deliver holds a SUBSCRIPTION hold, so a program exits once `subscriptions` is `Sub.none`. `TimeManager`
  is the reference.

**Dispatch order** (JVM_SCHED_004). Natively the manager table and each dispatch's scratch table are
libstdc++ `unordered_map`s, whose iteration order decides the order of managers' `Debug.log` lines.
`NativeHashOrder` simulates it exactly (`_Hash_bytes` seed 0xc70f6907, 13 buckets first, prime-list growth,
front-of-bucket insertion), checked against orders the container printed. Registration is native: Time,
Http, Task first (always in the table; `Effects` loads `eco.kernel.elm.Time` and `Http`, which call
`registerBuiltin`), then ports and eco/system managers in `@__eco_register_ports` order. libc++ (the
`release` preset) is not modelled.

**eco/system managers** (JVM_SCHED_005). `Eco_System_registerManager_<Home>` loads the home's owner class
from `Managers.OWNERS` (System, Terminal, FileSystem, ChildProcess, Socket for `Socket` and `Socket.Udp`,
HttpServer for `Http.Server`, WebSocket), whose static initialiser calls `Managers.provide(home, factory)`.
A missing owner or factory prints `eco: eco/system manager '<Home>' is not implemented on the JVM yet
(...)` and exits 3.

### 2.6 Ports and port hosts

`@__eco_register_ports` calls `registerIncomingPort(name, typeId)` and `registerOutgoingPort(name, typeId)`
before `Platform.worker` (JVM_PORT_001). Each port is a manager keyed by its name; a name already taken by
a manager (Time, Http, Task, Random included) or a port prints the native collision or duplicate message and exits
134. An outgoing port hands a batch's payloads to its listeners last first, keeps payloads sent before the
first subscription for it and drops later ones nobody hears. An incoming port's `Ports.send` (any thread)
queues under a PORT hold, and an async source delivers each payload queued when the drain starts to every
tagger, last first. Values cross as the program's own values with the port's type id, no codec; Int, Float
and Char raw (`PortListener.onInt/onFloat/onChar`, `Ports.sendInt/sendFloat/sendChar`).

**Hosts.** A `PortHost` (`void attach()`) is named by `-Deco.port.host=<class>` (or `Ports.setHost` in
self-tests) and attached once on the eco thread after the ports are registered and before `init`, so it sees
the init command's payloads; a class that cannot be made exits 127, as the native AOT host. It uses only
`Ports`: `names`, `exists`, `isIncoming`, `typeId`, `subscribe`/`unsubscribe` (listeners on the eco
thread), `send(name, value[, typeId])` returning `SEND_QUEUED`, `SEND_NOT_A_PORT` or `SEND_REJECTED`, and
`lastError`. The program does not wait for its host; a host that will send later from another thread holds
a HOST hold. The runner's hosts, including the echo bounce, are `test/jvm/hosts/TestHosts.java`.

**PortJson** ports `test/support/EcoJsonDriver.hpp` (`toJson`, `fromJson`, `flagsFromJson`, `typeText`)
with its refusal texts byte for byte, for hosts bridging ports of different types; `Json.Value` goes through
the `JsonBridge` elm/json installs. Refused explicitly: `fromJson` of Dict, Set, Array and Dynamic, and
Bytes either way.

### 2.7 Flags and self-tests

The flags type is the one `registerFlagsType` registers (0xFFFFFFFF for none). The JSON is the system
property `eco.flags` or the file named by `eco.flags.file`; `Flags` builds the value by the type table with
the driver's rules (JVM_PORT_002). Without flags, Unit gets `()` and Maybe `Nothing`; otherwise, and for
Array, `Json.Value`, Bytes and Dynamic flags, the native refusal exits 134. Self-tests: `PlatformTest`,
`PlatformServicesTest` (holds, exit, cross-thread posting, kill, dispatch order, subscriptions, ports),
`PortJsonValueTest`, `NativeHashOrderTest`.

## 3. The I/O service layer

### 3.1 From the native services to Java

`eco.kernel.system.io` ports each native service with its contract and drops what exists only for the native heap
(root scanners, heap-generation resets):

| Native | Java (thread) |
|---|---|
| `IoReactor` (epoll) | `io.net.NetReactor` (one daemon thread, JVM_IO_007); WebSocket protocols on `io.ws.WsReactor` |
| `SysWorkPool` | `EventLoop.runOnService` (a virtual thread per operation) |
| `FdChannel`, a polling thread per fd | `io.stream.FdChannel`, a reader and a writer thread (the native Windows model) |
| `SignalService`, `WatchService` | `io.Signals` (JVM handlers), `io.fs.WatchService` (one polling thread) |
| libcurl `HttpService`, `HttpStreamService` | `CurlEasy` on the `eco-http` worker and on a virtual thread per transfer |
| `Spawn` | `io.proc.Child`, `ChildJobs` (wait and collector threads) |
| channel, socket, HTTP, WebSocket event queues | `Channels`, `SocketEvents`, `HttpTables`, `WsEvents`, drained by async sources |

**No native calls** (JVM_IO_003): no FFM, JNI or restricted method (`test/scripts/check-jvm-no-ffm.sh`), so
no launch grants native access (JVM_IO_004). The one internal JDK API is `sun.misc.Signal`, by reflection;
Unix peer credentials use the supported `SO_PEERCRED` and `UnixSystem`. No third-party code.

### 3.2 Errno, handles, signals

`io.Errno` is the only mapping from Java failures to Elm error values (JVM_IO_001), in the native shapes:
FErr `( code, message )` with `strerror` or node-style file messages (`ENOENT: no such file or directory,
open '/x'`), SErr `( kind, reason )` with `Core.cpp`'s marked reasons, RunErr, and eco/kernel's IO tuple.
Java exceptions carry no errno, so `Errno.of` rebuilds it from the exception type and the `strerror` text
the JDK kept. Texts are always glibc 2.36's. Elm holds resources as Int ids from tables that count up and
never reuse an id (JVM_IO_005): `HandleTable` (thread-safe), the stream, socket, UDP, HTTP, WebSocket and
child tables, MVar ids. `Ref<T>` is a mutable cell an Elm value carries. `Signals` replaces a signal's
handler while it has listeners and restores it after; delivery is posted and holds nothing; refused signals
(SIGQUIT, the VM's own) get no listener.

### 3.3 Streams

JVM_IO_006. `Streams.create*` makes a readable/writable pair in `StreamTable` (eco thread): Identity, Custom,
Codec, ChannelSource, ChannelSink or MappedSource. A pair owns its channel, nothing is read until a reader
or pipe asks, queued values are `KSlot`s, and the stdio pairs over descriptors 0 to 2 are never closed. A
`ByteChannel` answers each request with exactly one `ChannelResult` through `Channels.post`; `FdChannel`
reads at most the asked size (capped at 1 MiB) and answers pending requests with ECANCELED on finishing.
Pipes have no thread. Codecs are zlib's formats over the JDK's `Deflater`/`Inflater` (gzip framing by
hand, chunks of at most 64 KiB) and UTF-8 text; `Utf8Text` converts at byte edges without a
`java.lang.String`.

### 3.4 Files, processes, system and terminal

- **Files.** `FsOps` ports `FileSystemOps.cpp` over `java.nio.file`, one operation per service thread.
  `OpenHandles` fails unknown or closing ids with EBADF; a close waits for earlier operations. Handle
  operations act on the opened path, `st_blocks` is estimated. Listings are sorted in unsigned UTF-8 byte
  order, because compiler output depends on it (JVM_IO_002). `WatchService` ports the native poll mode.
- **Processes.** `Child` spawns through `ProcessBuilder` (never fork, SYS_007). A Detached child stays in
  the parent's session, a death by signal reads as 128+n, and the environment order is the JDK's.
  `ChildJobs` completes run jobs once exit and output are in and drives the manager's `Spawn` children.
- **System.** The application path is the program's jar (or `eco.application.path`); argv is that path and
  the program's own arguments; the environment is read in process order from `/proc/self/environ`.
- **Terminal.** `isatty` from `/proc/self/fd` (else `Console.isTerminal`); size and raw mode through
  `stty`, the saved mode restored at raw-mode off, at exit and on SIGINT/SIGTERM.

### 3.5 Sockets and TLS

`NetReactor` (JVM_IO_007) owns every socket: each handler registers one `SelectableChannel`, interest is
set only while someone waits (SYS_004), readiness is level-triggered as epoll, and each iteration fires
timers, readiness events and submitted commands in `IoReactor.cpp`'s order. `ECO_IOR_FAIL_INIT_FOR_TEST`
makes it fail, so socket kernels fail ENOSYS. A connection is a `Transport` (plain or TLS), a `Conn` and a
`ConnProtocol`; `FaceProtocol` serves a `Socket.Connection`'s stream faces until an HTTP server or
WebSocket takes over. `SocketTables`/`UdpTables` serve an accepted connection or datagram from a held FIFO
to the oldest parked accept or receive, else every subscriber, else it stays held. The Unix peer pid is
exact only for this process's own connections. TLS is JSSE with OpenSSL's codes (JVM_IO_008):
`TlsTransport` ports `TlsTransport.cpp` over `SSLEngine` (at most 64 KiB of plaintext per write);
`TlsConfig` builds TLS 1.2/1.3 contexts with `Pem`, ALPN, OpenSSL's CA lookup and verification rules;
failures without an unambiguous OpenSSL reason are a handshake failure.

### 3.6 HTTP client and server

**Client** (JVM_IO_009). elm/http's `HttpService` (one worker, requests in submission order) and
eco/system's `HttpTransfer` both run `CurlEasy`, a hand-written HTTP/1.1 client behaving as a libcurl 7.88
easy handle with the native options (request head, raw header lines, redirects, framing and `CURLE_*`
failures, gzip and deflate, progress, timeouts, environment proxies, URL parsing, `CURL_CA_BUNDLE`). Not
reproduced: HTTP/2, brotli, zstd, connection reuse across redirects, SOCKS and HTTPS proxies.

**Server** (JVM_IO_010), on the socket reactor. `Http1Parser` ports llhttp 9.2.1's strict mode, `H2Session`
stands in for nghttp2 1.70.0's server session with the native options, and `Hpack` is RFC 7541 with
nghttp2's tables (literals without indexing, so encoder bytes differ). `HttpTables` drains the reactor's
events, parks requests with no subscriber (bounded, 503 beyond), and holds a SUBSCRIPTION hold per
subscribed server and an ITEM hold per delivered request until answered or upgraded.

### 3.7 WebSocket

JVM_IO_011, a line-by-line port: `WsFrame` (RFC 6455 codec), `WsCore` (one socket's state machine),
`WsHandshake`/`WsHandshakes` (opening handshake on ISO-8859-1 heads; Elm judges a head), `WsDeflate`
(RFC 7692 on `java.util.zip`; with a window below 15 bits, Huffman-only), `Http2Client` (an RFC 8441
client), `WsH2Port` (the server end of an HTTP/2 tunnel). Protocol objects run on `WsReactor`; results leave
as `WsEvents` and channel results; `WsManager` holds a SUBSCRIPTION hold per subscribed socket. `io.ws`
imports neither `io.net` nor `io.http` (§4.4).

### 3.8 eco/kernel

`MVar` parks empty reads and takes and full puts under TASK holds on FIFO queues, woken in the native
order. `GC` reports the native 25 fields with JVM equivalents (heap use, RSS) and zeros; `majorGC` requests
`System.gc()`. `Hash`, `FNV` and `ValueHash` are bit-exact with native (JVM_KERN_004).
`NativeDriver.lowerAndLink` fails with the native stub text plus `: native output is not available on the
JVM host` (E9); `lowerToJar` runs `eco-jvmc <mlir> -o <jar> --bundle-runtime <jar>` on a service thread,
found through `ECO_JVMC`, `ECO_JVM_RUNTIME_JAR`, `ECO_RUNTIME_DIR`, the running jar and `PATH`.

## 4. Contracts between kernel owners

The sockets, HTTP server and WebSocket kernels were written in parallel by different owners, so their
boundaries were published first as contracts, frozen except for additions.

### 4.1 The sockets connection API

`eco.kernel.system.io.net`, a 1:1 port of the native reactor, `Conn`, `ConnProtocol` and `ListenerHandler`, so the
C++ protocol code of HTTP/1, HTTP/2 and WebSocket ports directly.

- **Reactor.** `NetReactor.instance()`, `ok()`, `submit(Runnable)`, `nowMs()` from any thread; `add`,
  `setInterest`, `setTimer`, `remove`, `closeAll` on the reactor; `Handler.onReady/onTimer/onCloseAll`.
- **`Conn`** (reactor thread): `makeClient` with `startConnect` and `cancelConnect` (any thread);
  `makeAccepted`, `beginServer`; `setProtocol(protocol, leftover)`; `write(bytes, done /* 0 or errno */)`,
  `shutdownWrite` (TLS close_notify, then FIN), `closeGraceful(drainMs)`, `abort`; deadlines 0..7, ids 2 to
  7 free for protocols. `LOW_WATERMARK` = 64 KiB, `FACE_DRAIN_MS` = 2000.
- **`ConnProtocol`**: `onOpen`, `onData(conn, buf, off, len)` (copy what you keep), `onEof`,
  `onError(conn, errno, "read X" | "write X")`, `onWritable`, `onTimer`, `onCloseAll`, `wantsRead()`. I/O
  a callback asks for runs after it returns, so callbacks never nest in a second read.
- **Listener.** `ListenerHandler(channel, id, isUnix, isV6, unixPath, ownsPath, factoryOrNull)`;
  `setCallbackMode(protocolFactory, maxConnections)` before `start()` keeps connections on the reactor
  (the HTTP server's mode); `addCredit`, `setUnlimited`, `close`. At most `MAX_HANDSHAKES` = 64 at once,
  each within `HANDSHAKE_TIMEOUT_MS` = 120000. `NetOps.tcpListen`, `unixListen`, `udpBind`, `lookup` block
  on service threads with native messages.
- **TLS.** `TlsConfig.server(chainPem, keyPem, alpn, alpnNoAck, h2Ciphers)` and `TlsConfig.client(mode 0
  system | 1 pem | 2 none, pem, serverName, alpn)` throw `TlsError(code, message)`; transports come from
  `TlsTransport.serverFactory`/`clientFactory`.

### 4.2 The WebSocket transport

`eco.kernel.system.io.ws` publishes `WsTransport`, `WsEndpoint`, `H2Tunnel`, `H2StreamPort`, `H2PendingUpgrade`
and `WsHandshakes`. A `WsTransport` is a TCP or TLS byte connection handed to WebSocket code, callable from
any thread: `attach(Receiver)` (`onData`, `onEof`, `onError(errno, reason)`, `onClosed`, serialised and in
order), `write(bytes, done)` in order and non-blocking, `outbound()`, `setReadPaused` for back-pressure,
`closeGraceful(drainMs)`, `abort()`, `local()`/`remote()` as `WsEndpoint(kind, text, port)`, `alpn()` (`""`
for none), and defaults `isTls()`, `setNoDelay()`.

### 4.3 Upgrades handed over by the HTTP server

A port of `httpServerTakeUpgradeBody` (`HttpUpgrade.cpp`), called on the eco thread from the server's
`takeUpgrade` kernel, which serves `Http.Server.upgradeRequest`.

- **HTTP/1.1**: `WsHandshakes.addServerHandshake(conn, leftover, peerHold)`. The server first stops HTTP
  parsing; afterwards nothing on the connection is HTTP and server close leaves it alone. The request's
  delivery hold moves to the WebSocket code, which releases it when the handshake is answered or dropped or
  the connection goes. A connection already gone is passed as `(null, null, hold)`; a later open fails
  `ECONNRESET "socket closed"`.
- **HTTP/2** (extended CONNECT, RFC 8441): `WsHandshakes.addServerH2Handshake(pendingUpgrade, peerHold)`.
  The server implements `H2PendingUpgrade` (`describe`, `accept` answering HEADERS without END_STREAM and
  binding the `H2StreamPort`, `reject`, `abandon` with RST_STREAM CANCEL) and an `H2Tunnel` per stream
  (`tunnelWrite`, `tunnelQueued`, `tunnelConsume` crediting WINDOW_UPDATE only as consumed, `tunnelEnd`,
  `tunnelReset`); it reports stream events to the port (`bind`, `streamData`, `streamEnd`,
  `streamReset`, `streamWritable`) and advertises `SETTINGS_ENABLE_CONNECT_PROTOCOL`.
- **Threading.** The server may call `H2StreamPort` from its reactor; the WebSocket code re-serialises and
  calls `H2PendingUpgrade` and `H2Tunnel` from its own thread, so the server hops onto its reactor inside
  them (`describe` and `accept` may block briefly). `WsHandshakes.upgradeResult(...)` builds the server's
  Task result `( hsId, (method, target, version), (headers, isH2, remote) )`.

### 4.4 Take-over and dial through the sockets layer

`NetWsTransport implements WsTransport, ConnProtocol`. For `WebSocket.readUpgrade`,
`takeOverForUpgrade(connId, detachReason)` (eco thread) returns `Gone()` (WebSocket fails `ECANCELED
"socket closed"`), `Taken()` or `Busy()` (`EBUSY`), or `Ok(transport, bufferedReadAhead)`, after which the
faces' operations fail as cancelled with `detachReason`. For `WebSocket.dial`, `connect(address, port,
timeoutMs, tlsOrNull, callback)` works from any thread, calls back on the reactor with Socket's messages
(`"connect ECONNREFUSED 127.0.0.1:1234"`), and returns a `Dial` whose `cancel()` reports success; TLS
settings come from `TlsConfig.client`. `io.ws` reaches these only through `WsNet`'s connector and take-over
function, which `eco.kernel.system.WebSocket` fills when it loads; the defaults (`WsNet.JDK`, a
`SocketTransport` over `java.net.Socket`/`SSLSocket`, and "no such connection") serve the self-tests.
