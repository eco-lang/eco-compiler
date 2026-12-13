#!/usr/bin/env bash
# compile.sh <cfg> <Test> : compile /tmp/jvm5/rd/proj/src/<Test>.elm with /tmp/jvm5/rd/cfg/<cfg>.json
# modeled on compile_one in /work/test/scripts/jvm-compile-corpus.sh
set -u
cfg=$1; t=$2
REPO=/work; BUILD=/work/build
d=/tmp/jvm5/rd/out/$cfg; mkdir -p $d
unset_args=()
while IFS='=' read -r name _; do [ "$name" = ECO_HOME ] || unset_args+=(-u "$name"); done < <(env | grep -E '^ECO_[A-Z0-9_]*=' || true)
( cd /tmp/jvm5/rd/proj && env "${unset_args[@]}" ECO_HOME=/tmp/jvm5/rd/eco-home GUIDA_JS_PATH=$BUILD/compiler/build-xhr/bin/guida.js \
  node --stack-size=50000 $REPO/compiler/bin/index.js make src/$t.elm --output=$d/$t.mlir --builddir=${cfg}_$t --config=/tmp/jvm5/rd/cfg/$cfg.json ) > $d/$t.log 2>&1
$BUILD/runtime/src/codegen/ecoc --emit=mlir $d/$t.mlir > /dev/null 2> $d/$t.ecoc.mlir; echo "ecoc rc=$?"
/opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect --mlir-print-op-generic $d/$t.mlir > $d/$t.gen.mlir 2>/dev/null
ls -la $d/$t.mlir
