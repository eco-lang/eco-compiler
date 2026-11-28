#!/bin/bash
# tt-loop-artifacts.sh ID REGEX — Phase 2 of benchmarks/typetable-hash-loop.md: the text MLIR, optimised LLVM IR
# and assembly of every function whose symbol matches REGEX (an extended regex over symbol names), for the
# candidate $BK/bin/eco-opt$ID built from $BK/bin/eco$ID.mlir. The big intermediate files go to the scratchpad and
# are deleted; only the extracted functions are kept in local-dev/typetable-hash-loop/$ID/.
set -u
ID=${1:?id}; RE=${2:?symbol regex}
BK=/work/build/compiler/build-kernel; BOOT=/work/build/runtime/src/codegen/eco-boot-native
TMP=/tmp/claude-1000/-work/12c9e1d9-8a98-4a74-a85d-e83aa540543f/scratchpad/tt-art-$ID
OUT=/work/local-dev/typetable-hash-loop/$ID
mkdir -p "$TMP" "$OUT"
ulimit -c 0
# 1. text MLIR: the candidate compiles its own source (it is at its fixed point, so this is its own code).
( cd $BK && rm -rf eco-stuff && touch ~/.eco/0.2.0/packages/registry.dat && env ECO_MONO_ENGINE=solver ECO_MONO_LSS=1 \
    ./bin/eco-opt$ID make --text-mlir --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel-cpp \
    --output="$TMP/text.mlir" /work/compiler/src/Terminal/Main.elm > "$TMP/text.log" 2>&1 ) || { echo "text mlir failed"; tail "$TMP/text.log"; }
python3 - "$TMP/text.mlir" "$RE" > "$OUT/mlir.txt" <<'EOF'
import re, sys
pat = re.compile(sys.argv[2]); buf = None; n = 0
for line in open(sys.argv[1], errors="replace"):
    if line.startswith('  "func.func"() ({'):
        buf = [line]; continue
    if buf is not None:
        buf.append(line)
        if line.startswith("  }) {"):
            m = re.search(r'sym_name = "([^"]+)"', line)
            if m and pat.search(m.group(1)):
                sys.stdout.write("".join(buf) + "\n"); n += 1
            buf = None
sys.stderr.write("mlir functions: %d\n" % n)
EOF
# 2. optimised LLVM IR.
$BOOT $BK/bin/eco$ID.mlir --emit=llvm -o "$TMP/out.ll" > "$TMP/ll.log" 2>&1 || { echo "emit llvm failed"; tail "$TMP/ll.log"; }
python3 - "$TMP/out.ll" "$RE" > "$OUT/llvm.ll" <<'EOF'
import re, sys
pat = re.compile(sys.argv[2]); on = False; n = 0
for line in open(sys.argv[1], errors="replace"):
    if line.startswith("define "):
        m = re.search(r'@"?([^"( ]+)"?\(', line)
        on = bool(m and pat.search(m.group(1)))
        n += on
    if on:
        sys.stdout.write(line)
        if line.startswith("}"):
            sys.stdout.write("\n"); on = False
sys.stderr.write("llvm functions: %d\n" % n)
EOF
# 3. assembly of the linked binary, by symbol.
nm $BK/bin/eco-opt$ID | awk '$2 ~ /^[tTwW]$/ {print $3}' | grep -E "$RE" | sort -u > "$OUT/symbols.txt"
: > "$OUT/asm.txt"
while read -r sym; do
  objdump -d --no-show-raw-insn -M intel --disassemble="$sym" $BK/bin/eco-opt$ID | sed -n '/^[0-9a-f]* </,$p' >> "$OUT/asm.txt"
done < "$OUT/symbols.txt"
echo "asm symbols: $(wc -l < "$OUT/symbols.txt"), asm lines: $(wc -l < "$OUT/asm.txt")"
rm -rf "$TMP"
echo ART-DONE
