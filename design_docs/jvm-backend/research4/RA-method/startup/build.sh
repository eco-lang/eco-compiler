#!/bin/bash
# usage: build.sh JDK_BIN WORKDIR N...   -> WORKDIR/nN/{D,I,A,M}.jar
set -e
J=$1; W=$2; shift 2
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$W/gen" && "$J/javac" -d "$W/gen" "$HERE/GenMh.java"
for N in "$@"; do
  d=$W/n$N; rm -rf "$d"; mkdir -p "$d/src" "$d/cls"
  python3 "$HERE/gen.py" "$d/src" "$N"
  "$J/java" -cp "$W/gen" GenMh "$d/mcls" "$N"
  "$J/javac" -J-Xmx4g -nowarn -d "$d/cls" "$HERE/Clo.java" $(find "$d/src" -name '*.java')
  "$J/javac" -d "$d/mcls" -cp "$d/cls:$d/mcls" "$d/mcls/b/MainM.java"
  (cd "$d/cls" && "$J/jar" cf ../D.jar b/Fn1_J_J.class b/D*.class b/MainD.class \
     && "$J/jar" cf ../I.jar b/Fn1_J_J.class b/I*.class b/MainI.class \
     && "$J/jar" cf ../A.jar b/Fn1_J_J.class b/A*.class b/MainA.class b/c)
  (cd "$d/mcls" && cp "$d/cls/b/Clo.class" b/ && "$J/jar" cf ../M.jar b)
  ls -la "$d"/*.jar
done
