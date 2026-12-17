#!/usr/bin/env bash
# stage1-eco.sh - an `eco` for eco-test built from the build tree, without the bootstrap.
#
# eco-test's front end calls `eco make ... --exposed-types=...` and `eco make --output=bin/runner[.jar|.js]`. A
# native eco with --exposed-types needs the bootstrap; this wrapper gives eco-test the same commands from Stage 1
# (node compiler/bin/index.js on build/compiler/build-xhr/bin/guida.js), and builds native and JVM runners from
# Stage 1's MLIR with build/runtime/src/codegen/eco-boot-native and build/runtime/src/codegen/jvm/eco-jvmc, as
# plan 10's implementation notes do. Used by run-supervisor-tests.py and the Stage 1 corpus steps of `full`:
#
#   eco-test --compiler eco-test/tests/supervisor/stage1-eco.sh --target native ...
#
# ECO_ROOT (default: this file's ../../..) is the eco tree; ECO_BUILD (default: $ECO_ROOT/build) its build directory.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="${ECO_ROOT:-$(cd "$here/../../.." && pwd)}"
build="${ECO_BUILD:-$root/build}"
export GUIDA_JS_PATH="${GUIDA_JS_PATH:-$build/compiler/build-xhr/bin/guida.js}"
stage1=(node "$root/compiler/bin/index.js")

if [[ "${1:-}" != "make" ]]; then
    exec "${stage1[@]}" "$@"
fi

# Find --output=; a native (no extension) or .jar output is built through MLIR.
output=""
args=()
for a in "$@"; do
    case "$a" in
        --output=*) output="${a#--output=}" ;;
        *) args+=("$a") ;;
    esac
done
case "$output" in
    ""|/dev/null|*.js|*.html|*.mlir)
        exec "${stage1[@]}" "$@" ;;
esac
mlir="$output.mlir"
case "$output" in
    *.jar) args+=("--config=$root/test/jvm/eco-jvm-profile.json") ;;  # the JVM's MLIR profile
esac
"${stage1[@]}" "${args[@]}" "--output=$mlir"
case "$output" in
    *.jar) "$build/runtime/src/codegen/jvm/eco-jvmc" "$mlir" -o "$output" ;;
    *)     "$build/runtime/src/codegen/eco-boot-native" "$mlir" -o "$output" ;;
esac
rm -f "$mlir"
