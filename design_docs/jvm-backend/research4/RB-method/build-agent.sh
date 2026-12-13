#!/usr/bin/env bash
# Builds the box-census agent jar. Usage: build-agent.sh OUT_DIR [RUNTIME_JAR]   (needs JDK 24+: java.lang.classfile)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
O="$1"; RT="${2:-/work/build/jvm/eco-runtime.jar}"; JDK="${JDK:-/work/build/toolchain/jdk/bin}"
rm -rf "$O/classes"; mkdir -p "$O/classes"
"$JDK/javac" -cp "$RT" -d "$O/classes" "$HERE/agent/BoxCensusAgent.java"
printf 'Premain-Class: eco.census.BoxCensusAgent\n' > "$O/manifest.txt"
"$JDK/jar" cfm "$O/box-census-agent.jar" "$O/manifest.txt" -C "$O/classes" .
echo "$O/box-census-agent.jar"
