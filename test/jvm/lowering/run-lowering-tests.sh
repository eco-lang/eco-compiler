#!/usr/bin/env bash
# Runs the eco-jvmc lowering fixtures in this directory (plans/jvm-backend-05-lowering.md, Tests).
#
# Each *.mlir is a text-MLIR program with directives in `//` comments:
#   // CHECK: <line>   the program's output (stdout and stderr together) is exactly these lines,
#                      in order;
#   // EXIT: <n>       its exit status (default 0);
#   // ERROR: <text>   eco-jvmc must fail, and its stderr must contain <text> (one per line);
#   // MAP: <line>     the --emit-map symbol map must contain exactly this line (fields separated
#                      by tabs);
#   // LOWER-FLAGS: <args>  extra eco-jvmc options for every lowering of the program.
# Every program is lowered twice and the two jars must be byte-identical; it runs with
# -Xverify:all. Lowering takes the kernel twin table of the runtime jar (eco-jvmc --kernel-twins,
# design_docs/jvm-backend/closures-and-calls.md §14); each program is also lowered and run without twins
# (--kernel-twins none) and without uncons fusion (ECO_UNCONS_FUSION=0, H9), and must give the same
# output and exit status.
#
# Usage: run-lowering-tests.sh --eco-jvmc PATH --java PATH --runtime-jar PATH --out DIR [NAME...]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ecojvmc="" java="" rtjar="" out=""
names=()
while [ $# -gt 0 ]; do
    case "$1" in
        --eco-jvmc) ecojvmc="$2"; shift ;;
        --java) java="$2"; shift ;;
        --runtime-jar) rtjar="$2"; shift ;;
        --out) out="$2"; shift ;;
        *) names+=("$1") ;;
    esac
    shift
done
if [ -z "$ecojvmc" ] || [ -z "$java" ] || [ -z "$rtjar" ] || [ -z "$out" ]; then
    echo "usage: $0 --eco-jvmc PATH --java PATH --runtime-jar PATH --out DIR [NAME...]" >&2
    exit 2
fi
mkdir -p "$out"
if [ ${#names[@]} -eq 0 ]; then
    for f in "$here"/*.mlir; do names+=("$(basename "$f" .mlir)"); done
fi

pass=0
fail=0
for name in "${names[@]}"; do
    src="$here/$name.mlir"
    jar="$out/$name.jar"
    err="$out/$name.lower.err"
    res="$out/$name.out"
    ok=1
    why=""
    read -r -a xflags <<< "$(sed -n 's|^// LOWER-FLAGS: ||p' "$src" | head -1)"
    if grep -q '^// ERROR: ' "$src"; then
        if "$ecojvmc" "$src" "${xflags[@]}" -o "$jar" > "$err" 2>&1; then
            ok=0; why="lowering succeeded, an error was expected"
        else
            while IFS= read -r want; do
                if ! grep -qF -- "$want" "$err"; then
                    ok=0; why="missing error text: $want"
                fi
            done < <(sed -n 's|^// ERROR: ||p' "$src")
        fi
    else
        if ! "$ecojvmc" "$src" "${xflags[@]}" -o "$jar" --kernel-twins "$rtjar" --emit-map "$out/$name.map" > "$err" 2>&1; then
            ok=0; why="lowering failed: $(head -1 "$err")"
        elif ! "$ecojvmc" "$src" "${xflags[@]}" -o "$jar.again" --kernel-twins "$rtjar" > /dev/null 2>&1 || ! cmp -s "$jar" "$jar.again"; then
            ok=0; why="lowering is not deterministic (two runs gave different jars)"
        else
            while IFS= read -r want; do
                if ! grep -qxF -- "$want" "$out/$name.map"; then
                    ok=0; why="${why:+$why; }symbol map lacks: $want"
                fi
            done < <(sed -n 's|^// MAP: ||p' "$src")
            "$java" -Xverify:all -cp "$rtjar:$jar" eco.program.Main > "$res" 2>&1
            rc=$?
            want_rc="$(sed -n 's|^// EXIT: ||p' "$src" | head -1)"
            want_rc="${want_rc:-0}"
            if [ "$rc" != "$want_rc" ]; then
                ok=0; why="exit status $rc, expected $want_rc"
            fi
            if ! sed -n 's|^// CHECK: ||p' "$src" | diff -u - "$res" > "$out/$name.diff"; then
                ok=0; why="${why:+$why; }output differs (see $out/$name.diff)"
            fi
            # Without kernel twins: the same output and exit status.
            if ! "$ecojvmc" "$src" "${xflags[@]}" -o "$jar.notwins" --kernel-twins none > /dev/null 2>&1; then
                ok=0; why="${why:+$why; }lowering without kernel twins failed"
            else
                "$java" -Xverify:all -cp "$rtjar:$jar.notwins" eco.program.Main > "$res.notwins" 2>&1
                rc2=$?
                if [ "$rc2" != "$rc" ] || ! cmp -s "$res" "$res.notwins"; then
                    ok=0; why="${why:+$why; }output without kernel twins differs (see $res.notwins)"
                fi
            fi
            # Without the eco-level rewrites (ECO_UNCONS_FUSION=0, H9): the same output and exit status.
            if ! ECO_UNCONS_FUSION=0 "$ecojvmc" "$src" "${xflags[@]}" -o "$jar.nofusion" --kernel-twins "$rtjar" > /dev/null 2>&1; then
                ok=0; why="${why:+$why; }lowering with ECO_UNCONS_FUSION=0 failed"
            else
                "$java" -Xverify:all -cp "$rtjar:$jar.nofusion" eco.program.Main > "$res.nofusion" 2>&1
                rc4=$?
                if [ "$rc4" != "$rc" ] || ! cmp -s "$res" "$res.nofusion"; then
                    ok=0; why="${why:+$why; }output with ECO_UNCONS_FUSION=0 differs (see $res.nofusion)"
                fi
            fi
        fi
    fi
    if [ "$ok" = 1 ]; then
        pass=$((pass + 1))
        echo "PASS $name"
    else
        fail=$((fail + 1))
        echo "FAIL $name: $why"
    fi
done
echo "jvm-lowering-test: $pass passed, $fail failed"
[ "$fail" = 0 ]
