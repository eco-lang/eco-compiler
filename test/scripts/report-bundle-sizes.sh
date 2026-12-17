#!/bin/sh
# Prints the sizes of an installed eco bundle and fails above a limit
# (plans/eco-run-jit-15-tooling-and-release.md, D10).
#
#   usage: report-bundle-sizes.sh <root> <max-eco-run-bytes> <max-archive-bytes> [archive]
#
# One line per item, "name bytes MiB": bin/eco, bin/eco-run, lib/eco-runtime (du -sk x 1024) and,
# when given, the archive. A limit of 0 means report only. Exits 1 naming each item above its
# limit, 2 on a usage error or a missing bin/eco-run.
set -eu

USAGE="usage: report-bundle-sizes.sh <root> <max-eco-run-bytes> <max-archive-bytes> [archive]"
ROOT=${1:?$USAGE}
MAX_RUN=${2:?$USAGE}
MAX_ARCHIVE=${3:?$USAGE}
ARCHIVE=${4:-}

case "$MAX_RUN$MAX_ARCHIVE" in
    *[!0-9]*) echo "$USAGE" >&2; exit 2 ;;
esac

# bytes of a file, from ls (portable: no GNU stat)
file_bytes() { ls -ln "$1" | awk '{ print $5 }'; }
# "name bytes MiB"
line() { awk -v n="$1" -v b="$2" 'BEGIN { printf "%s %d %.1f\n", n, b, b / 1048576 }'; }

[ -f "$ROOT/bin/eco-run" ] || [ -f "$ROOT/bin/eco-run.exe" ] \
    || { echo "report-bundle-sizes: $ROOT/bin/eco-run is missing" >&2; exit 2; }
RUN="$ROOT/bin/eco-run"
[ -f "$RUN" ] || RUN="$ROOT/bin/eco-run.exe"
ECO="$ROOT/bin/eco"
[ -f "$ECO" ] || ECO="$ROOT/bin/eco.exe"

status=0
if [ -f "$ECO" ]; then line bin/eco "$(file_bytes "$ECO")"; fi
run_bytes=$(file_bytes "$RUN")
line bin/eco-run "$run_bytes"
if [ -d "$ROOT/lib/eco-runtime" ]; then
    line lib/eco-runtime "$(( $(du -sk "$ROOT/lib/eco-runtime" | awk '{ print $1 }') * 1024 ))"
fi
if [ "$MAX_RUN" -gt 0 ] && [ "$run_bytes" -gt "$MAX_RUN" ]; then
    echo "report-bundle-sizes: bin/eco-run is $run_bytes bytes, above the limit $MAX_RUN" >&2
    status=1
fi
if [ -n "$ARCHIVE" ]; then
    archive_bytes=$(file_bytes "$ARCHIVE")
    line "$(basename "$ARCHIVE")" "$archive_bytes"
    if [ "$MAX_ARCHIVE" -gt 0 ] && [ "$archive_bytes" -gt "$MAX_ARCHIVE" ]; then
        echo "report-bundle-sizes: $ARCHIVE is $archive_bytes bytes, above the limit $MAX_ARCHIVE" >&2
        status=1
    fi
fi
exit $status
