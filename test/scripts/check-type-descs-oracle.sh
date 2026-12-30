#!/bin/bash
# check-type-descs-oracle.sh — the type-descriptor oracle (plans/incremental-front-end-02-type-descriptors.md,
# steps T7 and T8; invariants CGEN_114, CGEN_115, HEAP_109).
#
#   usage: check-type-descs-oracle.sh [<repo-root> [<build-dir>]]
#
# Proves that runtime type information is the same whichever way the program's types reach the runtime: as
# one type table (`names.typeDescs` off) or as per-type descriptors registered at startup (on). Each program
# of type-descs-oracle-programs.txt (Debug, Dynamic, Json.Auto, ports, flags) is compiled twice with
# `--optimize --debug`, once with `{ "names": { "typeDescs": false } }` (arm `table`) and once with `true`
# (arm `descs`), whatever the default is. Then, per mode:
#
#   jit    both arms under the whole-module JIT (`ecoc --emit=jit`), plus `descs` again with
#          ECO_TYPE_DESCS=table (the `--type-descs=table` fallback). The registered type graph
#          (ECO_DUMP_TYPE_GRAPH) and the program output must be equal across the three runs.
#   aot    both arms as native executables (`eco-boot-native`): graphs equal to each other and to the JIT's,
#          outputs equal.
#   host   the port-echo and flags programs as shared libraries under `aot-port-host` (the embedding API,
#          program info v1 and v2 registered at load time): graphs and outputs equal, and the source's
#          `-- CHECK:` lines found in both.
#   jvm    the programs without ports or flags under the JVM profile (test/jvm/eco-jvm-profile.json) through
#          `eco-jvmc --emit=jar` and the JDK: outputs equal (eco-jvmc rebuilds the table from descriptors).
#
# A program both arms must reject (a `-- COMPILE-ERROR` test) compares the error text instead. Each arm's
# MLIR (text or bytecode) must also be of its kind: no `eco.type_desc` in `table`, no `eco.type_table` in `descs`.
#
# Environment:
#   ORACLE_MODES   modes to run (default "jit aot host jvm"; a mode whose tools are not built is skipped
#                  with a note, and named modes that cannot run fail)
#   ORACLE_ECO     a native `eco` to compile with; default Stage 1 (compiler/bin/index.js under node with
#                  <build-dir>/compiler/build-xhr/bin/guida.js)
#   ORACLE_FILTER  a grep -E pattern on "<suite> <Name>" to run a subset
#   ORACLE_OUT     work directory (default <build-dir>/test/type-descs-oracle; emptied first)
#   JOBS           parallel programs (default 6)
#   RUN_TIMEOUT    seconds per program run (default 60)
#
# Prints one line per program and mode, then the counts; exit 0 iff every comparison is equal.
# Takes about 3 minutes with Stage 1 and 6 jobs (all four modes; 176 s on 2026-12-22), most of it compiling.
# Local only: not part of `check` or `full` (CMake target `type-descs-oracle`).
set -u

ROOT=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
BUILD=$(cd "${2:-$ROOT/build}" && pwd)
OUT=${ORACLE_OUT:-$BUILD/test/type-descs-oracle}
MODES=${ORACLE_MODES:-}
LIST=$ROOT/test/scripts/type-descs-oracle-programs.txt
ECOC=$BUILD/runtime/src/codegen/ecoc
BOOT=$BUILD/runtime/src/codegen/eco-boot-native
HOST=$BUILD/test/aot-port-host
JVMC=$BUILD/runtime/src/codegen/jvm/eco-jvmc
JAVA=${ECO_JAVA:-$BUILD/toolchain/jdk/bin/java}
RTJAR=$BUILD/jvm/eco-runtime.jar
GUIDA=$BUILD/compiler/build-xhr/bin/guida.js
RUN_TIMEOUT=${RUN_TIMEOUT:-60}

# The settings under test come only from this script.
for v in $(env | sed -n 's/^\(ECO_[A-Za-z0-9_]*\)=.*/\1/p'); do
    [ "$v" = ECO_HOME ] || unset "$v"
done

have_mode() {
    case $1 in
    jit) [ -x "$ECOC" ] ;;
    aot) [ -x "$BOOT" ] ;;
    host) [ -x "$BOOT" ] && [ -x "$HOST" ] ;;
    jvm) [ -x "$JVMC" ] && [ -x "$JAVA" ] && [ -f "$RTJAR" ] ;;
    *) return 1 ;;
    esac
}
if [ -z "$MODES" ]; then
    for m in jit aot host jvm; do
        if have_mode $m; then MODES="$MODES $m"; else echo "note: mode $m skipped (its tools are not built)"; fi
    done
else
    for m in $MODES; do
        have_mode $m || { echo "check-type-descs-oracle: mode $m cannot run (unknown, or its tools are not built)" >&2; exit 2; }
    done
fi
if [ -n "${ORACLE_ECO:-}" ]; then
    [ -x "$ORACLE_ECO" ] || { echo "check-type-descs-oracle: ORACLE_ECO=$ORACLE_ECO is not executable" >&2; exit 2; }
else
    [ -f "$GUIDA" ] || { echo "check-type-descs-oracle: Stage 1 is not built ($GUIDA); build the guida target" >&2; exit 2; }
fi

# A fresh work directory each run (build directories included: nothing is reused from an earlier compiler).
# Only a directory this script made is removed.
if [ -e "$OUT" ]; then
    [ -f "$OUT/.type-descs-oracle" ] || { echo "check-type-descs-oracle: $OUT exists and is not ours" >&2; exit 2; }
    rm -rf -- "$OUT"
fi
mkdir -p "$OUT/cfg"
touch "$OUT/.type-descs-oracle"
echo '{ "names": { "typeDescs": false } }' > "$OUT/cfg/table.json"
echo '{ "names": { "typeDescs": true } }' > "$OUT/cfg/descs.json"
for arm in table descs; do
    python3 - "$ROOT/test/jvm/eco-jvm-profile.json" "$arm" > "$OUT/cfg/jvm-$arm.json" <<'EOF'
import json, sys
cfg = json.load(open(sys.argv[1]))
cfg.setdefault("names", {})["typeDescs"] = sys.argv[2] == "descs"
json.dump(cfg, sys.stdout, indent=1)
EOF
done
for s in elm eco-system eco-elm-explorations; do
    mkdir -p "$OUT/proj-$s"
    cp "$ROOT/test/$s/elm.json" "$OUT/proj-$s/elm.json"
    ln -sfn "$ROOT/test/$s/src" "$OUT/proj-$s/src"
done

# eco make in the current directory, with Stage 1 or ORACLE_ECO.
eco_make() {
    if [ -n "${ORACLE_ECO:-}" ]; then
        "$ORACLE_ECO" make "$@"
    else
        # The big stack of the E2E harness (test/NodeBigStack.hpp).
        ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null
        local s k=500000
        s=$(ulimit -s)
        if [ "$s" != unlimited ] && [ $((s / 10 * 9)) -lt $k ]; then k=$((s / 10 * 9)); fi
        GUIDA_JS_PATH="$GUIDA" node --stack-size=$k "$ROOT/compiler/bin/index.js" make "$@"
    fi
}

# Writes <o>/<arm>.mlir; returns the compiler's exit code.
compile_arm() {
    local suite=$1 name=$2 o=$3 arm=$4 cfg=$5 extra=""
    case $suite in
    eco-system | eco-elm-explorations)
        extra="--local-package eco/system=$ROOT/system-kernel --local-package eco/experimental=$ROOT/experimental-kernel" ;;
    esac
    (cd "$OUT/proj-$suite" && ulimit -c 0 && eco_make "src/$name.elm" --optimize --debug --config "$cfg" $extra \
        --builddir="bd-$name-$arm" --output="$o/$arm.mlir") > "$o/$arm.compile" 2>&1
}

same() { [ -s "$1" ] && cmp -s "$1" "$2"; }

# Runs `$@` with stdin closed, its output (with "exit=<code>") in <raw>.
run_to() {
    local raw=$1; shift
    # The subshell's own stderr (bash's "Aborted" notices for a crashing program) is dropped.
    (ulimit -c 0; timeout "$RUN_TIMEOUT" "$@" < /dev/null > "$raw" 2>&1; echo "exit=$?" >> "$raw") 2>/dev/null
}

one() {
    local suite=$1 name=$2
    local o=$OUT/p/$suite/$name src=$ROOT/test/$suite/src/$name.elm
    mkdir -p "$o"
    local rt rd
    compile_arm "$suite" "$name" "$o" table "$OUT/cfg/table.json"; rt=$?
    compile_arm "$suite" "$name" "$o" descs "$OUT/cfg/descs.json"; rd=$?
    if [ $rt != 0 ] || [ $rd != 0 ]; then
        # The progress counter is not compared: which counts are shown depends on how the package checks interleave. Nor
        # are the GC statistics, which an eco built with ECO_GC_STATS prints last: they differ from run to run.
        local progress='s/\r*Verifying dependencies ([0-9]*\/[0-9]*)//g;/^\[gc-stats\]/,$d'
        sed -e "s|bd-$name-table|BD|g" -e "$progress" "$o/table.compile" > "$o/table.cerr"
        sed -e "s|bd-$name-descs|BD|g" -e "$progress" "$o/descs.compile" > "$o/descs.cerr"
        if [ $rt != 0 ] && [ $rt = $rd ] && cmp -s "$o/table.cerr" "$o/descs.cerr"; then
            echo "$suite/$name compile-error err=EQ"
        else
            echo "$suite/$name compile=$rt/$rd err=NE"
        fi
        return
    fi
    local kind=EQ
    grep -aq "type_desc" "$o/table.mlir" && kind=NE
    grep -aq "type_table" "$o/descs.mlir" && kind=NE
    local line="$suite/$name kind=$kind"
    local m
    for m in $MODES; do
        case $m in
        jit)
            local f
            for f in table descs fallback; do
                local in=$o/$f.mlir envs=()
                [ $f = fallback ] && { in=$o/descs.mlir; envs=(ECO_TYPE_DESCS=table); }
                run_to "$o/$f.jit.raw" env "${envs[@]}" ECO_DUMP_TYPE_GRAPH="$o/$f.jit.graph" "$ECOC" --emit=jit "$in"
                # Not compared: the returned pointer, the JIT's object count (unit packing follows each
                # function's lowered op count, which a descriptor load raises), an abort's stack dump.
                grep -v "^main() returned:\|^Stack map: " "$o/$f.jit.raw" |
                    sed '/^Stack dump:/,/^exit=/{/^exit=/!d}' > "$o/$f.jit.out"
            done
            local g=NE out=NE
            same "$o/table.jit.graph" "$o/descs.jit.graph" && same "$o/table.jit.graph" "$o/fallback.jit.graph" && g=EQ
            cmp -s "$o/table.jit.out" "$o/descs.jit.out" && cmp -s "$o/table.jit.out" "$o/fallback.jit.out" && out=EQ
            line+=" jit:graph=$g,out=$out,$(tail -1 "$o/table.jit.out")"
            ;;
        aot)
            local arm
            for arm in table descs; do
                (ulimit -c 0; "$BOOT" "$o/$arm.mlir" -o "$o/$arm.exe") > "$o/$arm.link" 2>&1
                run_to "$o/$arm.aot.raw" env ECO_DUMP_TYPE_GRAPH="$o/$arm.aot.graph" "$o/$arm.exe"
                # The GC statistics (at exit or on a signal) hold timings: cut from their header on.
                sed '/^\[gc-stats\] /,/^exit=/{/^exit=/!d}' "$o/$arm.aot.raw" > "$o/$arm.aot.out"
            done
            local g=NE out=NE
            same "$o/table.aot.graph" "$o/descs.aot.graph" && g=EQ
            # Equal to the JIT's graph too, when the JIT ran.
            [ -e "$o/table.jit.graph" ] && ! cmp -s "$o/table.jit.graph" "$o/table.aot.graph" && g=NE
            cmp -s "$o/table.aot.out" "$o/descs.aot.out" && out=EQ
            line+=" aot:graph=$g,out=$out,$(tail -1 "$o/table.aot.out")"
            ;;
        host)
            grep -q "echoOut\|^-- FLAGS:" "$src" || continue
            local flags arm res=""
            flags=$(sed -n 's/^-- FLAGS: *//p' "$src" | head -1)
            for arm in table descs; do
                (ulimit -c 0; "$BOOT" "$o/$arm.mlir" -o "$o/$arm.so") > "$o/$arm.solink" 2>&1
                (cd "$o" && run_to "$o/$arm.host.raw" env ${flags:+ECO_AOT_FLAGS_JSON="$flags"} \
                    ECO_DUMP_TYPE_GRAPH="$o/$arm.host.graph" "$HOST" "$o/$arm.so")
                sed '/^\[gc-stats\] /,/^exit=/{/^exit=/!d}' "$o/$arm.host.raw" > "$o/$arm.host.out"
                # The source's CHECK lines found in the output.
                local n=0 k=0 pat
                while IFS= read -r pat; do
                    n=$((n + 1))
                    grep -qF -- "$pat" "$o/$arm.host.out" && k=$((k + 1))
                done < <(sed -n 's/^-- CHECK: //p' "$src")
                res+=",checks-$arm=$k/$n"
                [ $k = $n ] || res+="!"
            done
            local g=NE out=NE
            same "$o/table.host.graph" "$o/descs.host.graph" && g=EQ
            cmp -s "$o/table.host.out" "$o/descs.host.out" && out=EQ
            line+=" host:graph=$g,out=$out$res,$(tail -1 "$o/table.host.out")"
            ;;
        jvm)
            grep -q "echoOut\|^-- FLAGS:\|^port " "$src" && continue
            local arm ok=1
            for arm in table descs; do
                compile_arm "$suite" "$name" "$o" "jvm-$arm" "$OUT/cfg/jvm-$arm.json" || { ok=0; continue; }
                "$JVMC" --emit=jar "$o/jvm-$arm.mlir" -o "$o/$arm.jar" > "$o/$arm.jvmc" 2>&1 || { ok=0; continue; }
                (cd "$o" && run_to "$o/$arm.jvm.out" "$JAVA" -Xverify:all -XX:+UseSerialGC \
                    -cp "$RTJAR:$o/$arm.jar" eco.program.Main)
            done
            local out=NE
            [ $ok = 1 ] && same "$o/table.jvm.out" "$o/descs.jvm.out" && out=EQ
            line+=" jvm:out=$out,$(tail -1 "$o/table.jvm.out" 2>/dev/null)"
            ;;
        esac
    done
    echo "$line"
}
export -f eco_make compile_arm same run_to one
export ROOT BUILD OUT MODES ECOC BOOT HOST JVMC JAVA RTJAR GUIDA RUN_TIMEOUT ORACLE_ECO

echo "type-descs oracle: modes:$MODES; compiler: ${ORACLE_ECO:-Stage 1}; work dir $OUT"
start=$(date +%s)
grep -v '^#' "$LIST" | grep -E -- "${ORACLE_FILTER:-.}" |
    xargs -P "${JOBS:-6}" -L 1 bash -c 'one "$0" "$1"' | sort > "$OUT/results.txt"
cat "$OUT/results.txt"

# A line fails on any NE, a missing CHECK line ("!"), or a compile mismatch.
fails=$(grep -c "=NE\|!" "$OUT/results.txt")
total=$(grep -c . "$OUT/results.txt")
cerr=$(grep -c " compile-error err=EQ" "$OUT/results.txt")
echo "---"
echo "programs: $total ($cerr expected compile errors, the same text in both arms)"
for m in $MODES; do
    n=$(grep -c " $m:" "$OUT/results.txt")
    bad=$(grep " $m:" "$OUT/results.txt" | grep -c " $m:[^ ]*\(=NE\|!\)")
    echo "$m: $((n - bad)) of $n equal"
done
echo "failing lines: $fails; $(($(date +%s) - start)) s"
[ "$fails" = 0 ]
