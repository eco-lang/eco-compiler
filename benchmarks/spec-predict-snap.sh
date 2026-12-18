#!/bin/bash
# spec-predict-snap.sh — snapshot / restore / diff / verify the source trees a method of the static
# speculation-prediction loop may change (benchmarks/spec-predict-loop.md). A sibling of
# lss-loop-snap.sh (same logic, verbatim below the lists) with its own snapshot folder and the
# trees an eco-run speculation change touches: this container has no working git, so the snapshots
# and the per-method step.patch files ARE the loop's version history.
#
#   spec-predict-snap.sh snap    <name> [note...]   copy the trees into snapshots/spec-predict-loop/<name>/
#   spec-predict-snap.sh restore <name>             make the live trees IDENTICAL to <name> (adds, overwrites, deletes)
#   spec-predict-snap.sh verify  <name>             exit 0 iff the live trees are identical to <name>
#   spec-predict-snap.sh diff    <a> <b>            unified patch turning <a> into <b> (stdout)
#   spec-predict-snap.sh list                       snapshots with their MANIFEST note
#
# Restore is content-aware: only files whose bytes differ are rewritten (fresh mtime, so ninja sees
# them as changed); identical files keep their mtime; files present in the live tree but absent
# from the snapshot are deleted. It ends with a full `diff -r` and FAILS LOUDLY if the tree is not
# byte-identical to the snapshot.

ROOT=/work
SNAPS=$ROOT/snapshots/spec-predict-loop
# What a method may change: the runtime (jit/, codegen/ — EcoUnitPlan, EcoSplit, the MLIR passes),
# the JIT unit tests and TSan harness, the eco-run host tests, the codegen lit tests, the theory
# docs and invariants. NOT the compiler or the kernels: the loop's fixed inputs (the compiler's and
# Bench's MLIR) would no longer be what the tree builds (spec-predict-loop.md 3).
DIRS="runtime/src test/jit test/jit-scheduler-tsan test/jit-codemap-tsan test/eco-run test/codegen design_docs/theory"
# Build and doc files a step may have to edit alongside them.
FILES="CMakeLists.txt test/CMakeLists.txt test/main.cpp design_docs/invariants.csv THEORY.md"

# A snapshot taken before a path joined the lists simply does not contain it. Such a path is
# SKIPPED on restore/verify/diff rather than treated as "the snapshot says this should not exist" —
# deleting live files because an old snapshot predates them would be the opposite of fool-proof.
have() { [ -e "$1" ]; }

# Paths the HARNESS rewrites, which must never count as a source change.
# test/eco-kernel/src/TestServerConfig.elm carries the in-process test server's
# port and is regenerated with a new port by every E2E run, so tracking it
# would make `verify` fail after every gate.
EXCLUDES=""
DIFF_X=""
for e in $EXCLUDES; do DIFF_X="$DIFF_X --exclude=$(basename "$e")"; done

excluded() {
  for e in $EXCLUDES; do [ "$1" = "$e" ] && return 0; done
  return 1
}

die() { echo "spec-predict-snap: $*" >&2; exit 1; }

cmd=${1:-}; shift || true
case "$cmd" in
  snap)
    name=${1:-}; [ -n "$name" ] || die "snap needs a name"; shift
    dest=$SNAPS/$name
    [ -e "$dest" ] && die "snapshot already exists: $dest (snapshots are never overwritten)"
    mkdir -p "$dest"
    for d in $DIRS; do
      mkdir -p "$dest/$(dirname "$d")"
      cp -a "$ROOT/$d" "$dest/$d" || die "copy failed for $d"
    done
    for e in $EXCLUDES; do rm -f "$dest/$e"; done
    for f in $FILES; do
      mkdir -p "$dest/$(dirname "$f")"
      cp -a "$ROOT/$f" "$dest/$f" || die "copy failed for $f"
    done
    { echo "name: $name"; echo "date: $(date -u +%FT%TZ)"; echo "dirs: $DIRS"; echo "files: $FILES"; echo "note: $*"; } > "$dest/MANIFEST"
    echo "snapshot written: $dest"
    ;;
  restore)
    name=${1:-}; [ -n "$name" ] || die "restore needs a name"
    src=$SNAPS/$name; [ -d "$src" ] || die "no such snapshot: $src"
    for d in $DIRS; do
      have "$src/$d" || { echo "skipped  $d (not in snapshot $name)"; continue; }
      # 1. copy files that are missing or differ (fresh mtime on every rewritten file)
      ( cd "$src/$d" && find . -type f -print0 ) | while IFS= read -r -d '' f; do
        excluded "$d/${f#./}" && continue
        if ! cmp -s "$src/$d/$f" "$ROOT/$d/$f"; then
          mkdir -p "$(dirname "$ROOT/$d/$f")"
          cp --preserve=mode "$src/$d/$f" "$ROOT/$d/$f" || die "copy failed: $d/$f"
          echo "restored $d/$f"
        fi
      done
      # 2. delete files that exist in the live tree but not in the snapshot
      ( cd "$ROOT/$d" && find . -type f -print0 ) | while IFS= read -r -d '' f; do
        excluded "$d/${f#./}" && continue
        if [ ! -e "$src/$d/$f" ]; then rm -f "$ROOT/$d/$f" && echo "deleted  $d/$f"; fi
      done
      # 3. drop directories the step created
      ( cd "$ROOT/$d" && find . -depth -type d -empty -print0 ) | while IFS= read -r -d '' e; do
        [ "$e" = "." ] && continue
        [ -d "$src/$d/$e" ] || rmdir "$ROOT/$d/$e" 2>/dev/null && echo "rmdir    $d/$e"
      done
    done
    for f in $FILES; do
      have "$src/$f" || { echo "skipped  $f (not in snapshot $name)"; continue; }
      if ! cmp -s "$src/$f" "$ROOT/$f"; then
        cp --preserve=mode "$src/$f" "$ROOT/$f" || die "copy failed: $f"
        echo "restored $f"
      fi
    done
    for d in $DIRS; do
      have "$src/$d" || continue
      diff -r $DIFF_X "$src/$d" "$ROOT/$d" >/dev/null || die "RESTORE FAILED — $d still differs from $name (see: diff -r $src/$d $ROOT/$d)"
    done
    for f in $FILES; do
      have "$src/$f" || continue
      cmp -s "$src/$f" "$ROOT/$f" || die "RESTORE FAILED — $f still differs from $name"
    done
    echo "tree restored to snapshot $name (verified byte-identical)"
    echo "if the step added or removed .elm/.cpp files, re-run: cmake --preset build   (CMake globs sources at configure time)"
    ;;
  verify)
    name=${1:-}; [ -n "$name" ] || die "verify needs a name"
    src=$SNAPS/$name; [ -d "$src" ] || die "no such snapshot: $src"
    ok=1
    for d in $DIRS; do have "$src/$d" || continue; diff -rq $DIFF_X "$src/$d" "$ROOT/$d" || ok=0; done
    for f in $FILES; do have "$src/$f" || continue; cmp -s "$src/$f" "$ROOT/$f" || { echo "differs: $f"; ok=0; }; done
    [ $ok = 1 ] && echo "live tree == snapshot $name" || die "live tree DIFFERS from $name"
    ;;
  diff)
    a=${1:-}; b=${2:-}; [ -n "$a" ] && [ -n "$b" ] || die "diff needs two snapshot names"
    [ -d "$SNAPS/$a" ] && [ -d "$SNAPS/$b" ] || die "no such snapshot"
    for d in $DIRS; do ( cd "$SNAPS" && [ -e "$a/$d" -o -e "$b/$d" ] && diff -ruN $DIFF_X "$a/$d" "$b/$d" ); done
    for f in $FILES; do ( cd "$SNAPS" && [ -e "$a/$f" -o -e "$b/$f" ] && diff -uN "$a/$f" "$b/$f" ); done
    exit 0
    ;;
  list)
    for m in "$SNAPS"/*/MANIFEST; do [ -f "$m" ] && { sed -n 's/^name: //p' "$m" | tr '\n' ' '; sed -n 's/^date: //p' "$m" | tr '\n' ' '; sed -n 's/^note: //p' "$m"; }; done
    ;;
  *)
    sed -n '2,12p' "$0"; exit 1
    ;;
esac
