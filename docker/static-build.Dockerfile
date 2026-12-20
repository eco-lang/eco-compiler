# syntax=docker/dockerfile:1
# ============================================================================
# Stage B — fully-static `eco` binary (MUSL + libc++) — plus Stage D hybrid
# link profiles: the bundle also carries a glibc-ABI link-input tree
# (lib/eco-runtime/glibc/) so the installed eco can link `.so`/`.node`
# outputs that load into stock (glibc) hosts. See
# plans/static-link-eco-binary.md (Stage B) and
# plans/stage-d-hybrid-link-profiles.md (Stage D).
#
# Produces a single `eco` executable with ZERO shared-library dependencies
# (verified below with `readelf -d`). Stages:
#
#   1. llvm          — FROM ${LLVM_IMAGE}: docker/llvm-alpine.Dockerfile's
#                      image, LLVM + MLIR from source at the llvm-project
#                      commit deps/versions.env pins, MUSL + libc++.
#   2. glibc-runtime — FROM debian:bookworm, self-contained: apt toolchain +
#                      LLVM runtime statics from apt (libc++-14-dev etc. —
#                      mirroring how the musl side takes libc++ from Alpine
#                      apk). Compiles the glibc-ABI, verified-PIC archive set
#                      (project archives + dep statics + CRT objects) that
#                      the bundle's `.so`/`.node` links consume; staged at
#                      /out/glibc-runtime-tree. No MLIR/LLVM source image:
#                      the archive-only configure gates MLIR off entirely.
#   3. eco-builder   — build the static `eco` against the MUSL LLVM using the
#                      release preset; merge the glibc tree into the bundle;
#                      package + Alpine smoke tests.
#   4. eco-static    — FROM scratch; ships just the binary.
#   5. eco-bundle    — FROM scratch; ships the .tar.gz/.zip/.deb bundles.
#   6. glibc-smoke   — FROM debian:bookworm-slim; builds and runs `.node` and
#                      `.so` outputs from the packaged bundle under stock
#                      glibc Node 22 / gcc, plus the ELF contract assertions.
#                      LAST stage on purpose: a plain `docker build` (no
#                      --target) runs every smoke gate.
#
# PREREQUISITE IMAGE — one, as before Stage D (the debian LLVM image remains
# dev-environment-only): the pinned musl LLVM, which the llvm-build workflow
# publishes and local-dev/build-images.sh --static pulls (or builds, with
# --local). Pass it as LLVM_IMAGE (no default, so a forgotten one fails):
#   L="$(scripts/deps.sh artifact alpine)"
# Build + run all smoke gates (fast — pulls /opt/llvm-mlir from the images):
#   docker build -f docker/static-build.Dockerfile --build-arg LLVM_IMAGE="$L" .
# Extract the bundles (cached if the smoke build above already ran;
# docker/build-dist.sh does this with a build version):
#   docker build -f docker/static-build.Dockerfile --build-arg LLVM_IMAGE="$L" \
#     --target eco-bundle -o ./dist .
# Extract just the binary:
#   docker build -f docker/static-build.Dockerfile --build-arg LLVM_IMAGE="$L" \
#     --target eco-static -t eco-static .
#   id=$(docker create eco-static); docker cp "$id:/eco" ./eco; docker rm "$id"
#
# Toolchain facts (eco-builder stage only — LLVM-stage facts live in
# docker/llvm-alpine.Dockerfile):
#   - libcurl and libzip are vendored by CMake via FetchContent under
#     ECO_STATIC (Alpine ships no `libzip-static`), so they are NOT installed
#     as packages — the vendored builds need only openssl + zlib statics.
# ============================================================================

# alpine:3.21 pinned by digest for reproducibility (risk register: "pin the
# base image SHA, not just alpine:edge"). Captured 2026-05-25. Kept in lockstep
# with docker/llvm-alpine.Dockerfile / docker/static-dev.Dockerfile.
ARG ALPINE_DIGEST=sha256:48b0309ca019d89d40f670aa1bc06e426dc0931948452e8491e3d65087abc07d

# ============================================================================
# Stage 1: pre-built LLVM + MLIR (Alpine / MUSL + libc++)
# Produced by docker/llvm-alpine.Dockerfile; passed as --build-arg
# LLVM_IMAGE="$(scripts/deps.sh artifact alpine)".
# ============================================================================
ARG LLVM_IMAGE

# Base image for the Stage D glibc-runtime stage (used at the FROM below).
# Declared HERE, in the global scope before the first FROM, because Docker
# only resolves ARGs in a FROM line when they are declared ahead of the
# first FROM — an ARG declared between stages is "undeclared" for FROM
# purposes and expands to empty ("base name should not be blank"). Same
# reason ALPINE_DIGEST lives up here though it's first used much later.
# debian:bookworm; bump deliberately, in lockstep with eco-dev if desired.
ARG DEBIAN_IMAGE=debian:bookworm

FROM ${LLVM_IMAGE} AS llvm

# ============================================================================
# Stage 2: compile the glibc-ABI link-input set (Stage D, step 2 of
# plans/stage-d-hybrid-link-profiles.md).
#
# SELF-CONTAINED: plain debian:bookworm + apt (plus apt.llvm.org). No
# LLVM/MLIR source image — the archive-only configure
# (ECO_GLIBC_OUTPUT_RUNTIME) gates off find_package(MLIR) and every MLIR
# target, and the LLVM runtime statics (libc++/libc++abi/libunwind/compiler-rt
# builtins) come from apt packages, mirroring exactly how the musl side takes
# them from Alpine apk (`libc++-static compiler-rt`). The archives this stage
# compiles are built with apt clang either way; nothing from an LLVM source
# build ever shipped.
#
# Version notes:
#   - LLVM 21 from apt.llvm.org, not bookworm's own LLVM 14: the runtime uses
#     std::atomic_ref, which libc++ only has from LLVM 19. Same major as the
#     musl side's LLVM-21 libc++; the glibc floor stays bookworm's, since
#     apt.llvm.org builds its bookworm packages against bookworm's glibc. The
#     repo key is checked by fingerprint (the key file is re-issued when its
#     expiry moves, so a file hash would break the build the way tla2tools'
#     did). The repo floats within 21.x point releases; older ones are dropped.
#   - libunwind-21-dev is the LLVM unwinder; plain `libunwind-dev` is the
#     nongnu implementation and must NOT be used (cmake/LLVMLibunwind.cmake
#     hard-rejects it via the __libunwind_config.h marker).
#   - PIC-ness of the distro archives is NOT assumed: the staging target's
#     trial-link audit (cmake/GlibcRuntimeAudit.cmake) gates every archive.
# ============================================================================
# DEBIAN_IMAGE is declared in the global scope near the top (next to
# LLVM_IMAGE) — Docker requires FROM-arg declarations ahead of the first
# FROM. Override with --build-arg DEBIAN_IMAGE=... (e.g. a digest pin).
FROM ${DEBIAN_IMAGE} AS glibc-runtime
ARG DEBIAN_FRONTEND=noninteractive
ARG LLVM_APT_MAJOR=21
ARG LLVM_APT_SIGNER_FPR=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421

# apt.llvm.org for bookworm, its signing key checked by fingerprint.
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl gnupg \
 && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key -o /tmp/llvm.key \
 && gpg --show-keys --with-colons /tmp/llvm.key | grep -q "^fpr:::::::::${LLVM_APT_SIGNER_FPR}:" \
 && gpg --dearmor -o /usr/share/keyrings/apt.llvm.org.gpg /tmp/llvm.key \
 && rm /tmp/llvm.key \
 && echo "deb [signed-by=/usr/share/keyrings/apt.llvm.org.gpg] https://apt.llvm.org/bookworm/ llvm-toolchain-bookworm-${LLVM_APT_MAJOR} main" \
      > /etc/apt/sources.list.d/apt.llvm.org.list \
 && rm -rf /var/lib/apt/lists/*

# Toolchain + link-input sources:
#   - build-essential/clang-21/lld-21: compilers + ld.lld for the PIC audit;
#     the glibc/gcc CRT objects (crti.o/crtbeginS.o/...) are discovered from
#     this gcc install at configure time. /usr/lib/llvm-21/bin goes first on
#     PATH so the `build` preset's plain clang/clang++ are LLVM 21.
#   - libssl-dev: eco-kernel does find_package(OpenSSL REQUIRED) under
#     the vendored-statics path (Debian's OpenSSL 3 statics are PIC).
#   - zlib1g-dev: headers for the vendored curl/libzip builds (the libz.a
#     archive itself is vendored by CMake — Debian's is NOT PIC).
#   - libc++-21-dev libc++abi-21-dev libclang-rt-21-dev libunwind-21-dev:
#     the LLVM runtime statics the .so/.node links embed.
RUN apt-get update && apt-get install -y --no-install-recommends \
      git build-essential python3 pkg-config \
      cmake ninja-build clang-${LLVM_APT_MAJOR} lld-${LLVM_APT_MAJOR} \
      libssl-dev zlib1g-dev \
      libc++-${LLVM_APT_MAJOR}-dev libc++abi-${LLVM_APT_MAJOR}-dev \
      libclang-rt-${LLVM_APT_MAJOR}-dev libunwind-${LLVM_APT_MAJOR}-dev \
 && rm -rf /var/lib/apt/lists/*
ENV PATH=/usr/lib/llvm-${LLVM_APT_MAJOR}/bin:$PATH

WORKDIR /eco
COPY . .

# Archive-only configure: ECO_GLIBC_OUTPUT_RUNTIME=ON gates off compiler/,
# test/, rapidcheck AND the whole MLIR half of runtime/src/codegen (this
# image has no node/pnpm/rapidcheck/MLIR and must not need them);
# ECO_STATIC=ON is required because the vendored libcurl_static/zip targets
# only exist under it. ECO_JVM_BACKEND=OFF because this stage installs no
# JDK and must not configure runtime/jvm (which the build preset otherwise
# enables by default on Linux). LLVM_INSTALL_PREFIX points the libunwind +
# runtime-statics discovery at the apt layout. The eco-glibc-runtime-tree
# target compiles the link-relevant project archives (runtime, embed entry,
# node glue, 22 ElmKernel_* + 9 EcoKernel_*) plus the vendored curl/zip/zlib
# statics, harvests the configure-discovered glibc/gcc CRT objects and apt
# LLVM runtime statics, PIC-audits every staged archive, computes the glibc
# floor, and stages the result at ECO_GLIBC_RUNTIME_TREE_OUT (consumed by
# the eco-builder stage below via COPY --from).
RUN cmake --preset build -B build-glibc-runtime \
      -DECO_STATIC=ON \
      -DECO_GLIBC_OUTPUT_RUNTIME=ON \
      -DECO_JVM_BACKEND=OFF \
      -DLLVM_INSTALL_PREFIX=/usr/lib/llvm-${LLVM_APT_MAJOR} \
      -DECO_GLIBC_RUNTIME_TREE_OUT=/out/glibc-runtime-tree
RUN cmake --build build-glibc-runtime --target eco-glibc-runtime-tree \
 && ls -l /out/glibc-runtime-tree

# ============================================================================
# Stage 3: build the static eco against the MUSL LLVM
# ============================================================================
FROM alpine@${ALPINE_DIGEST} AS eco-builder

# Toolchain + the static system archives the eco link consumes:
#   libc++ / -dev / -static, compiler-rt  -> C++ runtime, libc++abi, builtins
#   llvm-libunwind                        -> shared unwinder for the copied
#                                            /opt/llvm-mlir tools (mlir-tblgen)
#   llvm-libunwind-static                 -> libunwind.a for eco's -static
#                                            link (-unwindlib=libunwind)
#   openssl-dev / openssl-libs-static     -> TLS backend for vendored libcurl
#   zlib-dev / zlib-static                -> deflate for vendored libcurl/libzip
#   binutils                              -> /usr/bin/ld for AOT (Gate-B) and
#                                            the bfd fallback (ECO_LINK_WITH_BFD)
#   nodejs / npm (+ pnpm)                 -> the Elm/Guida compiler self-build
# libcurl and libzip are intentionally absent — vendored via FetchContent.
RUN apk add --no-cache \
      git build-base cmake samurai python3 \
      clang lld ccache \
      musl-dev linux-headers \
      libc++ libc++-dev libc++-static compiler-rt \
      llvm-libunwind llvm-libunwind-static \
      openssl-dev openssl-libs-static \
      zlib-dev zlib-static \
      binutils \
      zip \
      nodejs npm \
 && npm install -g pnpm

# ccache for the eco compile below. CCACHE_DIR is a BuildKit cache mount on the
# `cmake --build` step, persisted across CI runs by the buildkit-cache-dance in
# linux-aot.yml's bundle job; a cold mount just compiles from scratch (never a
# build failure). MAXSIZE caps it well under the 10 GB repo cache budget.
ENV CCACHE_DIR=/ccache
ENV CCACHE_MAXSIZE=2G

# RapidCheck: the top-level CMakeLists.txt does find_package(rapidcheck
# REQUIRED) for the test tree, and `cmake --build … --target
# package` builds `all` (including `test`, which links librapidcheck.a). Build
# rapidcheck with -stdlib=libc++ so its objects share the libc++ ABI used by
# the rest of the Stage B link — Alpine's clang otherwise picks up libstdc++
# headers via the gcc install from `build-base`, producing GCC-only ABI symbols
# (std::__cxx11::basic_string<...>, std::_Rb_tree_*, std::__exception_ptr::*)
# that don't resolve against libc++. This stage is throwaway, so the larger
# rapidcheck.a doesn't bloat the final scratch artifact.
RUN git clone --depth=1 https://github.com/emil-e/rapidcheck.git /tmp/rapidcheck \
 && cmake -S /tmp/rapidcheck -B /tmp/rapidcheck/build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=clang \
      -DCMAKE_CXX_COMPILER=clang++ \
      -DCMAKE_CXX_FLAGS=-stdlib=libc++ \
 && cmake --build /tmp/rapidcheck/build \
 && cmake --install /tmp/rapidcheck/build \
 && rm -rf /tmp/rapidcheck

COPY --from=llvm /opt/llvm-mlir /opt/llvm-mlir
# The release LLVM is built without assertions (master ruling M31 U4; plans/eco-run-jit-01-baselines.md step 0).
RUN echo "LLVM assertions: $(/opt/llvm-mlir/bin/llvm-config --assertion-mode)"

# Stage D: the glibc link-input tree built by the glibc-runtime stage above.
# The release configure below points ECO_GLIBC_RUNTIME_TREE at it; the
# Bundle install rules merge it into the package as lib/eco-runtime/glibc/
# so the installed eco can link `.so`/`.node` outputs
# (plans/stage-d-hybrid-link-profiles.md, step 3).
COPY --from=glibc-runtime /out/glibc-runtime-tree /opt/eco-glibc-runtime

ENV CMAKE_PREFIX_PATH=/opt/llvm-mlir
ENV PATH=/opt/llvm-mlir/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
# The Elm/Guida bootstrap is memory-hungry; match the main dev image.
ENV NODE_OPTIONS=--max-old-space-size=12000

WORKDIR /eco
COPY . .

# Tools for sub-plan 08's private libunwind copy (plans/eco-run-jit-15-tooling-and-release.md).
RUN command -v ld.lld && command -v llvm-objcopy \
 && ls /opt/llvm-mlir/lib/*/libunwind.a /opt/llvm-mlir/lib/libunwind.a /usr/lib/libunwind.a 2>/dev/null \
      | head -1 | grep -q . \
 || { echo "FATAL: ld.lld, llvm-objcopy or libunwind.a missing (EcoPrivateUnwind)" >&2; exit 1; }

# Optional release version. When set (e.g. --build-arg ECO_VERSION=1.2.3) it
# stamps BOTH the bundle archive names and `eco --version` via the CMake
# ECO_VERSION_OVERRIDE knob. When empty, the build falls back to the baseline
# in version.txt — .git is excluded from the context, so the usual
# -dev-<git hash> suffix cannot apply here.
ARG ECO_VERSION=

# Configure + build only the eco binary. The musl preset sets ECO_STATIC,
# ECO_STATIC_MUSL, ECO_LINK_WITH_BFD=OFF and the -static libc++ link flags.
# binaryDir is `build-static/` (see CMakePresets.json) so the in-container
# musl build doesn't collide with a host glibc `build/` in the bind mount.
# ECO_GLIBC_RUNTIME_TREE (Stage D) points the Bundle install rules at the
# glibc link-input tree copied from the glibc-runtime stage; without it the
# bundle still builds, but `.so`/`.node` outputs fail with the capability
# error (asserted by the Alpine smoke below).
RUN if [ -n "$ECO_VERSION" ]; then \
        cmake --preset release \
              -DCMAKE_C_COMPILER_LAUNCHER=ccache \
              -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
              -DECO_GLIBC_RUNTIME_TREE=/opt/eco-glibc-runtime \
              -DECO_VERSION_OVERRIDE="$ECO_VERSION"; \
    else \
        cmake --preset release \
              -DCMAKE_C_COMPILER_LAUNCHER=ccache \
              -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
              -DECO_GLIBC_RUNTIME_TREE=/opt/eco-glibc-runtime; \
    fi
# The cache mount is shared (read/write) across the bundle job's docker builds
# and persisted between CI runs by the buildkit-cache-dance step; ccache stats
# afterward make the hit rate visible in the build log.
RUN --mount=type=cache,target=/ccache,sharing=locked \
    cmake --build build-static --target eco eco-test && ccache --show-stats

# Strip, then HARD-FAIL the build if a binary still has any dynamic NEEDED
# entries — the whole point of Stage B is zero-deps executables (eco, and
# eco-test, which `eco test` runs; plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md).
RUN for bin in build-static/compiler/build-kernel/bin/eco build-static/eco-test/eco-test; do \
        strip -s "$bin" \
     && if readelf -d "$bin" 2>/dev/null | grep -q NEEDED; then \
            echo "FATAL: $bin has dynamic NEEDED entries — not fully static:" >&2; \
            readelf -d "$bin" >&2; \
            exit 1; \
        fi \
     && echo "OK: $bin is fully static (no NEEDED entries)" \
     && ls -lh "$bin" || exit 1; \
    done

# eco-run (plans/eco-run-jit-07-host-binary.md, step 7): fully static, no NEEDED entries. The
# Release build's POST_BUILD strip keeps exactly the two GDB JIT symbols; no second strip here
# (plans/eco-run-jit-15-tooling-and-release.md D10, SYS_012). eco-run uses eco's allocator (M17).
RUN --mount=type=cache,target=/ccache,sharing=locked \
    cmake --build build-static --target eco-run \
 && if readelf -d build-static/runtime/src/codegen/eco-run 2>/dev/null | grep -q NEEDED; then \
        echo "FATAL: eco-run has dynamic NEEDED entries" >&2; exit 1; fi \
 && nm build-static/runtime/src/codegen/eco-run | awk '{print $NF}' | sort > /tmp/eco-run.syms \
 && printf '%s\n' __jit_debug_descriptor __jit_debug_register_code | cmp - /tmp/eco-run.syms \
 && a=$(strings build-static/compiler/build-kernel/bin/eco | grep -c '<jemalloc>' || true) \
 && b=$(strings build-static/runtime/src/codegen/eco-run | grep -c '<jemalloc>' || true) \
 && { { [ "$a" -gt 0 ] && [ "$b" -gt 0 ]; } || { [ "$a" -eq 0 ] && [ "$b" -eq 0 ]; } \
      || { echo "FATAL: eco-run's allocator differs from eco's (M17)" >&2; exit 1; }; } \
 && echo "OK: eco-run is static, keeps the two GDB JIT symbols, uses eco's allocator" \
 && ls -l build-static/compiler/build-kernel/bin/eco build-static/runtime/src/codegen/eco-run

# Build the Stage C distribution bundles (.tar.gz + .zip). CPack stages
# the eco binary + lib/eco-runtime/{crt,project,ld.lld,libc.a,…} tree
# defined by the install() rules, then produces both archives.
RUN cmake --build build-static --target package \
 && ls -lh build-static/eco-*-x86_64-linux-musl.tar.gz \
           build-static/eco-*-x86_64-linux-musl.zip \
           build-static/eco_*_amd64.deb

# Smoke test the bundle in-container: extract into /tmp/eco-smoke, scaffold a
# minimal project (elm.json + src/Hello.elm — eco refuses to build without
# elm.json), build Hello.elm against the extracted tree, then verify the
# produced binary is fully static and runs to completion.
#
# Hello.elm is `text "Hello!"` (browser-style Html); on a headless runtime
# it exits non-zero, so the smoke test does not check ./hello's exit code —
# only that it runs without crashing and yields a fully-static ELF.
#
# The build downloads the example's packages from github.com zipballs, which
# fail now and then on hosted runners ("unable to unzip the data"), so eco make
# gets three tries. The braces keep ./hello's exit-code capture inside the &&
# chain: without them a failed eco make fell through to "OK" (rc=127).
RUN mkdir -p /tmp/eco-smoke \
 && tar -xzf build-static/eco-*-x86_64-linux-musl.tar.gz -C /tmp/eco-smoke \
 && cp compiler/examples/elm.json      /tmp/eco-smoke/elm.json \
 && mkdir -p /tmp/eco-smoke/src \
 && cp compiler/examples/src/Hello.elm /tmp/eco-smoke/src/Hello.elm \
 && cd /tmp/eco-smoke \
 && for attempt in 1 2 3; do \
        ./bin/eco make src/Hello.elm --output=hello && break; \
        if [ "$attempt" -eq 3 ]; then \
            echo "FATAL: eco make src/Hello.elm failed 3 times" >&2; exit 1; \
        fi; \
        echo "eco make failed (attempt $attempt of 3); retrying in 30s" >&2; sleep 30; \
    done \
 && test -x ./hello \
 && { hello_rc=0; ./hello >/dev/null 2>&1 || hello_rc=$?; } \
 && if [ "$hello_rc" -eq 139 ] || [ "$hello_rc" -eq 134 ]; then \
        echo "FATAL: hello crashed (rc=$hello_rc — SIGSEGV/SIGABRT)" >&2; exit 1; \
    fi \
 && if readelf -d ./hello 2>/dev/null | grep -q NEEDED; then \
        echo "FATAL: hello produced by bundled eco is not static" >&2; \
        exit 1; \
    fi \
 && echo "OK: bundle smoke test passed — eco produced a static hello binary (rc=$hello_rc)"

# LLVM libc's memory functions (plans/bundle-runtime-performance.md, D): the bundle's
# memfuncs.o must replace musl's in what eco builds (no __memcpy_fwd, the label inside musl's
# memcpy.s, and LLVM libc's namespace present), and must be correct: test/memfuncs is linked
# against the bundle's memfuncs.o ahead of musl's libc.a, as eco links programs, and run.
RUN cd /tmp/eco-smoke \
 && test -f lib/eco-runtime/memfuncs.o \
 && if nm ./hello | grep -q __memcpy_fwd; then \
        echo "FATAL: hello still links musl's memcpy (__memcpy_fwd present)" >&2; exit 1; \
    fi \
 && if ! nm ./hello | grep -q __llvm_libc_eco; then \
        echo "FATAL: hello does not contain LLVM libc's memory functions" >&2; exit 1; \
    fi \
 && clang -O2 -fno-builtin -U_FORTIFY_SOURCE -fno-stack-protector -static \
          /eco/test/memfuncs/memfuncs_check.c \
          lib/eco-runtime/memfuncs.o -o /tmp/memfuncs-check \
 && if nm /tmp/memfuncs-check | grep -q __memcpy_fwd; then \
        echo "FATAL: memfuncs-check still links musl's memcpy" >&2; exit 1; \
    fi \
 && /tmp/memfuncs-check \
 && echo "OK: memfuncs.o replaces musl's memory functions and passes test/memfuncs"

# eco run from the installed tree (plans/eco-run-jit-15-tooling-and-release.md, Step 11): the
# version pair, Hello and Cat from the bundled examples (optimized mode, as every test build; the
# retries are for package downloads, as in the eco make smoke above), and the bundle's sizes.
RUN cd /tmp/eco-smoke && test -x bin/eco-run \
 && v_eco=$(./bin/eco --version) && v_run=$(./bin/eco-run --version | head -1) \
 && if [ "$v_run" != "eco-run $v_eco" ]; then \
        echo "FATAL: eco-run --version '$v_run' does not match eco '$v_eco'" >&2; exit 1; fi \
 && cp -R share/eco/examples/system /tmp/eco-run-smoke && cd /tmp/eco-run-smoke \
 && for attempt in 1 2 3; do \
        out=$(/tmp/eco-smoke/bin/eco run --optimize src/Hello.elm) && break; \
        if [ "$attempt" -eq 3 ]; then echo "FATAL: eco run failed 3 times" >&2; exit 1; fi; \
        echo "eco run failed (attempt $attempt of 3); retrying in 30s" >&2; sleep 30; \
    done \
 && [ "$out" = "Hello World!" ] \
 && out=$(/tmp/eco-smoke/bin/eco run --optimize src/Cat.elm -- elm.json | head -1) \
 && [ "$out" = "{" ] \
 && sh /eco/test/scripts/report-bundle-sizes.sh /tmp/eco-smoke 0 0 \
      "$(ls /eco/build-static/eco-*-x86_64-linux-musl.tar.gz)" \
 && echo "OK: eco run from the installed bundle"

# eco-run runs a program like the static native build does (exit status and stdout), lazily
# and eagerly (plans/eco-run-jit-07-host-binary.md, step 7). Built with --optimize both ways, and
# eco-run runs with --optimize, as the native build is built; its own default is -O0. On glibc
# that starts at -O0 and tiers to -O2; where tiering is off it is -O2 throughout.
RUN cd /tmp/eco-smoke && mkdir -p jitsmoke/src && cd jitsmoke \
 && cp /eco/test/eco-system/elm.json elm.json \
 && printf '%s\n' 'module Main exposing (main)' '' 'import Stream' 'import System' \
      'import Task' '' 'main : Platform.Program System.Environment () ()' 'main =' \
      '    System.simpleProgram' '        (\env ->' \
      '            Stream.logLine "one" env.stdout' \
      '                |> Task.andThen (\_ -> Stream.logLine "two" env.stdout)' \
      '                |> Task.andThen (\_ -> Stream.logLine "three" env.stdout)' \
      '        )' > src/Main.elm \
 && L="--local-package eco/system=/eco/system-kernel --local-package eco/experimental=/eco/experimental-kernel" \
 && for attempt in 1 2 3; do \
        ../bin/eco make src/Main.elm --optimize $L --output=main-aot \
        && ../bin/eco make src/Main.elm --optimize $L --output=main.mlir && break; \
        if [ "$attempt" -eq 3 ]; then echo "FATAL: eco make failed 3 times" >&2; exit 1; fi; \
        echo "eco make failed (attempt $attempt of 3); retrying in 30s" >&2; sleep 30; \
    done \
 && ER=/eco/build-static/runtime/src/codegen/eco-run \
 && aot_rc=0 && { ./main-aot > aot.out || aot_rc=$?; } \
 && jit_rc=0 && { $ER --optimize main.mlir > jit.out || jit_rc=$?; } \
 && eag_rc=0 && { $ER --optimize --eager main.mlir > eag.out || eag_rc=$?; } \
 && [ "$aot_rc" = "$jit_rc" ] && [ "$aot_rc" = "$eag_rc" ] && cmp aot.out jit.out && cmp aot.out eag.out \
 && $ER --optimize --verbose main.mlir 2>&1 >/dev/null | grep -q '^eco-run: lazy: on$' \
 && echo "OK: static musl eco-run runs the smoke program like the native build, lazy and eager (status $jit_rc)"

# eco-run on JITLink in the static musl build (plans/eco-run-jit-11-jitlink.md, step 4): lazy units
# link on compile threads; the eh-frame registration reaches the libunwind that C++ exceptions and
# the GC walk's check mode use (ECO_GC_WALK_CHECK=1 compares both walks at every collection).
RUN cd /tmp/eco-smoke && cp -r /eco/test/elm-bytes elmbytes && cd elmbytes \
 && L="--local-package eco/system=/eco/system-kernel --local-package eco/experimental=/eco/experimental-kernel" \
 && for t in DecodeInsufficientBytesTest DecodeFailTest DecodeLoopTest; do \
      ../bin/eco make src/$t.elm --optimize --debug $L --output=$t.mlir \
      && ECO_JIT_LINKER=jitlink ECO_GC_WALK_CHECK=1 \
         /eco/build-static/runtime/src/codegen/eco-run --optimize $t.mlir > $t.out 2>&1 \
      && grep -q "^$t: " $t.out && ! grep -q -e FATAL -e '\[gc-fp\]' $t.out || exit 1; done \
 && echo "OK: static musl eco-run on JITLink"

# Stage D negative check (plans/stage-d-hybrid-link-profiles.md, step 7.4):
# the extracted bundle must carry the glibc link-input tree, and with it
# deleted a `.node` link attempt must fail with the capability error from
# the driver (EcoNativeDriver.cpp's hasGlibcOutputProfile() gate), not a raw
# link failure. The POSITIVE `.node`/`.so` checks live in the glibc-smoke
# stage at the end of this file — Alpine's node is musl and must never load
# a glibc-ABI addon.
RUN cd /tmp/eco-smoke \
 && if [ ! -d lib/eco-runtime/glibc ]; then \
        echo "FATAL: bundle lacks lib/eco-runtime/glibc/ — the Stage D" >&2; \
        echo "       install(DIRECTORY …) Bundle rule did not fire" >&2; \
        exit 1; \
    fi \
 && rm -rf lib/eco-runtime/glibc \
 && mkdir -p build \
 && if ./bin/eco make src/Hello.elm --output=build/elm.node > /tmp/node-fail.log 2>&1; then \
        echo "FATAL: .node build succeeded without lib/eco-runtime/glibc/" >&2; \
        exit 1; \
    fi \
 && if ! grep -q "lacks the glibc output profile" /tmp/node-fail.log; then \
        echo "FATAL: .node failure does not name the missing glibc output profile:" >&2; \
        cat /tmp/node-fail.log >&2; \
        exit 1; \
    fi \
 && echo "OK: .node correctly refused without the glibc output profile"

# Inline TLS in the static musl JIT host (plans/eco-run-jit-12-tls-fast-paths.md, step 7). Last
# in the stage: it rebuilds eco-run with ECO_JIT_TLS_MUSL=ON for the check, then OFF again, after
# the bundle has been packaged. The smoke program must print what the native build printed, and
# the three decode programs must pass the GC walk check, with the TLS fast paths on.
RUN --mount=type=cache,target=/ccache,sharing=locked \
    cmake -S /eco -B build-static -DECO_JIT_TLS_MUSL=ON \
 && cmake --build build-static --target eco-run \
 && cd /tmp/eco-smoke/jitsmoke \
 && ECO_JIT_LINKER=jitlink /eco/build-static/runtime/src/codegen/eco-run --verbose main.mlir \
      > tls.out 2> tls.err \
 && grep -q "eco-run: TLS fast paths: on" tls.err && cmp aot.out tls.out \
 && cd /tmp/eco-smoke/elmbytes \
 && for t in DecodeInsufficientBytesTest DecodeFailTest DecodeLoopTest; do \
      ECO_JIT_LINKER=jitlink ECO_GC_WALK_CHECK=1 \
        /eco/build-static/runtime/src/codegen/eco-run $t.mlir > $t.tls.out 2>&1 \
      && grep -q "^$t: " $t.tls.out && ! grep -q -e FATAL -e '\[gc-fp\]' $t.tls.out || exit 1; done \
 && cd /eco && cmake -S /eco -B build-static -DECO_JIT_TLS_MUSL=OFF \
 && cmake --build build-static --target eco-run \
 && echo "OK: static musl inline TLS"

# ============================================================================
# Stage 4: ship just the binary (back-compat, slim image)
# ============================================================================
FROM scratch AS eco-static
COPY --from=eco-builder /eco/build-static/compiler/build-kernel/bin/eco /eco
COPY --from=eco-builder /eco/build-static/runtime/src/codegen/eco-run /eco-run
ENTRYPOINT ["/eco"]

# ============================================================================
# Stage 5: ship the distribution bundles (.tar.gz + .zip + .deb).
# `docker build --target eco-bundle -o ./dist .` drops all three archives in
# ./dist. Wildcards keep this stage version-agnostic: the actual names are
# derived from version.txt / --build-arg ECO_VERSION by CPack (see the
# top-level CMakeLists.txt), so they carry whatever version was built.
# ============================================================================
FROM scratch AS eco-bundle
COPY --from=eco-builder /eco/build-static/eco-*-x86_64-linux-musl.tar.gz /
COPY --from=eco-builder /eco/build-static/eco-*-x86_64-linux-musl.zip    /
COPY --from=eco-builder /eco/build-static/eco_*_amd64.deb                /

# ============================================================================
# Stage 6: glibc smoke test — Stage D step 7
# (plans/stage-d-hybrid-link-profiles.md). Exercises the packaged bundle's
# hybrid output profile on a stock glibc host: `.node` under NodeSource
# Node 22 and `.so` under host gcc, plus the ELF contract assertions.
# Deliberately the LAST stage: a plain `docker build` (no --target) gates a
# release on it, while `--target eco-bundle` still exports without
# re-running it (cached layers).
# ============================================================================
FROM debian:bookworm-slim AS glibc-smoke
ARG DEBIAN_FRONTEND=noninteractive
ARG NODE_VERSION=22

# ca-certificates -> TLS roots: the bundled eco's statically-linked
#                    curl/openssl fetch elm packages over https; the
#                    NodeSource script needs them too
# curl            -> fetches the NodeSource setup script
# gcc + libc6-dev -> host compiler for the `.so` embedding check
#                    (echo_host.c); libc6-dev is only a Recommends of gcc,
#                    so it must be spelled out under --no-install-recommends
# g++             -> host compiler for the C++ embedding check (bytes_host.cpp,
#                    against the bundle's <eco/eco_embed.hpp>)
# make            -> builds the shipped examples/cpp-ports with its own Makefile
# binutils        -> readelf for the ELF assertions
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl gcc g++ libc6-dev binutils make \
 && rm -rf /var/lib/apt/lists/*

# Node 22 (glibc build) — the host process for the `.node` addon. Same
# NodeSource pattern as docker/eco-dev.Dockerfile (no corepack/pnpm here).
RUN curl -fsSL https://deb.nodesource.com/setup_${NODE_VERSION}.x | bash - \
 && apt-get install -y nodejs \
 && rm -rf /var/lib/apt/lists/*

# The bundle under test, installed the way a user would: extracted under
# /opt. The archive root carries bin/, lib/, share/ directly (same layout
# the Alpine smoke relies on). Assert the glibc tree shipped — it is the
# whole point of this stage.
COPY --from=eco-builder /eco/build-static/eco-*-x86_64-linux-musl.tar.gz /tmp/
RUN mkdir -p /opt/eco \
 && tar -xzf /tmp/eco-*-x86_64-linux-musl.tar.gz -C /opt/eco \
 && test -x /opt/eco/bin/eco \
 && test -f /opt/eco/include/eco/eco_embed.h \
 && test -f /opt/eco/include/eco/eco_embed.hpp \
 && test -d /opt/eco/lib/eco-runtime/glibc

# eco run on a glibc host from the musl bundle (plans/eco-run-jit-15-tooling-and-release.md).
RUN test -x /opt/eco/bin/eco-run && cp -R /opt/eco/share/eco/examples/system /tmp/run-glibc \
 && cd /tmp/run-glibc && for attempt in 1 2 3; do \
        out=$(/opt/eco/bin/eco run --optimize src/Hello.elm) && break; \
        if [ "$attempt" -eq 3 ]; then echo "FATAL: eco run failed 3 times" >&2; exit 1; fi; \
        sleep 30; done \
 && [ "$out" = "Hello World!" ] && echo "OK: eco run on a glibc host"

# Port-echo project. test/embed/echo_host.c's header documents the pairing:
# it is the C host for the PortEchoTest program
# (test/elm/src/PortEchoTest.elm — init sends `echoOut 42`, the host bounces
# it back into `echoIn`, the program logs and finishes); test/elm/elm.json
# is that program's project scaffolding. echo_host.js is the node-side twin
# of echo_host.c (added with Stage D); it loads ./build/elm.js — the shim
# generated next to the .node (E2E output convention,
# plans/native-ports-and-embedding.md) — relative to itself, so it sits at
# the project root. echo_host.c #includes <eco/eco_embed.h>, which it
# finds in the bundle (-I/opt/eco/include), so the smoke test checks the
# headers a user gets, not the source tree's.
WORKDIR /smoke
COPY test/elm/elm.json             /smoke/elm.json
COPY test/elm/src/PortEchoTest.elm /smoke/src/PortEchoTest.elm
COPY test/embed/echo_host.js       /smoke/echo_host.js
COPY test/embed/echo_host.c        /smoke/test/embed/echo_host.c

# --- `.node`: build from the installed bundle, bounce through the shim ----
# The harness exits non-zero if the round-trip fails; the grep additionally
# pins the program-defined payload (PortEchoTest's init sends 42).
RUN mkdir -p build \
 && /opt/eco/bin/eco make src/PortEchoTest.elm --output=build/elm.node \
 && test -f build/elm.node \
 && test -f build/elm.js \
 && if ! node echo_host.js > /tmp/node-echo.log 2>&1; then \
        echo "FATAL: node echo round-trip failed:" >&2; \
        cat /tmp/node-echo.log >&2; \
        exit 1; \
    fi \
 && cat /tmp/node-echo.log \
 && grep -q "42" /tmp/node-echo.log \
 && echo "OK: .node echo round-trip under glibc node"

# --- `.node` ELF contract (plan step 7.2) ---------------------------------
# - empty NEEDED set + no RUNPATH/RPATH: libc/libm bind at load time from
#   the host process; everything else is statically linked from
#   lib/eco-runtime/glibc/
# - DT_TEXTREL present: the `-z notext` consequence (loader-applied
#   R_X86_64_64 relocs in .llvm_stackmaps) — pinned so a silent behavior
#   change is caught
# - .dynsym MUST export napi_register_module_v1 + eco_app_start (regression
#   test for the SCOPED --exclude-libs list: ALL would demote them to local
#   and the addon would not self-register)
# - .dynsym must NOT leak the statically-linked dep/runtime archives
RUN readelf -d build/elm.node > /tmp/dyn.txt \
 && cat /tmp/dyn.txt \
 && if grep -q 'NEEDED' /tmp/dyn.txt; then \
        echo "FATAL: elm.node has NEEDED entries (must be empty)" >&2; \
        exit 1; \
    fi \
 && if grep -Eq 'RUNPATH|RPATH' /tmp/dyn.txt; then \
        echo "FATAL: elm.node carries RUNPATH/RPATH" >&2; \
        exit 1; \
    fi \
 && if ! grep -q 'TEXTREL' /tmp/dyn.txt; then \
        echo "FATAL: DT_TEXTREL absent — the -z notext link contract changed" >&2; \
        exit 1; \
    fi \
 && readelf --wide --dyn-syms build/elm.node > /tmp/dynsym.txt \
 && for sym in napi_register_module_v1 eco_app_start; do \
        if ! grep -wq "$sym" /tmp/dynsym.txt; then \
            echo "FATAL: $sym missing from .dynsym (--exclude-libs scoping broke)" >&2; \
            exit 1; \
        fi; \
    done \
 && for sym in curl_easy_init zip_open __cxa_throw _Unwind_RaiseException; do \
        if grep -wq "$sym" /tmp/dynsym.txt; then \
            echo "FATAL: $sym leaked into .dynsym (hidden-runtime regression)" >&2; \
            exit 1; \
        fi; \
    done \
 && echo "OK: .node ELF contract holds"

# --- `.so`: host-gcc embedding check (plan step 7.3) -----------------------
# The .so deliberately carries UND libm symbols (ElmKernel_Basics' <cmath>
# use) and no NEEDED entry to pull libm in — the documented host contract
# is "link -lm". Assert it BOTH ways: the link MUST fail without -lm with
# an undefined-reference error, and must succeed + run the bounce with it.
# (-Wl,-rpath only matters if the .so ever grows a SONAME; with none, the
# literal build/elm.so path is recorded and resolves from /smoke.)
RUN /opt/eco/bin/eco make src/PortEchoTest.elm --output=build/elm.so \
 && test -f build/elm.so \
 && if gcc -I/opt/eco/include test/embed/echo_host.c build/elm.so -o /tmp/echo_host_nolm \
        > /tmp/nolm.log 2>&1; then \
        echo "FATAL: echo_host linked WITHOUT -lm — the .so host contract changed" >&2; \
        exit 1; \
    fi \
 && grep -q 'undefined reference' /tmp/nolm.log \
 && gcc -I/opt/eco/include test/embed/echo_host.c build/elm.so -lm \
        -Wl,-rpath,/smoke/build -o echo_host \
 && if ! ./echo_host > /tmp/c-echo.log 2>&1; then \
        echo "FATAL: .so echo host failed:" >&2; \
        cat /tmp/c-echo.log >&2; \
        exit 1; \
    fi \
 && cat /tmp/c-echo.log \
 && grep -q 'HOST echoOut: 42' /tmp/c-echo.log \
 && grep -q 'HOST done' /tmp/c-echo.log \
 && grep -q 'HOST exit: 0' /tmp/c-echo.log \
 && echo "OK: .so embedding round-trip; -lm contract verified both ways"

# --- `.so` + C++ layer: the bundle's <eco/eco_embed.hpp> (plans/native-bytes-ports-2.md §2.12,
# plans/native-port-values.md) bytes_host.cpp drives test/embed/BytesEchoService.elm through port
# handles, Bytes read in place through cursors and emits made inside the callback (written straight
# into the program's heap), and prints what comes back. Built with only the bundle's include directory, warnings as errors.
WORKDIR /smoke-bytes
COPY test/eco-divergence/elm.json       /smoke-bytes/elm.json
COPY test/embed/BytesEchoService.elm    /smoke-bytes/src/BytesEchoService.elm
COPY test/embed/bytes_host.cpp          /smoke-bytes/bytes_host.cpp
RUN mkdir -p build \
 && /opt/eco/bin/eco make src/BytesEchoService.elm --output=build/bytes.so \
 && g++ -std=c++20 -Wall -Wextra -Werror -I/opt/eco/include bytes_host.cpp build/bytes.so -lm \
        -Wl,-rpath,/smoke-bytes/build -o bytes_host \
 && if ! timeout 60 ./bytes_host > /tmp/cxx-bytes.log 2>&1; then \
        echo "FATAL: .so C++ bytes host failed:" >&2; \
        cat /tmp/cxx-bytes.log >&2; \
        exit 1; \
    fi \
 && cat /tmp/cxx-bytes.log \
 && grep -qx 'HOST got 100000 12492401' /tmp/cxx-bytes.log \
 && grep -qx 'HOST back 100000 12492401 101' /tmp/cxx-bytes.log \
 && grep -qx 'HOST back 50000 6245410 60' /tmp/cxx-bytes.log \
 && grep -qx 'HOST back 1 7 7' /tmp/cxx-bytes.log \
 && grep -qx 'HOST back 0 0 -1' /tmp/cxx-bytes.log \
 && grep -qx 'HOST exit: 0' /tmp/cxx-bytes.log \
 && echo "OK: .so C++ bytes host against the bundle's headers"

# --- The shipped embedding example, examples/cpp-ports, built the way its README says: copied out
# of the bundle and built with its own Makefile, which finds the headers next to the `eco` on PATH.
RUN cp -R /opt/eco/share/eco/examples/cpp-ports /smoke-cpp-ports \
 && cd /smoke-cpp-ports \
 && test -f README.md && test -f host.cpp && test -f src/Upcase.elm \
 && test -f orders.cpp && test -f src/Orders.elm && test -f vault.cpp && test -f src/Vault.elm \
 && PATH=/opt/eco/bin:$PATH make \
 && printf 'hello, world\nsecond line\n' | timeout 60 ./upcase > /tmp/upcase.out 2> /tmp/upcase.err \
 && cat /tmp/upcase.out /tmp/upcase.err \
 && printf 'HELLO, WORLD\nSECOND LINE\n' | cmp - /tmp/upcase.out \
 && grep -qx 'summary: {"bytes":25,"chunks":1,"hostBytes":25,"lines":2}' /tmp/upcase.err \
 && timeout 60 ./orders > /tmp/orders.out 2> /tmp/orders.err \
 && cat /tmp/orders.out /tmp/orders.err \
 && grep -qx 'host: 1 accepted' /tmp/orders.out \
 && grep -qx 'verdict: Rejected 2 (OutOfStock "pear")' /tmp/orders.err \
 && printf 'sealed notes\n' > notes.txt \
 && timeout 60 ./vault \
 && od -An -tx1 notes.txt.sealed | tr -d ' \n' > /tmp/sealed.hex \
 && test "$(cat /tmp/sealed.hex)" = "293f3b363f3e7a34352e3f2950" \
 && echo "OK: examples/cpp-ports (upcase, orders, vault) build from the bundle with make, and run"
