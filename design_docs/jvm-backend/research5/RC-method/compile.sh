#!/usr/bin/env bash
# compile.sh <cfg: off|on> <suite> <Test>  -- mirrors compile_one of test/scripts/jvm-compile-corpus.sh
# but takes the config from /tmp/jvm5/rc/configs and writes to /tmp/jvm5/rc/out/<cfg>/.
set -u
REPO=/work; OUT=/work/build/test-jvm
cfg="$1" suite="$2" t="$3"
d=/tmp/jvm5/rc/out/$cfg; mkdir -p "$d"
case "$suite" in
  eco-system) flags="--local-package eco/system=$REPO/system-kernel-cpp --local-package eco/experimental=$REPO/experimental-kernel-cpp";;
  *) flags="";;
esac
unset_args=()
while IFS='=' read -r name _; do [ "$name" = ECO_HOME ] || unset_args+=(-u "$name"); done < <(env | grep -E '^ECO_[A-Z0-9_]*=' || true)
( cd "$OUT/$suite" && env "${unset_args[@]}" ECO_HOME="$OUT/eco-home" GUIDA_JS_PATH="$REPO/build/compiler/build-xhr/bin/guida.js" \
  node --stack-size=500000 "$REPO/compiler/bin/index.js" make "src/$t.elm" --output="$d/$t.mlir" --builddir="rc5_${cfg}_$t" \
  --config="/tmp/jvm5/rc/configs/$cfg.json" $flags ) > "$d/$t.log" 2>&1
echo "exit $? -> $d/$t.mlir"
/work/build/runtime/src/codegen/ecoc --emit=mlir "$d/$t.mlir" > /dev/null 2> "$d/$t.txt.mlir"; echo "ecoc exit $?"
