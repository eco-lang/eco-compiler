#!/bin/bash
# Counts how many DISTINCT closure targets the JVM-hosted Eco compiler actually creates while compiling
# one program (each would be one class loaded under an AOT-class-per-target design), by putting a
# counting copy of eco.runtime.Closure (create/apply instrumented) ahead of the runtime on the classpath.
# Mirrors research3/RA-method/run-compiler-profile.sh.
# usage: count-closure-targets.sh JDK_BIN JARDIR(eco-compiler.jar, eco-runtime.jar, guida.js) WORKDIR
set -euo pipefail
J=$1; JARS=$2; R=$3
mkdir -p "$R/cls/eco/runtime" "$R/eco-system"
cp /work/jvm/runtime/src/eco/runtime/Closure.java "$R/Closure.java"
python3 - "$R/Closure.java" <<'EOF'
import sys
p = sys.argv[1]; s = open(p).read()
s = s.replace("""        return new Closure(entry, arity, captured);
    }""", """        SEEN.add(entry); CREATES.incrementAndGet();
        return new Closure(entry, arity, captured);
    }
    static final java.util.Set<MethodHandle> SEEN = java.util.concurrent.ConcurrentHashMap.newKeySet();
    static final java.util.concurrent.atomic.AtomicLong CREATES = new java.util.concurrent.atomic.AtomicLong(), APPLIES = new java.util.concurrent.atomic.AtomicLong();
    static {
        // The program ends with Runtime.halt (no shutdown hooks): a daemon thread rewrites the counts.
        Thread t = new Thread(() -> {
            java.util.Set<String> names = new java.util.HashSet<>(); java.util.Set<MethodHandle> done = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>()); int opaque = 0;
            while (true) {
                for (MethodHandle h : SEEN) { if (!done.add(h)) continue; try { var i = MethodHandles.lookup().revealDirect(h); names.add(i.getDeclaringClass().getName() + "." + i.getName()); } catch (Exception e) { opaque++; } }
                String line = "CLOSURE-COUNT distinct_targets=" + names.size() + " opaque_handles=" + opaque + " handle_objects=" + SEEN.size() + " creates=" + CREATES.get() + " applies=" + APPLIES.get() + "\\n";
                try { java.nio.file.Files.writeString(java.nio.file.Path.of(System.getProperty("count.out", "/tmp/closure-count.txt")), line); } catch (Exception e) { }
                try { Thread.sleep(100); } catch (InterruptedException e) { return; }
            }
        });
        t.setDaemon(true); t.start();
    }""")
s = s.replace("""    public static Object apply(Object closure, Object[] args) {
        Object f = closure;""", """    public static Object apply(Object closure, Object[] args) {
        APPLIES.incrementAndGet();
        Object f = closure;""")
open(p, 'w').write(s)
EOF
"$J/javac" -cp "$JARS/eco-runtime.jar" -d "$R/cls" "$R/Closure.java"
[ -d "$R/eco-home/0.2.0" ] || { mkdir -p "$R/eco-home"; cp -a "$HOME/.eco/0.2.0" "$R/eco-home/0.2.0"; }
touch "$R/eco-home/0.2.0/packages/registry.dat"
cp -p /work/test/eco-system/elm.json "$R/eco-system/"
ln -sfn /work/test/eco-system/src "$R/eco-system/src"
cd "$R/eco-system"
env -i HOME="$HOME" PATH="$PATH" ECO_HOME="$R/eco-home" GUIDA_JS_PATH="$JARS/guida.js" \
  "$J/java" -Xmx3g -Xss16m --enable-native-access=ALL-UNNAMED -XX:-DontCompileHugeMethods -Dcount.out="$R/count.txt" \
  -cp "$R/cls:$JARS/eco-compiler.jar" eco.program.Main make src/HashTypedTest.elm \
  --output="$R/HashTypedTest.mlir" --builddir=ra_count_$$ \
  --local-package eco/system=/work/system-kernel-cpp --local-package eco/experimental=/work/experimental-kernel-cpp \
  2>&1 | tail -3
cat "$R/count.txt"
