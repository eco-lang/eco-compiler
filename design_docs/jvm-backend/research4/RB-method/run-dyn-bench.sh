#!/usr/bin/env bash
# RB-boxing dynamic census of research3's three micro-benchmarks under the box-census agent.
# Usage: run-dyn-bench.sh WORKDIR   (env ECO_JVMC, RUNTIME_JAR, AGENT_JAR, JAVA, GUIDA_JS_PATH)
set -euo pipefail
W="$1"; mkdir -p "$W/src"
B=/work/design_docs/jvm-backend/research3/RA-method/bench
cp -p "$B"/*.elm "$W/src/"; cp -p /work/test/elm/elm.json "$W/"
[ -d "$W/eco-home/0.2.0" ] || { mkdir -p "$W/eco-home"; cp -a "$HOME/.eco/0.2.0" "$W/eco-home/0.2.0"; }
cd "$W"
for b in BenchRecordFold BenchListInt BenchDictInt; do
    env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$W/eco-home" GUIDA_JS_PATH="${GUIDA_JS_PATH:-/work/build/compiler/build-xhr/bin/guida.js}" \
      node --stack-size=65500 /work/compiler/bin/index.js make "src/$b.elm" --config=/work/test/jvm/eco-jvm-profile.json --output="$W/$b.mlir" > "$b.make.log" 2>&1
    "${ECO_JVMC:-/work/build/runtime/src/codegen/jvm/eco-jvmc}" "$b.mlir" -o "$b.jar"
    "${JAVA:-/work/build/toolchain/jdk/bin/java}" -Xss16m -javaagent:"$AGENT_JAR=$W/$b" -cp "${RUNTIME_JAR:-/work/build/jvm/eco-runtime.jar}:$b.jar" eco.program.Main > "$b.out" 2>&1
    python3 -I "$(dirname "$0")/census_dyn_report.py" "$W/$b" | head -8
done
