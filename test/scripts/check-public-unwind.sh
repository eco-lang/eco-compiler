#!/bin/sh
# HEAP_105 (plans/eco-run-tiering-03-concurrent-publication.md): the public libunwind, the copy the
# JIT registers its FDEs with, takes a reader-writer lock around its FDE cache. A tier-up registers
# FDEs while the mutator's GC walk may be stepping a frame with the same library, which is sound
# only with that lock. An LLVM libunwind built with threads imports pthread_rwlock_rdlock,
# pthread_rwlock_wrlock and pthread_rwlock_unlock (RWMutex.hpp); one built without them
# (LIBUNWIND_ENABLE_THREADS=OFF) has a no-op lock and imports none.
#
# Usage: check-public-unwind.sh LIBRARY [NM]     the check: prints the symbols found, exit 1 if any is missing
#        check-public-unwind.sh --quiet LIBRARY [NM]   the same without output (the configure-time probe)
#        check-public-unwind.sh --self-test CC [NM]    the check rejects a library with no lock
set -eu

# Prints the undefined rwlock symbols of library $1 (nm $2), one per line.
rwlock_symbols() {
    case "$1" in
        *.so|*.so.*|*.dylib) flags="-D -u" ;;
        *) flags="-u" ;;
    esac
    # shellcheck disable=SC2086
    "$2" $flags "$1" 2>/dev/null |
        sed -n 's/.*[[:space:]]\(pthread_rwlock_\(rdlock\|wrlock\|unlock\)\)\(@.*\)\{0,1\}$/\1/p' | sort -u
}

# Checks library $1 with nm $2; $3 non-empty silences the report. Returns 1 if a symbol is missing.
check() {
    [ -r "$1" ] || { [ -n "$3" ] || echo "check-public-unwind: cannot read $1" >&2; return 1; }
    found=$(rwlock_symbols "$1" "$2" | tr '\n' ' ')
    missing=""
    for s in pthread_rwlock_rdlock pthread_rwlock_unlock pthread_rwlock_wrlock; do
        case " $found" in *" $s "*) ;; *) missing="$missing $s" ;; esac
    done
    if [ -n "$missing" ]; then
        [ -n "$3" ] || echo "check-public-unwind: $1 does not import$missing: its FDE cache has no lock," \
            "so no JIT link may run beside a stack walk (HEAP_105)" >&2
        return 1
    fi
    [ -n "$3" ] || echo "check-public-unwind: ok ($1 imports $found)"
    return 0
}

case "${1:-}" in
    --self-test)
        cc=$2; nm=${3:-nm}
        t=$(mktemp -d /tmp/check-public-unwind.XXXXXX)
        trap 'rm -rf "$t"' EXIT
        echo 'int eco_check_public_unwind_empty;' > "$t/e.c"
        "$cc" -c -o "$t/e.o" "$t/e.c"
        ar rcs "$t/libunwind.a" "$t/e.o"
        if check "$t/libunwind.a" "$nm" quiet; then
            echo "check-public-unwind: self-test failed: a library without the lock was accepted" >&2
            exit 1
        fi
        # And one that does import the three is accepted.
        cat > "$t/l.c" <<'EOC'
#include <pthread.h>
static pthread_rwlock_t l = PTHREAD_RWLOCK_INITIALIZER;
int eco_check_public_unwind_locked(void) {
    pthread_rwlock_rdlock(&l); pthread_rwlock_unlock(&l);
    pthread_rwlock_wrlock(&l); return pthread_rwlock_unlock(&l);
}
EOC
        "$cc" -c -o "$t/l.o" "$t/l.c"
        ar rcs "$t/liblocked.a" "$t/l.o"
        check "$t/liblocked.a" "$nm" quiet || {
            echo "check-public-unwind: self-test failed: a library with the lock was rejected" >&2
            exit 1
        }
        echo "check-public-unwind: self-test ok"
        ;;
    --quiet)
        check "$2" "${3:-nm}" quiet
        ;;
    "")
        echo "usage: check-public-unwind.sh [--quiet] LIBRARY [NM] | --self-test CC [NM]" >&2
        exit 2
        ;;
    *)
        check "$1" "${2:-nm}" ""
        ;;
esac
