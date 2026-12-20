#!/bin/sh
# check-run-cache-env-test.sh: shows each rule of check-run-cache-env.py failing on fake archives
# (plans/eco-run-jit-13-warm-start-cache.md, step 2, JITC_002).
#
#   usage: check-run-cache-env-test.sh <repo-root>
#
# Prints PASS <case> or FAIL <case>: status <n>; exits 1 if a case failed.
set -eu
ROOT=${1:?usage: check-run-cache-env-test.sh <repo-root>}
W=/tmp/eco-run-11-envcheck.$$
rm -rf "$W"
mkdir -p "$W/src/runtime/src/codegen/Passes" "$W/src/runtime/src/jit"
for f in runtime/src/codegen/EcoBackend.cpp runtime/src/codegen/EcoNativeDriver.cpp \
         runtime/src/codegen/Passes/EcoEarlyGcFreeCensus.cpp; do
    cp "$ROOT/$f" "$W/src/$f"
done
cp -R "$W/src" "$W/src-new"
printf 'std::ifstream x("y");\n' >> "$W/src-new/runtime/src/codegen/EcoBackend.cpp"
# One more source tree per further file-reading API rule 4 counts (13 review K12).
n=0
for snippet in 'std::fstream x("y");' 'int fd = ::open("y", 0);' 'int fd = openat(d, "y", 0);' \
               'ssize_t r = ::read(fd, b, 1);' 'ssize_t r = pread(fd, b, 1, 0);' \
               'auto b = llvm::MemoryBuffer::getOpenFile(fd, "y", 1);' \
               'auto b = llvm::MemoryBuffer::getFileSlice("y", 1, 0);' \
               'void *p = mmap(nullptr, 1, 1, 1, fd, 0);' 'FILE *f = popen("y", "r");' \
               'auto n = std::filesystem::file_size("y");'; do
    n=$((n + 1))
    cp -R "$W/src" "$W/src-api$n"
    printf '%s\n' "$snippet" >> "$W/src-api$n/runtime/src/codegen/EcoBackend.cpp"
done
# An #include line is not a read.
cp -R "$W/src" "$W/src-include"
printf '#include <fstream>\n' >> "$W/src-include/runtime/src/codegen/EcoBackend.cpp"
# Tiering 12 (plans/eco-run-tiering-12-lazy-cached-startup.md S2): a file read in a program-item
# serialiser is unclassified (rule 4); the program key's text holds only its five lines and reads
# no environment (rule 6).
cp -R "$W/src" "$W/src-items"
printf 'std::ifstream x("y");\n' > "$W/src-items/runtime/src/jit/EcoProgramItems.cpp"
cp -R "$W/src" "$W/src-key"
cp "$ROOT/runtime/src/jit/EcoRunCache.cpp" "$W/src-key/runtime/src/jit/EcoRunCache.cpp"
cp -R "$W/src-key" "$W/src-key-line"
cp -R "$W/src-key" "$W/src-key-env"
python3 - "$W" <<'PY'
import sys
w = sys.argv[1]
for tree, extra in (("src-key-line", '    t += "path=" + std::string("x") + "\\n";\n'),
                    ("src-key-env", '    if (getenv("ECO_X")) t += "x";\n')):
    p = f"{w}/{tree}/runtime/src/jit/EcoRunCache.cpp"
    s = open(p).read()
    anchor = '    t += "input-bytes="'
    assert anchor in s
    open(p, "w").write(s.replace(anchor, extra + anchor, 1))
PY
failures=0
# check <case> <expected status> <role> <NAME> [sources]
check() {
    name=$1; want=$2; role=$3; var=$4; src=${5:-$W/src}
    printf 'xx\000%s\000yy' "$var" > "$W/$name.a"
    printf '%s %s\n' "$role" "$W/$name.a" > "$W/$name.list"
    got=0
    python3 "$ROOT/test/scripts/check-run-cache-env.py" "$ROOT" "$W/$name.list" --sources "$src" \
        > "$W/$name.out" 2>&1 || got=$?
    if [ "$got" = "$want" ]; then
        echo "PASS $name"
    else
        echo "FAIL $name: status $got"
        cat "$W/$name.out"
        failures=$((failures + 1))
    fi
}
check clean 0 lowering ECO_INLINE_ALLOC
check run-only-in-lowering 1 lowering ECO_RUN_FOO
check heap-prefix-in-lowering 1 lowering ECO_GC_FOO
check exact-run-only-in-lowering 1 lowering ECO_RUNNER_FLAGS
check eager-in-lowering 1 lowering ECO_JIT_EAGER
check audited-allowed 0 lowering ECO_LOWERING_TIMELINE
check unbypassed-diagnostic 1 lowering ECO_NEW_THING_DUMP
check loader-unclassified 1 loader ECO_SOMETHING
check loader-listed-keyed 0 loader ECO_INLINE_ALLOC
check loader-jit 0 loader ECO_JIT_FOO
check new-file-read 1 lowering ECO_INLINE_ALLOC "$W/src-new"
k=1
while [ "$k" -le "$n" ]; do
    check "new-file-read-api$k" 1 lowering ECO_INLINE_ALLOC "$W/src-api$k"
    k=$((k + 1))
done
check include-is-not-a-read 0 lowering ECO_INLINE_ALLOC "$W/src-include"
check serialiser-unclassified 1 loader ECO_PROGRAM_ITEMS_THING
check serialiser-file-read 1 lowering ECO_INLINE_ALLOC "$W/src-items"
check program-key-clean 0 lowering ECO_INLINE_ALLOC "$W/src-key"
check program-key-extra-line 1 lowering ECO_INLINE_ALLOC "$W/src-key-line"
check program-key-reads-env 1 lowering ECO_INLINE_ALLOC "$W/src-key-env"
# A keyed name that starts with a run-only prefix (ECO_RUN_TIER_SWAP, user ruling U13): accepted in
# a loader archive; rule 5 refuses a def that lists such a name after the prefix.
check loader-keyed-run-prefix 0 loader ECO_RUN_TIER_SWAP
printf 'ECO_RUN_CACHE_ENV_RUN_ONLY_PREFIX("ECO_RUN_")\nECO_RUN_CACHE_ENV_KEYED("ECO_RUN_X", "x")\n' > "$W/shadow.def"
printf 'xx\000ECO_INLINE_ALLOC\000yy' > "$W/shadow.a"
printf 'loader %s\n' "$W/shadow.a" > "$W/shadow.list"
got=0
python3 "$ROOT/test/scripts/check-run-cache-env.py" "$ROOT" "$W/shadow.list" --sources "$W/src" --def "$W/shadow.def" \
    > "$W/shadow.out" 2>&1 || got=$?
if [ "$got" = 1 ] && grep -q "rule 5" "$W/shadow.out"; then echo "PASS keyed-after-prefix"; else
    echo "FAIL keyed-after-prefix: status $got"; cat "$W/shadow.out"; failures=$((failures + 1)); fi
rm -rf "$W"
[ "$failures" = 0 ]
