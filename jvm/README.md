# JVM backend: Java sources

The Java half of the JVM backend ([plans/jvm-backend-00-master.md](../plans/jvm-backend-00-master.md)):
plain Java 27, compiled by the pinned JDK (`deps/versions.env` `JDK_*`, fetched by
`cmake/EcoJdk.cmake`) with no build tool and no third-party library.

| Directory | Contents | Owner |
|---|---|---|
| `runtime/src/eco/runtime/` | runtime core: values, closures (`Closure`, `Pap`), heap shapes, arrays by kind (`JsArrays`), equality, printer, entry, the kernel hooks | phase 1 sub-plan 03, phase 3, phase 4 sub-plans 02, 05, 06 |
| `kernel/src/eco/kernel/elm/` | the elm/* kernels (core, bytes, json, regex, time, url, parser, http, virtual-dom/html, file, browser) | phase 1 sub-plan 06, phase 2 sub-plan 04 |
| `kernel/src/eco/kernel/eco/` | the eco/kernel, eco/system and eco/experimental kernels, and the eco/system manager hooks | phase 2 sub-plan 05 |
| `kernel/src/eco/kernel/platform/` | event loop, holds, tasks, effect managers, subscriptions, ports, flags | phase 2 sub-plan 02 |
| `kernel/src/eco/kernel/io/` | service machinery: Errno, handle tables, Posix (FFM), Signals, streams, files, processes, sockets, TLS, HTTP server and client, WebSocket | phase 2 sub-plans 02, 05 |
| `kernel/tools/` | `KernelTwins.java`: generates the kernel twin table at build time (`design_docs/jvm-backend/closures-and-calls.md §14`) | phase 4 sub-plan 07 |
| `tools/boxcensus/` | the box census agent (target `jvm-box-census`; its `README.md`) | phase 4 sub-plan 01 |
| `test/` | self-tests and the E2E runner's port hosts (`test/hosts/`) | the owners above |
| `bootstrap/` | the compiler's self-build on the JVM (targets) | phase 2 sub-plan 09 |

The rules every kernel follows are the `JVM_*` rows of `design_docs/invariants.csv` and
`design_docs/theory/backend/jvm-backend.md`; the platform API is `design_docs/jvm-backend/kernels-and-platform.md §2`.

Targets (`jvm/CMakeLists.txt`, configured when `ECO_JVM_BACKEND` is ON, the default on Linux):
`jvm-jdk` fetches the JDK into `build/toolchain/jdk/`, `jvm-runtime` builds
`build/jvm/eco-runtime.jar` (stored, uncompressed, with the kernel twin table as
`META-INF/eco/kernel-twins.tsv`; `jvm-kernel-twins` is an alias), `jvm-selftest` compiles and runs the
self-tests, `jvm-box-census` builds `build/jvm/eco-box-census.jar`.
