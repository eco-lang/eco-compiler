---
status: done
updated: 2026-12-12
---

# JVM backend 01 — toolchain: pinned JDK 27, layout, CMake targets

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md). Research: `design_docs/jvm-backend/README.md` §3.3.

## Goal

A pinned, repeatably fetched JDK 27 available to every later phase, and the CMake targets that
build the Java sources. The container has only a Java 21 JRE (no `javac`), which cannot load
major-71 classes.

## Work

1. **Pin.** Add to `deps/versions.env`, following its comment and `KEY=VALUE` conventions:
   `JDK_FEATURE=27`, `JDK_VERSION=27.0.1.1+4`, and per-platform URL-safe build id and SHA-256 for
   linux x64 (`005e57ee860978acfeeff1be2b30f770664fe2b941e9b803c61c76992086d107`), linux aarch64,
   mac aarch64 and windows x64 (values in R4 §6; re-verify each against the Adoptium API before
   writing). Teach `cmake/EcoVersions.cmake` to expose them as `ECO_PIN_JDK_*`, and
   `scripts/deps.sh` to list/check them if it enumerates keys.
2. **Fetch.** New `cmake/EcoJdk.cmake`: download the Temurin JDK tarball for the host, verify the
   SHA-256, unpack to `build/toolchain/jdk/`, and export `ECO_JAVA`, `ECO_JAVAC`, `ECO_JAR`
   (cache variables). Follow the `eco_fetch` URL+hash pattern in
   `compiler/cmake/toolchain.cmake`. A preinstalled JDK is used instead only when
   `-DECO_JDK_HOME=<dir>` is given and its `release` file says feature 27. Fetching is lazy:
   it happens when a `jvm-*` target is built, not at configure time for people who never build
   the JVM backend (option `ECO_JVM_BACKEND`, default ON on Linux; when OFF no `jvm-*` target
   exists).
3. **Docker.** Add an `INSTALL_JDK` layer to `docker/eco-dev.Dockerfile` that installs the same
   pinned Temurin 27 under `/opt/jdk-27` and sets `ECO_JDK_HOME`. Leave the existing TLA Java 21
   layer alone. Do not edit `.github/workflows` (ask the user first; see memory).
4. **Layout.** Create `jvm/runtime/src`, `jvm/kernel/src`, `jvm/test`, each with a short
   `design_docs/jvm-backend/strings-bytes-lists.md §4` naming its owner sub-plan, and a top-level `jvm/CMakeLists.txt` added from the
   root `CMakeLists.txt` under `ECO_JVM_BACKEND`.
5. **Targets** (in `jvm/CMakeLists.txt`):
   - `jvm-runtime`: `javac --release 27 -Xlint:all -Werror -d build/jvm/classes` over
     `jvm/runtime/src` and `jvm/kernel/src`, then `jar` to `build/jvm/eco-runtime.jar`.
     Sources are globbed with `CONFIGURE_DEPENDS`.
   - `jvm-selftest`: compiles `jvm/test` against the jar and runs each self-test `main`.
   - Placeholders are fine while the source directories are empty: the target must succeed with
     zero sources (skip `javac` when the list is empty).
6. **Smoke test.** A `jvm/test/Smoke.java` that prints `Runtime.version().feature()`; the target
   asserts it prints 27.

## Not in this phase

The `eco-jvmc` target (sub-plan 04/05), the E2E target (07), CI workflow changes.

## Done when

- `cmake --preset build && cmake --build build --target jvm-selftest` fetches the JDK, builds
  and prints feature 27.
- A second configure+build does not download again.
- `cmake --build build --target eco` is unaffected (no new work, no new dependency).

## Owner and files

One agent. Owns: `deps/versions.env` (JDK keys only), `cmake/EcoVersions.cmake`,
`cmake/EcoJdk.cmake`, `scripts/deps.sh`, `docker/eco-dev.Dockerfile`, root `CMakeLists.txt`
(one `add_subdirectory`), `jvm/CMakeLists.txt`, `jvm/**/README.md`, `jvm/test/Smoke.java`.
