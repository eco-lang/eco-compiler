---
status: partial
updated: 2026-12-18
remaining: "Step 6: run docker/build-jvm-dist.sh and a full `docker build -f docker/jvm-build.Dockerfile` on a host with Docker (the agent container has none); until then the musl compile of EcoJvmDriverStatic, the Alpine JDK and every smoke stage are untested. Then close plans/jvm-phase2-08-driver.md's full-bootstrap item."
---

# A static musl `eco` bundle with `.jar` output (experimental, ad hoc)

## Goal

A second distribution bundle, built only by hand: the static musl `eco` of the release bundle, with
the JVM backend linked in, so that `eco make src/Main.elm --output=app.jar` writes a jar that any
Java 27 runs (`java -jar app.jar`). It is built by `docker/build-jvm-dist.sh` from
`docker/jvm-build.Dockerfile`, apart from the standard release build (`docker/build-dist.sh`,
`docker/static-build.Dockerfile`, CI), which this work leaves alone. It is for trying out JVM output on
the side. It will be merged into the standard bundle once the JVM backend stops being experimental.

This is option A of the discussion of 2026-12-18. The bundle has no compiler running on the JVM and
no Java runtime: making a jar needs no JDK (`docs/jvm-backend.md`). Running one needs Java 27 or
later on the user's machine.

## Facts this rests on

- The JVM lowering a native `eco` uses is `EcoJvmDriverStatic` (C++ over MLIR's IR and parser
  libraries, no LLVM code generation). `eco_apply_unified_link` (`compiler/CMakeLists.txt`) links it
  in whole when the target exists, i.e. when `ECO_JVM_BACKEND` is on. The `release` preset sets
  `ECO_JVM_BACKEND=OFF` (decision D4 of `plans/jvm-source-layout-and-build.md`, "until a release
  ships it").
- `eco` finds the runtime jar it copies into every program jar as `ECO_JVM_RUNTIME_JAR`, else
  `$ECO_RUNTIME_DIR/jvm/eco-runtime.jar`, else `<exe>/../lib/eco-runtime/jvm/eco-runtime.jar`, else
  the build tree's (`EcoJvmNativeAPI.cpp`). No install rule places the jar yet. That is one of the
  remaining items of `plans/jvm-phase2-08-driver.md`.
- `eco-runtime.jar` is built by `jvm-runtime`, which is not in `ALL`, with `javac` from the pinned
  JDK (`cmake/EcoJdk.cmake`). The pinned Temurin archives are glibc builds, which do not run on the
  Alpine (musl) builder. Temurin publishes an `alpine-linux` x64 JDK of the same release:
  `OpenJDK27U-jdk_x64_alpine-linux_hotspot_27.0.1.1_4.tar.gz`, sha256
  `5ac34cbeed56fba0456cf94d1d8df3568ab852e196f54abf5172257f3d167dda` (api.adoptium.net and the
  release's `.sha256.txt` agree; checked 2026-12-18).
- The bytes of a jar do not depend on the host, so the musl JDK builds the same `eco-runtime.jar` as
  the glibc one.

## Decisions

- **J1. A new preset, `release-jvm`.** It inherits `release` and changes only `binaryDir`
  (`build-static-jvm`), `ECO_JVM_BACKEND=ON`, `ECO_BUNDLE_NAME=eco-jvm`, and (J8)
  `ECO_BUNDLE_EXE_NAME=eco-jvm` and `ECO_BUNDLE_TOOLS=OFF`, and (J9) `ECO_BUNDLE_NATIVE_OUTPUT=OFF`.
  `release` stays as it is.
- **J2. The musl JDK is pinned like the others.** Add `JDK_SHA256_ALPINE_X64` to
  `deps/versions.env`, the platform `ALPINE_X64` (Adoptium `alpine-linux x64`) to `scripts/deps.sh`,
  and a row in `cmake/EcoJdk.cmake` that is chosen on an x86_64 Linux host whose C library is musl
  (`/lib/ld-musl-x86_64.so.1` exists). The JDK runs on the host, so it is the host's C library that
  matters, not `ECO_STATIC_MUSL`. A glibc host keeps the `linux` row and nothing changes for it.
  The Dockerfile itself installs the same pinned archive in its own layer, before `COPY . .`, and
  sets `ECO_JDK_HOME`, so the 140 MB download is not repeated for every build version (review
  item 5). The `EcoJdk.cmake` row serves any other musl host, such as the static-dev image.
- **J3. Install rule.** Under `ECO_STATIC_MUSL` with `ECO_JVM_BACKEND` on, the `Bundle` component
  installs `${ECO_JVM_RUNTIME_JAR}` as `lib/eco-runtime/jvm/eco-runtime.jar`. `jvm-runtime` stays
  out of `ALL`, so whoever packages must build it first (the Dockerfile does). An install with
  the jar missing stops with an error that names the `jvm-runtime` target. Without the JVM
  backend, nothing changes.
- **J4. Bundle name.** A cache variable `ECO_BUNDLE_NAME` (default `eco`) names the CPack package:
  `<name>-<version>-x86_64-linux-musl.{tar.gz,zip}` and `<name>_<version>_amd64.deb`, with the
  Debian package name `<name>`. Both packages install `/usr/local/lib/eco-runtime` and
  `/usr/local/share/eco`, so a deb named anything other than `eco` declares `Conflicts: eco` and
  `Replaces: eco`; it also declares `Provides: eco` only if its binary is `bin/eco` (not so for
  eco-jvm since J8). Going back to `eco` means `dpkg -r eco-jvm` first. With the default, the standard
  bundle's names are unchanged (`cmake/CPackProjectConfig.cmake`'s hard-coded `eco_` becomes the
  Debian package name).
- **J5. `docker/jvm-build.Dockerfile`.** Stages:
  1. `llvm`: `FROM ${LLVM_IMAGE}`, the same pinned musl LLVM image as the standard build.
  2. `eco-jvm-builder` (Alpine, same digest and packages as `static-build.Dockerfile`'s
     `eco-builder`, including RapidCheck). Configure `release-jvm` and build
     `eco jvm-runtime eco-jvmc all` (`all`, which still has eco-run and eco-test, because `package`
     depends on it), with its own ccache mount (`id=ccache-jvm`), so the
     standard build's cache is not evicted. Check that `eco` and `eco-jvmc`
     have no `NEEDED` entries. Run `package`, then the smoke tests on the extracted bundle:
     `bin/` holds `eco-jvm` alone, stripped and with no `NEEDED` entries, and
     `lib/eco-runtime/jvm/eco-runtime.jar` is present. During these tests the build tree's
     `eco-runtime.jar` is moved aside. It is `eco`'s last fallback (`ECO_JVM_RUNTIME_JAR_BUILD_PATH`), so
     without that a bundle missing its jar would still pass. `test/elm`'s `AddTest` becomes a jar
     (`--optimize --debug`, three tries for package downloads), and `java -XX:+UseSerialGC -jar`
     prints `AddTest: 42` (on standard error, as `Debug.log` writes) with exit 0 and no JVM warning. The bundled `share/eco/examples/system` `Hello.elm` becomes a
     jar and prints `Hello World!`. `ECO_JVM_RUNTIME_JAR=/nonexistent/...` is a `JVM LOWERING ERROR`. A native
     `--output=hello` is refused with the jar-only message and writes nothing (J9). Then
     `run-eco-jar-output-tests` runs from the build tree, which checks byte identity with the
     JavaScript host's jar. The script has no download retries, so the target gets three tries.
  3. `eco-jvm-bundle`: `FROM scratch`, the three archives, for `-o`.
  4. `jvm-glibc-smoke` (`debian:bookworm-slim` with the pinned glibc Temurin, checked against
     `JDK_SHA256_LINUX_X64`). This is the last stage, so a plain `docker build` runs it. The
     extracted tar.gz's `eco-jvm` makes the `AddTest` and system `Hello` jars on a glibc host, and the
     glibc JVM runs them.

  This bundle has no Stage D glibc link-input tree, so it has no `.so` or `.node` outputs. It also
  skips the standard build's eco-run JIT, JITLink, TLS and memfuncs smoke tests: they do not depend
  on the JVM backend, and the standard bundle covers them.
- **J6. `docker/build-jvm-dist.sh`.** This is `build-dist.sh` for the new Dockerfile, with target
  `eco-jvm-bundle`, output `./dist` (beside the standard bundles; the `eco-jvm` names do not
  clash; changed from `./dist-jvm` by the user, 2026-12-18) and its own build counter `.build-number-jvm`, so the
  standard builds' numbering does not move. The version has the same form,
  `<version.txt>~b<N>.g<hash>[.dirty]`. `.build-number-jvm` is added to
  `.gitignore`. `build-static-jvm/` and both counters go in `.dockerignore`. CI does
  not run it.
- **J7. Docs.** `docs/jvm-backend.md` gets a "Static bundle (experimental)" section, and its
  Limitations bullet about the uninstalled jar is corrected. `docs/building.md` gets a pointer to
  the section, and the top-level `CMakeLists.txt` presets comment names `release-jvm`. `plans/jvm-phase2-08-driver.md`'s `remaining` drops the
  install rule. Its "verify on a full-bootstrap `eco`" item is done once the Docker build's
  `run-eco-jar-output-tests` has passed on the host.
- **J8. Binaries (user, 2026-12-18, after the first host build).** The bundle's `bin/` holds only
  `eco-jvm`: `eco` installed under that name, and no `eco-run` (95 MB) or `eco-test`. Two cache
  variables, defined beside the backend options so `compiler/` and `eco-test/` see them:
  `ECO_BUNDLE_EXE_NAME` (default `eco`) and `ECO_BUNDLE_TOOLS` (default `ON`: eco-run, eco-test and
  the `eco/test` package). Under another name `eco` is installed with `install(PROGRAMS … RENAME)`,
  which CPack's strip does not reach, so an `install(CODE)` strips it. `eco-jvm run` and
  `eco-jvm test` report that eco-run or eco-test is not installed.
- **J9. Jars only (user, 2026-12-18).** To shrink the bundle, `ECO_BUNDLE_NATIVE_OUTPUT` (default
  `ON`; `OFF` requires `ECO_JVM_BACKEND`) leaves out every native link input: the system and
  vendored archives, `mimalloc.o`, `memfuncs.o`, the crt objects, `ld.lld`, the project archives, the
  Stage D glibc tree and `include/eco`. `lib/eco-runtime` then holds `jvm/eco-runtime.jar` alone;
  `share/eco` (packages, examples, notices) stays. Without the inputs, `resolveFile` would fall back
  to the build tree's paths and fail at link time with a confusing error, so `EcoBootConfig.h` gets
  `nativeOutput` (false here), and `eco_native_lower_and_link[_bytes]` refuse at once with "this eco
  bundle writes .jar output only". These are called only by eco's kernel (`NativeDriver.cpp`), so
  the build's own lowering tools are unaffected; the build tree's `eco` in `build-static-jvm` refuses
  native output too, which nothing there needs (`run-eco-jar-output-tests` makes jars). The
  builder's smoke test now checks the refusal and the contents of `lib/eco-runtime` in place of the
  native Hello. The `eco` binary itself keeps the native backend (it cannot be built without it).

## Review (2026-12-18)

An adversarial review checked every fact above against the code and found no blocker. Its
fixes are folded into J2, J4, J5, J6 and J7: the missing-jar test and the build-tree fallback, the
Debug output on standard error, retries for `run-eco-jar-output-tests`, a separate ccache, the JDK
in its own layer, `Provides: eco`, the stale docs and the `deps.sh jdk` risk.

## Steps

1. J2: pin, `deps.sh` platform and `EcoJdk.cmake` row. Check: `scripts/deps.sh check` passes.
2. J4 and J3 in `CMakeLists.txt` and `cmake/CPackProjectConfig.cmake`.
3. J1 in `CMakePresets.json`. Check: `cmake --list-presets` lists `release-jvm`.
4. J5 Dockerfile, J6 script and ignore files.
5. J7 docs, and this plan's status.
Steps 1-5 were done on 2026-12-18. A trial configure of `release-jvm` on the glibc dev image (with
`-DECO_ALLOW_NONPORTABLE_LD=ON`, because the dev LLVM has no static `ld.lld`) passes. It
generates the jar install rule and names the package `eco-jvm-0.3.0-x86_64-linux-musl`, Debian
package `eco-jvm` with `Conflicts`/`Replaces: eco`.

J8 was added after the first host build (bin/ had eco, eco-run and eco-test); a trial configure
shows the install of `bin/eco-jvm` with its strip, no eco-run or eco-test, and no `Provides`.
J9 followed: a trial configure of `release-jvm` installs only `bin/eco-jvm`, `share/eco` and
`lib/eco-runtime/jvm/eco-runtime.jar`, with `nativeOutput = false`; `release` still installs every
native input, with `nativeOutput = true`. `EcoNativeDriver.cpp` compiles with the guard.

6. Host check (Docker is not available in the agent's container): `docker/build-jvm-dist.sh`, then
   `docker build -f docker/jvm-build.Dockerfile --build-arg LLVM_IMAGE=... .` for every smoke stage.
   This plan stays `partial` until that has passed.

## Risks

- `EcoJvmDriverStatic` has never been compiled against musl and libc++. Its sources are standard
  C++20 over MLIR, as the native driver's are, so a failure is likely to be small. The Docker build
  is the first test.
- The static `eco` grows by the JVM lowering (several MB). Nothing measures that yet. The size is
  printed in the build log.
- Adding `ALPINE_X64` to `scripts/deps.sh`'s `jdk_platforms` means `deps.sh jdk N` stops ("pin by
  hand") whenever Temurin's Alpine build of the newest release lags behind the other platforms.
  Fall back to pinning by hand, or drop the platform for that pin.
- The bundled `eco` carries the build tree's jar path (`/eco/build-static-jvm/jvm/eco-runtime.jar`)
  as its last fallback, as every build does. It is harmless on a user's machine.
- The Temurin Alpine JDK may need packages the builder lacks. The builder has `build-base`
  (libstdc++, libgcc) and `zlib`. `javac` failing to start would show it at once.
