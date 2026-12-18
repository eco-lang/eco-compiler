# syntax=docker/dockerfile:1
# ============================================================================
# EXPERIMENTAL: the static musl `eco` bundle WITH JVM OUTPUT (plans/jvm-static-bundle.md)
#
# The same fully static eco as docker/static-build.Dockerfile, configured with the preset
# release-jvm (release + ECO_JVM_BACKEND=ON), so `eco make src/Main.elm --output=app.jar` writes a
# jar that any Java 27 runs. The bundle is named eco-jvm-<version>-x86_64-linux-musl.{tar.gz,zip}
# and eco-jvm_<version>_amd64.deb. Its only binary is bin/eco-jvm (eco under another name; no
# eco-run, no eco-test), and lib/eco-runtime holds only jvm/eco-runtime.jar: the bundle writes
# jars only (no native link inputs; native output is refused). Making a jar needs no JDK; running
# one needs Java 27 or later.
#
# Built by hand only, with docker/build-jvm-dist.sh. CI and docker/build-dist.sh never build it;
# it is folded into the standard bundle once the JVM backend is no longer experimental.
#
# Compared with the standard bundle it has no native output (executables, .so, .node), no eco-run
# (so no `eco-jvm run`) and no eco-test (so no `eco-jvm test`), and it skips the native smoke tests.
#
# Stages:
#   1. llvm             FROM ${LLVM_IMAGE}: the pinned musl LLVM + MLIR (as the standard build).
#   2. eco-jvm-builder  Alpine: build eco, eco-jvmc and eco-runtime.jar (javac
#                       from Temurin's musl JDK, fetched by cmake/EcoJdk.cmake), package, and the
#                       smoke tests on the extracted bundle.
#   3. eco-jvm-bundle   FROM scratch: the three archives, for `-o`.
#   4. jvm-glibc-smoke  debian:bookworm-slim + the pinned glibc Temurin: the bundle's eco makes
#                       jars on a glibc host and the glibc JVM runs them. LAST on purpose: a plain
#                       `docker build` (no --target) runs every smoke test.
#
# Usage (LLVM_IMAGE has no default, so a forgotten one fails):
#   L="$(scripts/deps.sh artifact alpine)"
#   docker build -f docker/jvm-build.Dockerfile --build-arg LLVM_IMAGE="$L" .
#   docker build -f docker/jvm-build.Dockerfile --build-arg LLVM_IMAGE="$L" \
#     --target eco-jvm-bundle -o ./dist .
# docker/build-jvm-dist.sh does the second with a build version.
# ============================================================================

# Kept in lockstep with docker/static-build.Dockerfile.
ARG ALPINE_DIGEST=sha256:48b0309ca019d89d40f670aa1bc06e426dc0931948452e8491e3d65087abc07d
ARG LLVM_IMAGE
ARG DEBIAN_IMAGE=debian:bookworm-slim

FROM ${LLVM_IMAGE} AS llvm

# ============================================================================
# Stage 2: build, package and smoke-test on Alpine (musl)
# ============================================================================
FROM alpine@${ALPINE_DIGEST} AS eco-jvm-builder

# The standard eco-builder's packages (docker/static-build.Dockerfile has the reasons for each).
# The JDK is not among them: Alpine has no Java 27 (see the JDK layer below).
RUN apk add --no-cache \
      git build-base cmake samurai python3 \
      clang lld ccache \
      musl-dev linux-headers \
      libc++ libc++-dev libc++-static compiler-rt \
      llvm-libunwind llvm-libunwind-static \
      openssl-dev openssl-libs-static \
      zlib-dev zlib-static \
      binutils \
      zip curl \
      nodejs npm \
 && npm install -g pnpm

# Its own cache mount (id ccache-jvm), so this build's different build directory and flags do not
# evict the standard build's entries.
ENV CCACHE_DIR=/ccache
ENV CCACHE_MAXSIZE=2G

# RapidCheck, built against libc++: the top-level CMakeLists.txt requires it (see the standard build).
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

# The JDK for javac (eco-runtime.jar) and for running the smoke jars: the pinned Temurin release's
# alpine-linux (musl) build, deps/versions.env JDK_SHA256_ALPINE_X64. Its own layer, keyed on
# deps/versions.env only, so a new build version or source change does not download it again;
# ECO_JDK_HOME makes cmake/EcoJdk.cmake use it instead of fetching the same archive into the build
# tree.
COPY deps/versions.env /tmp/eco-versions.env
RUN set -eu; \
    . /tmp/eco-versions.env; \
    [ "$(uname -m)" = x86_64 ] || { echo "the eco-jvm bundle is x86_64 only" >&2; exit 1; }; \
    JDK_TAG="jdk-$(echo "${JDK_VERSION}" | sed 's/+/%2B/')"; \
    JDK_FILE="OpenJDK${JDK_FEATURE}U-jdk_x64_alpine-linux_hotspot_$(echo "${JDK_VERSION}" | tr + _).tar.gz"; \
    curl -fsSL --retry 3 -o /tmp/jdk.tgz \
      "https://github.com/adoptium/temurin${JDK_FEATURE}-binaries/releases/download/${JDK_TAG}/${JDK_FILE}"; \
    echo "${JDK_SHA256_ALPINE_X64}  /tmp/jdk.tgz" | sha256sum -c -; \
    mkdir -p /tmp/jdk-x; \
    tar -xzf /tmp/jdk.tgz -C /tmp/jdk-x; \
    mv /tmp/jdk-x/* /opt/jdk; \
    rm -rf /tmp/jdk.tgz /tmp/jdk-x /tmp/eco-versions.env; \
    /opt/jdk/bin/javac -version; /opt/jdk/bin/java -version
ENV ECO_JDK_HOME=/opt/jdk

ENV CMAKE_PREFIX_PATH=/opt/llvm-mlir
ENV PATH=/opt/llvm-mlir/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
ENV NODE_OPTIONS=--max-old-space-size=12000

WORKDIR /eco
COPY . .

# Tools for eco-run's private libunwind copy (as the standard build checks). eco-run is not shipped
# here, but it is in ALL, which the package target builds.
RUN command -v ld.lld && command -v llvm-objcopy \
 && ls /opt/llvm-mlir/lib/*/libunwind.a /opt/llvm-mlir/lib/libunwind.a /usr/lib/libunwind.a 2>/dev/null \
      | head -1 | grep -q . \
 || { echo "FATAL: ld.lld, llvm-objcopy or libunwind.a missing (EcoPrivateUnwind)" >&2; exit 1; }

# Optional build version (docker/build-jvm-dist.sh passes one): stamps the archive names and
# `eco --version`. Empty: version.txt.
ARG ECO_VERSION=

RUN set -eu; \
    if [ -n "$ECO_VERSION" ]; then v="-DECO_VERSION_OVERRIDE=$ECO_VERSION"; else v=; fi; \
    cmake --preset release-jvm \
          -DCMAKE_C_COMPILER_LAUNCHER=ccache \
          -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
          $v

# eco (with the JVM lowering linked in whole; installed as bin/eco-jvm); eco-runtime.jar for
# lib/eco-runtime/jvm/ (jvm-runtime is not in ALL); eco-jvmc for the run-eco-jar-output-tests check
# below (its JavaScript host lowers with it). ALL (eco-run, eco-test) is built here too, under the
# ccache mount, because the package target depends on it; neither is installed.
RUN --mount=type=cache,id=ccache-jvm,target=/ccache,sharing=locked \
    cmake --build build-static-jvm --target eco jvm-runtime eco-jvmc all \
 && ccache --show-stats

# The binaries must be fully static (no NEEDED entries), as in the standard build. The install
# rule strips bin/eco-jvm (compiler/CMakeLists.txt); the build tree's eco is left as it is.
RUN for bin in build-static-jvm/compiler/build-kernel/bin/eco \
               build-static-jvm/runtime/src/codegen/jvm/eco-jvmc; do \
        if readelf -d "$bin" 2>/dev/null | grep -q NEEDED; then \
            echo "FATAL: $bin has dynamic NEEDED entries — not fully static:" >&2; \
            readelf -d "$bin" >&2; exit 1; \
        fi \
     && echo "OK: $bin is fully static" && ls -lh "$bin" || exit 1; \
    done \
 && ls -l build-static-jvm/jvm/eco-runtime.jar

RUN cmake --build build-static-jvm --target package \
 && ls -lh build-static-jvm/eco-jvm-*-x86_64-linux-musl.tar.gz \
           build-static-jvm/eco-jvm-*-x86_64-linux-musl.zip \
           build-static-jvm/eco-jvm_*_amd64.deb

# Smoke tests on the extracted bundle (/tmp/eco-smoke), with the builder's musl JDK as the JVM:
#   - bin/ holds eco-jvm alone (no eco, eco-run or eco-test), stripped and fully static, and
#     lib/eco-runtime/jvm/eco-runtime.jar is in the bundle;
#   - test/elm's AddTest becomes a jar (optimized, with Debug) that prints `AddTest: 42`, exits 0
#     and gives no JVM warning;
#   - the bundled eco/system Hello becomes a jar that prints `Hello World!`;
#   - a missing runtime jar is a JVM LOWERING ERROR naming ECO_JVM_RUNTIME_JAR;
#   - native output is refused with the jar-only message, and no executable is written.
# eco's last fallback for the runtime jar is the build tree's (EcoJvmNativeAPI.cpp), so that jar is
# moved aside meanwhile: the jars can only have come from the bundle's lib/eco-runtime/jvm/.
# Package downloads (github.com zipballs) fail now and then: the first make of each project gets
# three tries, and later makes find the packages cached.
RUN set -eu; \
    JAVA=/opt/jdk/bin/java; \
    mv build-static-jvm/jvm/eco-runtime.jar /tmp/build-tree-eco-runtime.jar; \
    retry() { for attempt in 1 2 3; do "$@" && return 0; \
        echo "attempt $attempt of 3 failed: $*" >&2; [ "$attempt" -eq 3 ] || sleep 30; done; return 1; }; \
    mkdir -p /tmp/eco-smoke; \
    tar -xzf build-static-jvm/eco-jvm-*-x86_64-linux-musl.tar.gz -C /tmp/eco-smoke; \
    [ "$(ls /tmp/eco-smoke/bin)" = eco-jvm ] \
      || { echo "FATAL: bin/ holds: $(ls /tmp/eco-smoke/bin | tr '\n' ' ')" >&2; exit 1; }; \
    test -x /tmp/eco-smoke/bin/eco-jvm; \
    if readelf -d /tmp/eco-smoke/bin/eco-jvm 2>/dev/null | grep -q NEEDED; then \
        echo "FATAL: bin/eco-jvm is not fully static" >&2; exit 1; fi; \
    if readelf -S /tmp/eco-smoke/bin/eco-jvm | grep -q '\.symtab'; then \
        echo "FATAL: bin/eco-jvm is not stripped" >&2; exit 1; fi; \
    test -f /tmp/eco-smoke/lib/eco-runtime/jvm/eco-runtime.jar; \
    [ "$(ls /tmp/eco-smoke/lib/eco-runtime)" = jvm ] && [ "$(ls /tmp/eco-smoke/lib/eco-runtime/jvm)" = eco-runtime.jar ] \
      || { echo "FATAL: lib/eco-runtime holds more than jvm/eco-runtime.jar:" >&2; \
           find /tmp/eco-smoke/lib/eco-runtime >&2; exit 1; }; \
    if [ -e /tmp/eco-smoke/include ]; then echo "FATAL: the bundle has include/" >&2; exit 1; fi; \
    du -sh /tmp/eco-smoke; \
    /tmp/eco-smoke/bin/eco-jvm --version; \
    \
    mkdir -p /tmp/jar-add/src && cd /tmp/jar-add; \
    cp /eco/test/elm/elm.json elm.json; cp /eco/test/elm/src/AddTest.elm src/; \
    retry /tmp/eco-smoke/bin/eco-jvm make src/AddTest.elm --optimize --debug --output=add.jar; \
    rc=0; "$JAVA" -XX:+UseSerialGC -jar add.jar > run.out 2> run.err || rc=$?; \
    cat run.out run.err; \
    [ "$rc" -eq 0 ] && grep -q 'AddTest: 42' run.out run.err && ! grep -q WARNING run.err \
      || { echo "FATAL: add.jar (rc=$rc)" >&2; exit 1; }; \
    \
    cp -R /tmp/eco-smoke/share/eco/examples/system /tmp/jar-system && cd /tmp/jar-system; \
    retry /tmp/eco-smoke/bin/eco-jvm make src/Hello.elm --optimize --output=hello.jar; \
    out=$("$JAVA" -XX:+UseSerialGC -jar hello.jar); \
    [ "$out" = "Hello World!" ] || { echo "FATAL: hello.jar printed '$out'" >&2; exit 1; }; \
    \
    if ECO_JVM_RUNTIME_JAR=/nonexistent/eco-runtime.jar /tmp/eco-smoke/bin/eco-jvm make src/Hello.elm \
           --optimize --output=missing.jar > missing.log 2>&1; then \
        echo "FATAL: a jar was made without a runtime jar" >&2; exit 1; fi; \
    grep -q 'JVM LOWERING ERROR' missing.log && grep -q 'ECO_JVM_RUNTIME_JAR' missing.log \
      || { echo "FATAL: missing runtime jar not reported:" >&2; cat missing.log >&2; exit 1; }; \
    \
    if /tmp/eco-smoke/bin/eco-jvm make src/Hello.elm --optimize --output=hello > native.log 2>&1; then \
        echo "FATAL: the jar-only bundle made a native program" >&2; exit 1; fi; \
    grep -q 'writes .jar output only' native.log && [ ! -e hello ] \
      || { echo "FATAL: native output not refused as expected:" >&2; cat native.log >&2; exit 1; }; \
    mv /tmp/build-tree-eco-runtime.jar /eco/build-static-jvm/jvm/eco-runtime.jar; \
    echo "OK: eco-jvm bundle makes jars (AddTest, eco/system Hello) and refuses native output"

# The existing check of a native eco's jar output (test/scripts/check-eco-jar-output.sh): run, and
# byte identity with the JavaScript-hosted compiler's jar (which lowers with eco-jvmc). The script
# does not retry package downloads, so the target gets three tries.
RUN for attempt in 1 2 3; do \
        cmake --build build-static-jvm --target run-eco-jar-output-tests && exit 0; \
        echo "run-eco-jar-output-tests failed (attempt $attempt of 3)" >&2; \
        [ "$attempt" -eq 3 ] || sleep 30; \
    done; exit 1

# ============================================================================
# Stage 3: the bundles. `docker build --target eco-jvm-bundle -o ./dist .`
# ============================================================================
FROM scratch AS eco-jvm-bundle
COPY --from=eco-jvm-builder /eco/build-static-jvm/eco-jvm-*-x86_64-linux-musl.tar.gz /
COPY --from=eco-jvm-builder /eco/build-static-jvm/eco-jvm-*-x86_64-linux-musl.zip    /
COPY --from=eco-jvm-builder /eco/build-static-jvm/eco-jvm_*_amd64.deb                /

# ============================================================================
# Stage 4: a glibc host. The bundle installed under /opt/eco, the pinned glibc Temurin JDK
# (deps/versions.env, as docker/eco-dev.Dockerfile installs it) as the JVM.
# ============================================================================
FROM ${DEBIAN_IMAGE} AS jvm-glibc-smoke
ARG DEBIAN_FRONTEND=noninteractive

# ca-certificates: the bundled eco fetches elm packages over https; curl fetches the JDK.
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl \
 && rm -rf /var/lib/apt/lists/*

COPY deps/versions.env /tmp/eco-versions.env
RUN set -eu; \
    . /tmp/eco-versions.env; \
    case "$(dpkg --print-architecture)" in \
      amd64) JDK_ARCH=x64; JDK_SHA256="${JDK_SHA256_LINUX_X64}" ;; \
      *) echo "the eco-jvm bundle is x86_64 only" >&2; exit 1 ;; \
    esac; \
    JDK_TAG="jdk-$(echo "${JDK_VERSION}" | sed 's/+/%2B/')"; \
    JDK_FILE="OpenJDK${JDK_FEATURE}U-jdk_${JDK_ARCH}_linux_hotspot_$(echo "${JDK_VERSION}" | tr + _).tar.gz"; \
    curl -fsSL --retry 3 -o /tmp/jdk.tgz \
      "https://github.com/adoptium/temurin${JDK_FEATURE}-binaries/releases/download/${JDK_TAG}/${JDK_FILE}"; \
    echo "${JDK_SHA256}  /tmp/jdk.tgz" | sha256sum -c -; \
    mkdir -p /opt/jdk; \
    tar -xzf /tmp/jdk.tgz -C /opt/jdk --strip-components=1; \
    rm /tmp/jdk.tgz /tmp/eco-versions.env; \
    /opt/jdk/bin/java -version

COPY --from=eco-jvm-builder /eco/build-static-jvm/eco-jvm-*-x86_64-linux-musl.tar.gz /tmp/
COPY test/elm/elm.json /smoke-add/elm.json
COPY test/elm/src/AddTest.elm /smoke-add/src/AddTest.elm
RUN set -eu; \
    retry() { for attempt in 1 2 3; do "$@" && return 0; \
        echo "attempt $attempt of 3 failed: $*" >&2; [ "$attempt" -eq 3 ] || sleep 30; done; return 1; }; \
    mkdir -p /opt/eco; \
    tar -xzf /tmp/eco-jvm-*-x86_64-linux-musl.tar.gz -C /opt/eco; \
    test -f /opt/eco/lib/eco-runtime/jvm/eco-runtime.jar; \
    cd /smoke-add; \
    retry /opt/eco/bin/eco-jvm make src/AddTest.elm --optimize --debug --output=add.jar; \
    rc=0; /opt/jdk/bin/java -XX:+UseSerialGC -jar add.jar > run.out 2> run.err || rc=$?; \
    cat run.out run.err; \
    [ "$rc" -eq 0 ] && grep -q 'AddTest: 42' run.out run.err && ! grep -q WARNING run.err \
      || { echo "FATAL: add.jar on glibc (rc=$rc)" >&2; exit 1; }; \
    cp -R /opt/eco/share/eco/examples/system /smoke-system && cd /smoke-system; \
    retry /opt/eco/bin/eco-jvm make src/Hello.elm --optimize --output=hello.jar; \
    out=$(/opt/jdk/bin/java -XX:+UseSerialGC -jar hello.jar); \
    [ "$out" = "Hello World!" ] || { echo "FATAL: hello.jar on glibc printed '$out'" >&2; exit 1; }; \
    echo "OK: the eco-jvm bundle makes jars on a glibc host that the glibc JVM runs"
