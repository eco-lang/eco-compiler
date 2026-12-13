#!/bin/sh
# Generates BenchA/B/C/J from the template and compiles everything into classes/.
set -e
cd "$(dirname "$0")"  # sources in src/; BenchA..D,J are generated from the template
for x in A B C D J; do sed -e "s/BenchX/Bench$x/g" -e "s/KX/K$x/g" BenchX.java.tmpl > src/Bench$x.java; done
rm -rf classes; mkdir classes
/work/build/toolchain/jdk/bin/javac --release 27 -Xlint:all,-auxiliaryclass -Werror -d classes src/*.java
