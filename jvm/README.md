# JVM backend: Java sources

The Java half of the JVM backend ([plans/jvm-backend-00-master.md](../plans/jvm-backend-00-master.md)):
plain Java 27, compiled by the pinned JDK (`deps/versions.env` `JDK_*`, fetched by
`cmake/EcoJdk.cmake`) with no build tool and no third-party library.

| Directory | Contents | Owner |
|---|---|---|
| `runtime/src/eco/runtime/` | runtime core | sub-plan 03 |
| `kernel/src/eco/kernel/elm/` | elm/core kernel | sub-plan 06 |
| `test/` | self-tests | sub-plans 03 and 06 |

Targets (`jvm/CMakeLists.txt`, configured when `ECO_JVM_BACKEND` is ON, the default on Linux):
`jvm-jdk` fetches the JDK into `build/toolchain/jdk/`, `jvm-runtime` builds
`build/jvm/eco-runtime.jar`, `jvm-selftest` compiles and runs the self-tests.
