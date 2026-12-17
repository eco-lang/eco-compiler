#!/bin/sh
# HEAP_101 (plans/eco-run-jit-08-jit-frame-walk.md): the private libunwind copy exports exactly its four
# renamed entry points, has no COMDAT group (a group would let a static link merge the copy's FDE cache
# and other template statics with the public archive's), and links beside the static public archive
# (the static-glibc and musl link shape) without clashes. Usage: check-private-unwind.sh OBJ ARCHIVE CC
# (READELF overrides the readelf used).
set -eu
obj=$1; archive=$2; cc=$3
got=$(nm -g --defined-only "$obj" | awk '{print $3}' | sort | tr '\n' ' ')
want="ecopu_get_reg ecopu_init_local ecopu_set_reg ecopu_step "
[ "$got" = "$want" ] || { echo "check-private-unwind: exports '$got', want '$want'" >&2; exit 1; }
groups=$("${READELF:-readelf}" -S -W "$obj" | grep -c ' GROUP ' || true)
[ "$groups" = 0 ] || { echo "check-private-unwind: $groups COMDAT group sections left in $obj" >&2; exit 1; }
t=$(mktemp -d /tmp/check-private-unwind.XXXXXX)
cat > "$t/m.c" <<'EOC'
int ecopu_step(void *); int __unw_step(void *);
int main(int argc, char **argv) { (void)argv; return argc > 5 ? ecopu_step(0) + __unw_step(0) : 0; }
EOC
"$cc" -o "$t/m" "$t/m.c" "$obj" "$archive" -lpthread -ldl || { echo "check-private-unwind: static link failed" >&2; rm -rf "$t"; exit 1; }
"$t/m" || { echo "check-private-unwind: the linked program failed" >&2; rm -rf "$t"; exit 1; }
rm -rf "$t"
echo "check-private-unwind: ok"
