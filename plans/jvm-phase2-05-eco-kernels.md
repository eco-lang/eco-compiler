---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 05: Java ports of the eco kernels

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (E1, E4, E6, E7, E8, E9). Research:
`design_docs/jvm-backend/kernels-and-platform.md` §3.8, §3.1, §1.5 and appendices; `RA-kernels.tsv`; `design_docs/jvm-backend/README.md` §7.4 (what the
compiler itself calls); theory `kernels/system-libraries.md`.

## Rules

As sub-plan 04, with class `eco.kernel.eco.<Module>` for `Eco_Kernel_<Module>_*`, and:
- Blocking work runs through `EventLoop.runOnService`; service code handles plain Java values
  only (E4). Handles (files, sockets, processes, streams) live in off-heap tables keyed by ids,
  as the native tables do, with the same lifetime and error rules.
- Error values and texts are the native ones (Node-style errno names and messages where tests
  pin them): one shared `eco.kernel.io.Errno` mapping from Java exceptions.
- Directory listings are sorted as native sorts them. Hashes are bit-exact.
- FFM to libc only where a test pins POSIX behaviour (E7); everything else documented (E8).

## Work packages

| WP | Scope | Classes | Validating suites |
|---|---|---|---|
| H | `eco-kernel-cpp`: Crash, GC, Hash, MVar, NativeDriver | `eco.kernel.eco.{Crash,GC,Hash,MVar,NativeDriver}` | eco-kernel, the compiler |
| I | eco/system core: System (env, args, exit, cwd, application path), Terminal, FNV, Bitmap, clocks | `System`, `Terminal`, `FNV`, … | eco-system (core tests) |
| J | Streams (stdin/stdout/stderr, pipes, transforms, compression) | `Stream`, `eco.kernel.io.stream.*` | eco-system stream tests |
| K | FileSystem and ChildProcess | `FileSystem`, `ChildProcess` | eco-system fs/process tests, the compiler |
| L | Sockets: TCP, Unix, UDP, TLS | `Socket`, `eco.kernel.io.net.*` | eco-system socket tests |
| M | HTTP server: HTTP/1.1 and HTTP/2 (HPACK), HttpStream | `HttpServer`, `HttpStream`, `eco.kernel.io.http.*` | eco-system http tests |
| N | WebSocket client and server | `WebSocket`, `eco.kernel.io.ws.*` | eco-system websocket tests |
| O | `experimental-kernel-cpp` (Dynamic, JsonAuto, whatever the 8 tests need) | `eco.kernel.eco.*` as the symbols require | the 8 tests RA lists |

H and I start with wave 1's tail (H needs only MVar on the platform). J and K follow 02. L, M, N
are wave 3; M and N depend on L's connection layer. `NativeDriver` on the JVM (E9): locate
`eco-jvmc` (`ECO_JVMC`, sibling path, `PATH`), run it with `ProcessBuilder`, return errors in the
shape the Elm side expects; native output kinds return the documented "not available on the JVM
host" error.

## Owner and files

One agent per work package; `eco.kernel.io` shared classes (`Errno`, handle tables, buffers) are
created by WP I's owner first and then extended by request.

## As built (2026-12-13)

Done: every `eco-kernel-cpp`, `system-kernel-cpp` and `experimental-kernel-cpp` kernel has a Java port in
`jvm/kernel/src/eco/kernel/eco/` with the services in `jvm/kernel/src/eco/kernel/io/` (168 `Eco_Kernel_*`
declarations of the e2e and stress tiers resolve). Suites (2026-12-13): eco-kernel 21/21, eco-system 296 of 298
with 2 approved skips (HashIdentityTest, HashIdentityGenericTest: native default-representation hashes), the
eco-divergence and eco-mlir programs that use these kernels, and the stress tier 115/115.

| WP | Scope | Java lines |
|---|---|---|
| H | Crash, GC, Hash, MVar, NativeDriver (runs `eco-jvmc` for `lowerToJar`; native outputs report "not available on the JVM host") | 564 |
| I | System, Terminal (FFM termios with `stty` fallback), FNV, ValueHash, Bitmap, SeqDictTrie, Hashed, Managers, Errno, HandleTable, Ref, Signals | 2,621 |
| J | Stream and `io/stream` (stdio, pipes, codecs) | 3,449 |
| K | FileSystem, ChildProcess, `io/fs`, `io/proc`, Posix (FFM) | 3,698 |
| L | Socket, Tls, `io/net` (one reactor thread, JSSE with OpenSSL codes) | 6,883 |
| M | HttpServer, HttpStream, `io/http` (llhttp and nghttp2 behaviour, HPACK) | 5,950 |
| N | WebSocket, `io/ws` (own protocol thread, RFC 8441 client) | 7,589 |
| O | Dynamic, `dynamic/`, JsonAuto | 2,824 |

Invariants: JVM_KERN_004, JVM_SCHED_005, JVM_IO_001..011. FFM is in `Posix` and `Terminal.Native` (not only
Posix); `Signals` uses `sun.misc.Signal` by reflection, the one documented exception to E7. Documented differences
(GC report, backtrace, argv, fd operations on paths, poll-mode watching, peer pid, V6ONLY, ENOTFOUND, TLS errors,
multicast, HPACK bytes, WebSocket deflate and h2 texts) are in the theory page's table.
