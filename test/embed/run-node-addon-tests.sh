#!/bin/sh
# Builds test/elm/src/PortEchoTest.elm as a Node addon (.node) and runs the Node hosts against it:
# echo_host.js (the port round trip) and lifecycle_host.js (app.stop()'s Promise, and no leaked
# keepalive after a stop, a send after stop, or a failed start). Also builds the parity fixtures
# test/embed/{BytesEchoService,ValuesService,JsonFlagsService}.elm both for the JS backend and as
# addons, and runs every embed_host.js scenario against both builds: flags, every port payload
# kind including Bytes (PORT_008), rejected sends, unsubscribe, a leak soak, and app.stop(); the
# two transcripts must be identical. Then the native-only payload types (Char, custom types, Dict, Set,
# Dynamic, nested Bytes), addon only, with native_values_host.js. Last, builds and runs the C++
# embedding examples, examples/cpp-ports.
#
#   usage: run-node-addon-tests.sh <repo-root> <build-dir> [node]
#
# The program is compiled to MLIR by the Stage 1 compiler (compiler/bin/index.js) and lowered with
# eco-boot-native, as the JIT E2E suite compiles its tests. Each host is run with a timeout, so a
# leaked handle that keeps Node alive fails the run rather than hanging it.
set -eu

ROOT=${1:?usage: run-node-addon-tests.sh <repo-root> <build-dir> [node]}
BUILD=${2:?usage: run-node-addon-tests.sh <repo-root> <build-dir> [node]}
NODE=${3:-node}
OUT="$BUILD/test/node-addon"
BOOT="$BUILD/runtime/src/codegen/eco-boot-native"
# The build mode of every native (MLIR) compile: optimized, with Debug allowed (Orders prints
# through Debug.log), as every standard build is (plans/dev-and-optimized-modes.md). The JS
# builds keep no mode flag: for JavaScript, --optimize --debug is an error.
NATIVE_MODE="--optimize --debug"
# index.js otherwise loads guida.js from the `build/` preset's tree, not this build's.
GUIDA_JS_PATH="$BUILD/compiler/build-xhr/bin/guida.js"
export GUIDA_JS_PATH

rm -rf "$OUT"
mkdir -p "$OUT"
ulimit -c 0

echo "node-addon: compiling PortEchoTest"
# Big stack, as test/NodeBigStack.hpp gives the Stage 1 compiler in the E2E harness.
# A copy of the project, as docker/static-build.Dockerfile's smoke stage makes, so the build's
# eco-stuff lands under $OUT, not in the source tree.
mkdir -p "$OUT/proj/src"
cp "$ROOT/test/elm/elm.json" "$OUT/proj/elm.json"
cp "$ROOT/test/elm/src/PortEchoTest.elm" "$OUT/proj/src/PortEchoTest.elm"
( cd "$OUT/proj" \
  && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
  && s=$(ulimit -s) && k=500000 \
  && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
  && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make src/PortEchoTest.elm $NATIVE_MODE \
       --output="$OUT/pe.mlir" ) > "$OUT/compile.log" 2>&1 \
    || { cat "$OUT/compile.log"; echo "node-addon: FAILED to compile"; exit 1; }
"$BOOT" "$OUT/pe.mlir" -o "$OUT/elm.node" > "$OUT/lower.log" 2>&1 \
    || { tail -20 "$OUT/lower.log"; echo "node-addon: FAILED to lower"; exit 1; }

# The parity fixtures (test/embed/*Service.elm), each built twice: for the JS backend (<P>-js.js)
# and as a Node addon (<P>-node.node, with its shim <P>-node.js). test/eco-divergence's elm.json,
# for its elm/bytes dependency; it depends on eco/system too, so eco/system is passed as a local
# package (no installed eco sits beside the build's compiler).
mkdir -p "$OUT/parity/src"
cp "$ROOT/test/eco-divergence/elm.json" "$OUT/parity/elm.json"
for P in BytesEchoService ValuesService JsonFlagsService; do
    echo "node-addon: compiling $P (JS backend and addon)"
    cp "$ROOT/test/embed/$P.elm" "$OUT/parity/src/$P.elm"
    for TARGET in "$P.mlir" "$P-js.js"; do
        case "$TARGET" in *.mlir) MODE=$NATIVE_MODE ;; *) MODE= ;; esac
        ( cd "$OUT/parity" \
          && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
          && s=$(ulimit -s) && k=500000 \
          && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
          && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make "src/$P.elm" $MODE \
               --local-package eco/system="$ROOT/system-kernel" \
               --output="$OUT/$TARGET" ) > "$OUT/$TARGET.log" 2>&1 \
            || { cat "$OUT/$TARGET.log"; echo "node-addon: FAILED to compile $TARGET"; exit 1; }
    done
    "$BOOT" "$OUT/$P.mlir" -o "$OUT/$P-node.node" > "$OUT/$P-lower.log" 2>&1 \
        || { tail -20 "$OUT/$P-lower.log"; echo "node-addon: FAILED to lower $P"; exit 1; }
done

# The native-only payload types (plans/native-port-values.md, decision 10): an addon only, since the JS
# backend rejects them. test/eco-system's elm.json, for eco/experimental's Dynamic and elm/bytes.
echo "node-addon: compiling NativeValuesService (addon only)"
mkdir -p "$OUT/native/src"
cp "$ROOT/test/eco-system/elm.json" "$OUT/native/elm.json"
cp "$ROOT/test/embed/NativeValuesService.elm" "$OUT/native/src/NativeValuesService.elm"
( cd "$OUT/native" \
  && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
  && s=$(ulimit -s) && k=500000 \
  && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
  && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make src/NativeValuesService.elm $NATIVE_MODE \
       --local-package eco/system="$ROOT/system-kernel" \
       --local-package eco/experimental="$ROOT/experimental-kernel" --output="$OUT/NativeValuesService.mlir" ) > "$OUT/NativeValuesService.log" 2>&1 \
    || { cat "$OUT/NativeValuesService.log"; echo "node-addon: FAILED to compile NativeValuesService"; exit 1; }
"$BOOT" "$OUT/NativeValuesService.mlir" -o "$OUT/NativeValuesService.node" > "$OUT/NativeValuesService-lower.log" 2>&1 \
    || { tail -20 "$OUT/NativeValuesService-lower.log"; echo "node-addon: FAILED to lower NativeValuesService"; exit 1; }

failed=0
run() {   # run <name> <command...>: passes when the command exits 0 within 20 s
    name=$1; shift
    if timeout 20 "$@" > "$OUT/$name.log" 2>&1; then
        echo "PASS node-addon/$name"
    else
        echo "FAIL node-addon/$name"; sed 's/^/    /' "$OUT/$name.log"; failed=$((failed + 1))
    fi
}

run echo "$NODE" "$ROOT/test/embed/echo_host.js" "$OUT/elm.js"

# Parity: each embed_host.js scenario runs against the JS backend build and the addon build of its
# fixture. Both runs must pass their own checks (which include the known divergences, asserted per
# mode) and print the same transcript on stdout.
mkdir -p "$OUT/parity/t"
"$NODE" "$ROOT/test/embed/embed_host.js" list > "$OUT/parity/scenarios"
while read -r P SC; do
    f="$OUT/parity/t/$(echo "$SC" | tr ':' '_')"
    ok=1
    for MODE in js node; do
        timeout 150 "$NODE" --expose-gc "$ROOT/test/embed/embed_host.js" "$MODE" "$OUT/$P-$MODE.js" "$SC" \
            > "$f.$MODE.out" 2> "$f.$MODE.err" || ok=0
    done
    if [ "$ok" = 1 ] && cmp -s "$f.js.out" "$f.node.out"; then
        echo "PASS node-addon/parity/$SC"
    else
        echo "FAIL node-addon/parity/$SC"
        for MODE in js node; do
            echo "    -- $MODE stderr:"; grep -v 'DEV mode\|elm-lang.org' "$f.$MODE.err" | tail -5 | sed 's/^/    /'
        done
        echo "    -- transcript diff (js vs node):"; diff "$f.js.out" "$f.node.out" | head -10 | sed 's/^/    /'
        failed=$((failed + 1))
    fi
done < "$OUT/parity/scenarios"
grep -h '^DIVERGENCE' "$OUT"/parity/t/*.err | sort -u | sed 's/^/node-addon: /'
run native-values "$NODE" "$ROOT/test/embed/native_values_host.js" "$OUT/NativeValuesService.js"
run stop-promise "$NODE" "$ROOT/test/embed/lifecycle_host.js" "$OUT/elm.js" stop-promise
run send-after-stop "$NODE" "$ROOT/test/embed/lifecycle_host.js" "$OUT/elm.js" send-after-stop

# failed-start: with RLIMIT_NPROC at 1 (this user has more processes than that), pthread_create
# fails with EAGAIN, so eco_app_start fails. The limit is lowered on the running node, after its
# own threads exist, and the host is then told to go. The host's own 10 s guard ends it if the
# event loop stays held.
go="$OUT/failed-start.go"
log="$OUT/failed-start.log"
"$NODE" "$ROOT/test/embed/lifecycle_host.js" "$OUT/elm.js" failed-start "$go" > "$log" 2>&1 &
pid=$!
i=0
until grep -q 'HOST waiting' "$log" 2>/dev/null; do
    i=$((i + 1)); [ "$i" -gt 200 ] && break; sleep 0.05
done
if prlimit --pid "$pid" --nproc=1:1 && touch "$go" && wait "$pid"; then
    echo "PASS node-addon/failed-start"
else
    kill "$pid" 2>/dev/null || true
    echo "FAIL node-addon/failed-start"; sed 's/^/    /' "$log"; failed=$((failed + 1))
fi

# The C++ embedding example, examples/cpp-ports, built as its Makefile builds it (its own .so, and
# host.cpp against runtime/include) and run on 4 MB of input: the output must be the input upper
# cased, and the summary must count all of it.
EX="$OUT/cpp-ports"
mkdir -p "$EX/proj"
cp -R "$ROOT/examples/cpp-ports/elm.json" "$ROOT/examples/cpp-ports/src" "$EX/proj/"
if ( cd "$EX/proj" \
     && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
     && s=$(ulimit -s) && k=500000 \
     && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
     && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make src/Upcase.elm $NATIVE_MODE \
          --output="$EX/upcase.mlir" ) > "$EX/build.log" 2>&1 \
   && "$BOOT" "$EX/upcase.mlir" -o "$EX/libupcase.so" >> "$EX/build.log" 2>&1 \
   && "${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT/runtime/include" \
        "$ROOT/examples/cpp-ports/host.cpp" -L"$EX" -l:libupcase.so -lm -Wl,-rpath,"$EX" \
        -o "$EX/upcase" >> "$EX/build.log" 2>&1; then
    head -c 3000000 /dev/urandom | base64 > "$EX/in.txt"
    bytes=$(wc -c < "$EX/in.txt"); lines=$(wc -l < "$EX/in.txt")
    want="summary: {\"bytes\":$bytes,\"chunks\":$(( (bytes + 65535) / 65536 )),\"hostBytes\":$bytes,\"lines\":$lines}"
    # A heap-validate build's runtime appends its P1 tripwire report ([p1-census] and
    # [survivor-write-census] lines, P1Census.cpp) to stderr at exit; it is the runtime's own
    # diagnostic, not the example's output, so it is left out of the comparison.
    if timeout 60 "$EX/upcase" < "$EX/in.txt" > "$EX/out.txt" 2> "$EX/err.txt" \
       && tr a-z A-Z < "$EX/in.txt" | cmp -s - "$EX/out.txt" \
       && [ "$(grep -v '^\[p1-census\]\|^\[survivor-write-census\]' "$EX/err.txt")" = "$want" ]; then
        echo "PASS node-addon/cpp-ports-example"
    else
        echo "FAIL node-addon/cpp-ports-example (want: $want)"; sed 's/^/    /' "$EX/err.txt"
        failed=$((failed + 1))
    fi
else
    echo "FAIL node-addon/cpp-ports-example (build)"; tail -20 "$EX/build.log" | sed 's/^/    /'
    failed=$((failed + 1))
fi

# The worked examples of plans/native-port-values.md (Appendix A, Orders; Appendix B, Vault), from the same
# project: each program built as its own .so and its host against runtime/include, as the Makefile does.
build_example() {   # build_example <Program> <host.cpp> <exe>: 0 when both build
    ( cd "$EX/proj" \
      && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
      && s=$(ulimit -s) && k=500000 \
      && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
      && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make "src/$1.elm" $NATIVE_MODE --output="$EX/$1.mlir" ) \
        > "$EX/$3-build.log" 2>&1 \
    && "$BOOT" "$EX/$1.mlir" -o "$EX/lib$3.so" >> "$EX/$3-build.log" 2>&1 \
    && "${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT/runtime/include" \
         "$ROOT/examples/cpp-ports/$2" -L"$EX" -l:"lib$3.so" -lm -Wl,-rpath,"$EX" -o "$EX/$3" >> "$EX/$3-build.log" 2>&1
}

# Orders: four orders out as records, four Verdicts (a custom type) back; one is accepted.
if build_example Orders orders.cpp orders; then
    if timeout 60 "$EX/orders" > "$EX/orders.out" 2> "$EX/orders.err" \
       && [ "$(cat "$EX/orders.out")" = "host: 1 accepted" ] \
       && [ "$(grep -c '^verdict: ' "$EX/orders.err")" = 4 ] \
       && grep -q '^verdict: Rejected 2 (OutOfStock "pear")$' "$EX/orders.err" \
       && grep -q '^verdict: Held 4 \["coupon VIP10 needs approval"\]$' "$EX/orders.err"; then
        echo "PASS node-addon/cpp-orders-example"
    else
        echo "FAIL node-addon/cpp-orders-example"; sed 's/^/    /' "$EX/orders.out" "$EX/orders.err"
        failed=$((failed + 1))
    fi
else
    echo "FAIL node-addon/cpp-orders-example (build)"; tail -20 "$EX/orders-build.log" | sed 's/^/    /'
    failed=$((failed + 1))
fi

# Vault: notes.txt read by a worker thread, sealed (XOR 0x5A) inside the callback, written back by another.
if build_example Vault vault.cpp vault; then
    mkdir -p "$EX/vault-run"
    head -c 100000 /dev/urandom > "$EX/vault-run/notes.txt"
    if ( cd "$EX/vault-run" && timeout 60 "$EX/vault" > "$EX/vault.out" 2> "$EX/vault.err" ) \
       && "$NODE" -e '
            const fs = require("fs");
            const a = fs.readFileSync(process.argv[1]), b = fs.readFileSync(process.argv[2]);
            if (a.length !== b.length) process.exit(1);
            for (let i = 0; i < a.length; i++) if ((a[i] ^ 0x5a) !== b[i]) process.exit(1);
          ' "$EX/vault-run/notes.txt" "$EX/vault-run/notes.txt.sealed"; then
        echo "PASS node-addon/cpp-vault-example"
    else
        echo "FAIL node-addon/cpp-vault-example"; sed 's/^/    /' "$EX/vault.out" "$EX/vault.err"
        failed=$((failed + 1))
    fi
else
    echo "FAIL node-addon/cpp-vault-example (build)"; tail -20 "$EX/vault-build.log" | sed 's/^/    /'
    failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
    echo "node-addon: $failed FAILED"
    exit 1
fi
echo "node-addon: all passed"
