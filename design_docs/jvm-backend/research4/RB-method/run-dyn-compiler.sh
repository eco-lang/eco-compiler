#!/usr/bin/env bash
# RB-boxing dynamic census of the JVM-hosted compiler compiling eco-system/HashTypedTest (as
# research3/RA-method/run-compiler-profile.sh), once plain (timed) and once under the box-census agent.
# Usage: run-dyn-compiler.sh COMPILER_JAR RUNTIME_JAR AGENT_JAR WORKDIR
#   COMPILER_JAR  e.g. eco-jvmc <compiler M1 (eco or jvm dialect)> -o m1.jar (not bundled: the runtime goes on -cp)
#   AGENT_JAR     built by build-agent.sh
set -euo pipefail
JAR="$1"; RT="$2"; AG="$3"; R="$4"
JAVA="${JAVA:-/work/build/toolchain/jdk/bin/java}"
mkdir -p "$R/eco-system"
[ -d "$R/eco-home/0.2.0" ] || { mkdir -p "$R/eco-home"; cp -a "$HOME/.eco/0.2.0" "$R/eco-home/0.2.0"; }
touch "$R/eco-home/0.2.0/packages/registry.dat"
cp -p /work/test/eco-system/elm.json "$R/eco-system/"
ln -sfn /work/test/eco-system/src "$R/eco-system/src"
run() { local tag="$1"; shift
    ( cd "$R/eco-system" && env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$R/eco-home" \
      /usr/bin/time -v -o "$R/time-$tag.txt" "$JAVA" -Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED \
      -XX:-DontCompileHugeMethods "$@" -cp "$RT:$JAR" eco.program.Main make src/HashTypedTest.elm \
      --output="$R/HashTypedTest-$tag.mlir" --builddir="rb_$tag" --local-package eco/system=/work/system-kernel-cpp \
      --local-package eco/experimental=/work/experimental-kernel-cpp ) > "$R/$tag.log" 2>&1
}
run plain
run census -javaagent:"$AG=$R/census"
cmp "$R/HashTypedTest-plain.mlir" "$R/HashTypedTest-census.mlir"
python3 -I "$(dirname "$0")/census_dyn_report.py" --stacks "$R/census"
