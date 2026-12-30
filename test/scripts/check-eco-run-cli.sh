#!/bin/sh
# Command-line checks of `eco run` through the bootstrapped native eco (plans/eco-run-jit-09-cli.md,
# "Native command-line test"; invariant ExecHandOver).
#
#   usage: check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>
#
# ECO_RUN_CLI_ECO=<path> tests another eco (eco-quick). Every eco build here uses --optimize (plus
# --debug for DebugLog.elm), except the cases named dev-* (CLAUDE.md "Build modes"). The first case
# warms the package cache, so only it may print the download line.
#
# The cases that must see what eco hands over set ECO_RUN to spy.sh, which records its signal state,
# argv and open descriptors and then execs the real eco-run.
#
# A background job of a non-interactive shell starts with SIGINT and SIGQUIT ignored (POSIX), and eco
# passes that on, as a native executable would; so eco-replaced ends its job with SIGTERM: SIGINT
# cannot end such a job.
set -eu

ROOT=${1:?usage: check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>}
BUILD=${2:?usage: check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>}
ECO_RUN_BIN=${3:?usage: check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>}
ECO=${ECO_RUN_CLI_ECO:-${4:?usage: check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>}}
WORK="$BUILD/test/eco-run-cli"
ulimit -c 0

if [ ! -x "$ECO" ]; then
    echo "FAIL eco-run-cli/setup: no eco at $ECO (build it with a bootstrap, or set ECO_RUN_CLI_ECO)"
    exit 1
fi
if [ ! -x "$ECO_RUN_BIN" ]; then
    echo "FAIL eco-run-cli/setup: no eco-run at $ECO_RUN_BIN"
    exit 1
fi
unset ECO_RUN ECO_OPT_LEVEL ECO_SPLIT_CODEGEN ECO_PARALLEL_OPT || true
export ECO_RUN_CACHE=0   # cases below run uncached; cache-warm opts in (sub-plan 13)

rm -rf "$WORK"
mkdir -p "$WORK/src"
P="$WORK"
LOCAL="--local-package=eco/system=$ROOT/system-kernel"

failed=0
cases=0
# result <name> <xfail: 0|1> <ok: 0|1> <what was seen>
result() {
    name=$1; xfail=$2; ok=$3; seen=$4
    cases=$((cases + 1))
    if [ "$xfail" = 1 ]; then
        if [ "$ok" = 1 ]; then
            echo "FAIL eco-run-cli/$name: XPASS ($seen)"
            failed=$((failed + 1))
        else
            echo "XFAIL eco-run-cli/$name: $seen"
        fi
    elif [ "$ok" = 1 ]; then
        echo "PASS eco-run-cli/$name"
    else
        echo "FAIL eco-run-cli/$name: $seen"
        failed=$((failed + 1))
    fi
}

# stdout without the GC statistics block that builds with exit statistics print after the program
filt_out() { awk '/^=== GC Statistics ===$/ { exit } { buf[n++] = $0 }
  END { while (n > 0 && buf[n-1] == "") n--; for (i = 0; i < n; i++) print buf[i] }' "$1"; }
# stderr without the [gc-stats] and [caf-permanent] lines of such builds, and blank lines
filt_err() { grep -v -E '^\[(gc-stats|caf-permanent)\]' "$1" | grep -v '^$' || true; }
# runs "$@" in the project with stdout, stderr and status into $P/<tag>.{out,err,rc}
run() { tag=$1; shift; rc=0; ( cd "$P" && "$@" ) > "$P/$tag.out" 2> "$P/$tag.err" || rc=$?; echo $rc > "$P/$tag.rc"; }
rc_of() { cat "$P/$1.rc"; }

# ---- the project ----

cat > "$P/elm.json" <<'EOF'
{
    "type": "application",
    "source-directories": [ "src" ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": { "eco/system": "1.0.0", "elm/core": "1.0.5" },
        "indirect": {
            "elm/bytes": "1.0.8", "elm/file": "1.0.5", "elm/http": "2.0.0", "elm/json": "1.1.3",
            "elm/time": "1.0.0", "elm/url": "1.0.0", "elm/virtual-dom": "1.0.3"
        }
    },
    "test-dependencies": { "direct": {}, "indirect": {} }
}
EOF

cat > "$P/src/Hello.elm" <<'EOF'
module Hello exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine "hello" env.stdout)
EOF

cat > "$P/src/Args.elm" <<'EOF'
module Args exposing (main)

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.writeLine (String.join "\n" (List.map (\a -> "[" ++ a ++ "]") env.args)) env.stdout
                |> Task.andThen (\_ -> System.exitWithCodeTask (List.length env.args))
        )
EOF

cat > "$P/src/Cat.elm" <<'EOF'
module Cat exposing (main)

import Stream
import System
import Task


-- Copies stdin's lines to stdout until the input ends (elm/bytes is only an indirect dependency
-- here, so the stream types are left to inference).
copy input output =
    Stream.readLine input
        |> Task.andThen (\line -> Stream.writeLine line output)
        |> Task.andThen (\_ -> copy input output)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            copy env.stdin env.stdout
                |> Task.onError (\_ -> Task.succeed ())
        )
EOF

cat > "$P/src/Sleep.elm" <<'EOF'
module Sleep exposing (main)

import Process
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Process.sleep 60000 |> Task.andThen (\_ -> System.exitWithCodeTask 0))
EOF

cat > "$P/src/DebugLog.elm" <<'EOF'
module DebugLog exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                _ =
                    Debug.log "debug-log" 1
            in
            Stream.logLine "hello" env.stdout
        )
EOF

cat > "$P/src/Broken.elm" <<'EOF'
module Broken exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine 1 env.stdout)
EOF

# spy.sh records its signal state, then hands over to spy.py, which records its argv and open
# descriptors and execs the real eco-run. The shell's own script descriptor is close-on-exec, so
# after `exec python3` the descriptors left are exactly those eco handed over.
# The state is read with builtins only, before the spy has forked anything: a forked reader (grep)
# races dash, which blocks every signal around its vfork and unblocks them only once the child has
# exec'd, so under load the reader saw SigBlk fffffffe7ffbfeff, dash's own mask, not eco's
# (plans/incremental-front-end-03-order-free-output.md, "B7 and B8 as built").
cat > "$P/spy.sh" <<EOF
#!/bin/sh
while read -r key value; do
    case \$key in SigBlk:|SigIgn:) echo "\$key \$value" ;; esac
done < /proc/\$\$/status > "\$SPY_OUT.sig"
exec python3 -I "$P/spy.py" "\$@"
EOF
cat > "$P/spy.py" <<EOF
import os, sys
out = os.environ["SPY_OUT"]
with open(out, "w") as f:
    f.write("\n".join(sys.argv) + "\n")
fds = []
for name in os.listdir("/proc/self/fd"):
    try:
        os.readlink("/proc/self/fd/" + name)
        fds.append(int(name))
    except OSError:
        pass
with open(out + ".fd", "w") as f:
    f.write(" ".join(str(n) for n in sorted(fds)) + "\n")
os.execv("$ECO_RUN_BIN", ["$ECO_RUN_BIN"] + sys.argv[1:])
EOF
chmod +x "$P/spy.sh"
SPY="$P/spy.sh"

# the version folder under eco-stuff, after the first build
stuff_version() { ls "$P/eco-stuff" | head -n 1; }

# ---- cases ----

# warm: the first build fills the package cache; its stderr may hold the download line. A failed
# download (a GitHub 5xx or a cut-off zipball) is retried once: the network is not under test.
run warm "$ECO" run --optimize "$LOCAL" src/Hello.elm
if [ "$(rc_of warm)" != 0 ] && grep -q 'PROBLEM DOWNLOADING PACKAGE' "$P/warm.err"; then
    run warm "$ECO" run --optimize "$LOCAL" src/Hello.elm
fi
out=$(filt_out "$P/warm.out")
[ "$(rc_of warm)" = 0 ] && [ "$out" = hello ] \
    && result warm 0 1 "" || result warm 0 0 "rc $(rc_of warm); stdout '$out'; stderr $(head -c 400 "$P/warm.err")"
V=$(stuff_version)

# cache-warm: eco run's object cache (sub-plan 13). Run 1's linked lines all say miss; run 2, or a
# third run if run 1's stores were dropped at exit, is settled: every linked line says hit
# (speculative misses of units Hello never calls are allowed).
linked_reasons() { awk -F'\t' '$1 == "linked" { print $6 }' "$1" | sort -u | tr '\n' ' '; }
ok=1; seen=""
for n in 1 2 3; do
    rm -f "$P/cw$n.tsv"
    run cache-warm$n env -u ECO_RUN_CACHE ECO_RUN_CACHE_REPORT="$P/cw$n.tsv" \
        "$ECO" run --optimize "$LOCAL" src/Hello.elm
    [ "$(rc_of cache-warm$n)" = 0 ] && [ "$(filt_out "$P/cache-warm$n.out")" = hello ] \
        || { ok=0; seen="$seen run $n: rc $(rc_of cache-warm$n);"; }
done
[ "$(linked_reasons "$P/cw1.tsv")" = "miss " ] || { ok=0; seen="$seen run 1 linked: $(linked_reasons "$P/cw1.tsv");"; }
if [ "$(linked_reasons "$P/cw2.tsv")" != "hit " ] && [ "$(linked_reasons "$P/cw3.tsv")" != "hit " ]; then
    ok=0; seen="$seen not settled: $(linked_reasons "$P/cw2.tsv") / $(linked_reasons "$P/cw3.tsv");"
fi
ls -d "$P"/eco-stuff/*/jit-cache/v1 > /dev/null 2>&1 || { ok=0; seen="$seen no eco-stuff/*/jit-cache/v1;"; }
result cache-warm 0 $ok "$seen"

run hello "$ECO" run --optimize "$LOCAL" src/Hello.elm
out=$(filt_out "$P/hello.out"); err=$(filt_err "$P/hello.err")
[ "$(rc_of hello)" = 0 ] && [ "$out" = hello ] && [ -z "$err" ] \
    && result hello 0 1 "" || result hello 0 0 "rc $(rc_of hello); stdout '$out'; stderr '$err'"

# delete-input: eco-run deleted the hand-off file after reading it.
left=$(ls "$P/eco-stuff/$V/build/" 2>/dev/null | grep -c -E '^eco-run-Hello-.*\.mlir$' || true)
[ "$left" = 0 ] && result delete-input 0 1 "" || result delete-input 0 0 "$left hand-off files left"

run dev-hello "$ECO" run "$LOCAL" src/Hello.elm
out=$(filt_out "$P/dev-hello.out")
[ "$(rc_of dev-hello)" = 0 ] && [ "$out" = hello ] && [ -d "$P/eco-stuff/$V/dev" ] \
    && result dev-hello 0 1 "" || result dev-hello 0 0 "rc $(rc_of dev-hello); stdout '$out'"

run guest-args "$ECO" run --optimize "$LOCAL" src/Args.elm -- a --optimize -- "" -O3
out=$(filt_out "$P/guest-args.out")
want=$(printf '[src/Args.elm]\n[a]\n[--optimize]\n[--]\n[]\n[-O3]')
[ "$(rc_of guest-args)" = 6 ] && [ "$out" = "$want" ] \
    && result guest-args 0 1 "" || result guest-args 0 0 "rc $(rc_of guest-args); stdout '$out'"

run exit-status "$ECO" run --optimize "$LOCAL" src/Args.elm
[ "$(rc_of exit-status)" = 1 ] && result exit-status 0 1 "" || result exit-status 0 0 "rc $(rc_of exit-status)"

rc=0; ( cd "$P" && printf 'x\ny\n' | "$ECO" run --optimize "$LOCAL" src/Cat.elm ) > "$P/stdin.out" 2> "$P/stdin.err" || rc=$?
out=$(filt_out "$P/stdin.out")
[ "$rc" = 0 ] && [ "$out" = "$(printf 'x\ny')" ] \
    && result stdin 0 1 "" || result stdin 0 0 "rc $rc; stdout '$out'"

rc=0; ( cd "$P" && "$ECO" run --optimize "$LOCAL" src/Hello.elm | cat ) > "$P/pipe.out" 2> "$P/pipe.err" || rc=$?
if grep -q -E 'Compiling|Success|Registry:' "$P/pipe.out" "$P/pipe.err"; then
    result stdout-pipe 0 0 "eco printed progress: $(grep -E 'Compiling|Success|Registry:' "$P/pipe.out" "$P/pipe.err" | head -n 2)"
elif [ "$(filt_out "$P/pipe.out")" = hello ]; then
    result stdout-pipe 0 1 ""
else
    result stdout-pipe 0 0 "stdout '$(cat "$P/pipe.out")'"
fi

rm -f "$P/spy-ce"*
run compile-error env ECO_RUN="$SPY" SPY_OUT="$P/spy-ce" "$ECO" run --optimize "$LOCAL" src/Broken.elm
[ "$(rc_of compile-error)" = 1 ] && grep -q 'TYPE MISMATCH' "$P/compile-error.err" && [ ! -e "$P/spy-ce" ] \
    && result compile-error 0 1 "" || result compile-error 0 0 "rc $(rc_of compile-error); spy ran: $([ -e "$P/spy-ce" ] && echo yes || echo no)"

rm -f "$P/spy-dr"*
run debug-refused env ECO_RUN="$SPY" SPY_OUT="$P/spy-dr" "$ECO" run --optimize "$LOCAL" src/DebugLog.elm
[ "$(rc_of debug-refused)" = 1 ] && grep -q 'DEBUG REMNANTS' "$P/debug-refused.err" && [ ! -e "$P/spy-dr" ] \
    && result debug-refused 0 1 "" || result debug-refused 0 0 "rc $(rc_of debug-refused)"

run debug-allowed "$ECO" run --optimize --debug "$LOCAL" src/DebugLog.elm
[ "$(rc_of debug-allowed)" = 0 ] && grep -q 'debug-log' "$P/debug-allowed.err" \
    && result debug-allowed 0 1 "" || result debug-allowed 0 0 "rc $(rc_of debug-allowed); stderr $(head -c 300 "$P/debug-allowed.err")"
run dev-debug "$ECO" run "$LOCAL" src/DebugLog.elm
[ "$(rc_of dev-debug)" = 0 ] && grep -q 'debug-log' "$P/dev-debug.err" \
    && result dev-debug 0 1 "" || result dev-debug 0 0 "rc $(rc_of dev-debug)"

# argv-contract: exactly what eco hands to eco-run. An optimized-mode build at the mode's default
# level hands --optimize, not -O2 (SYS_010; plans/eco-run-tiering-10-switch-on.md): eco-run then
# starts every unit at -O0 and lowers hot units again at -O2, or lowers every unit at -O2 when
# tiering is off.
rm -f "$P/spy-ac"*
run argv-contract env ECO_RUN="$SPY" SPY_OUT="$P/spy-ac" "$ECO" run --optimize "$LOCAL" src/Args.elm -- z
want=$(printf '%s\n' "$P/spy.py" --optimize --program-name=src/Args.elm "--cache-dir=$P/eco-stuff/$V/jit-cache" --delete-input)
got=$(head -n 5 "$P/spy-ac" 2>/dev/null || true)
mlir=$(sed -n 6p "$P/spy-ac" 2>/dev/null || true)
tail2=$(sed -n '7,$p' "$P/spy-ac" 2>/dev/null || true)
if [ "$got" = "$want" ] && echo "$mlir" | grep -q -E "^$P/eco-stuff/$V/build/eco-run-Args-[0-9]+\.mlir\$" \
    && [ "$tail2" = "$(printf -- '--\nz')" ]; then
    result argv-contract 0 1 ""
else
    result argv-contract 0 0 "argv: $(tr '\n' ' ' < "$P/spy-ac" 2>/dev/null || echo none)"
fi

rm -f "$P/spy-nc"*
run no-cache-argv env ECO_RUN="$SPY" SPY_OUT="$P/spy-nc" "$ECO" run --optimize --no-cache "$LOCAL" src/Args.elm
if grep -q -x -- '--no-cache' "$P/spy-nc" 2>/dev/null && ! grep -q -- '--cache-dir=' "$P/spy-nc"; then
    result no-cache-argv 0 1 ""
else
    result no-cache-argv 0 0 "argv: $(tr '\n' ' ' < "$P/spy-nc" 2>/dev/null || echo none)"
fi

# dev-argv: a dev-mode build at the mode's default level hands over no level option at all (user
# ruling U8): eco-run's own default is dev mode, which starts every unit at -O0 and lowers hot
# units again at -O2, or lowers every unit at -O0 when tiering is off. Neither -O0 (which would
# never tier) nor --optimize (which is -O2 when tiering is off) may be sent.
rm -f "$P/spy-dv"*
run dev-argv env ECO_RUN="$SPY" SPY_OUT="$P/spy-dv" "$ECO" run "$LOCAL" src/Args.elm
if [ "$(sed -n 2p "$P/spy-dv" 2>/dev/null)" = --program-name=src/Args.elm ] \
    && ! grep -q -x -E -- '-O[0-3]|--optimize' "$P/spy-dv" \
    && grep -q -x -- "--cache-dir=$P/eco-stuff/$V/dev/jit-cache" "$P/spy-dv" \
    && grep -q -E "^$P/eco-stuff/$V/dev/build/eco-run-Args-[0-9]+\.mlir\$" "$P/spy-dv"; then
    result dev-argv 0 1 ""
else
    result dev-argv 0 0 "argv: $(tr '\n' ' ' < "$P/spy-dv" 2>/dev/null || echo none)"
fi

# dev-explicit-level: any other level of a dev-mode build is handed over as -O<n>, which eco-run
# does not tier by itself.
rm -f "$P/spy-d1"
run dev-explicit-level env ECO_RUN="$SPY" SPY_OUT="$P/spy-d1" "$ECO" run -O1 "$LOCAL" src/Args.elm
if [ "$(sed -n 2p "$P/spy-d1" 2>/dev/null)" = -O1 ]; then
    result dev-explicit-level 0 1 ""
else
    result dev-explicit-level 0 0 "argv: $(tr '\n' ' ' < "$P/spy-d1" 2>/dev/null || echo none)"
fi

# opt-explicit-O2: the settings merge the mode's default with the flags, so --optimize -O2 cannot
# be told from --optimize: it hands --optimize too (a documented limit; ECO_RUN_TIER=off gives -O2
# for every unit).
rm -f "$P/spy-o2"
run opt-explicit-O2 env ECO_RUN="$SPY" SPY_OUT="$P/spy-o2" "$ECO" run --optimize -O2 "$LOCAL" src/Args.elm
if [ "$(sed -n 2p "$P/spy-o2" 2>/dev/null)" = --optimize ] && ! grep -q -x -- '-O2' "$P/spy-o2" 2>/dev/null; then
    result opt-explicit-O2 0 1 ""
else
    result opt-explicit-O2 0 0 "argv: $(tr '\n' ' ' < "$P/spy-o2" 2>/dev/null || echo none)"
fi

rm -f "$P/spy-sp"*
run settings-env env ECO_RUN="$SPY" SPY_OUT="$P/spy-sp1" ECO_OPT_LEVEL=1 "$ECO" run --optimize "$LOCAL" src/Args.elm
run settings-flag env ECO_RUN="$SPY" SPY_OUT="$P/spy-sp2" ECO_OPT_LEVEL=1 "$ECO" run --optimize -O3 "$LOCAL" src/Args.elm
if grep -q -x -- '-O1' "$P/spy-sp1" 2>/dev/null && grep -q -x -- '-O3' "$P/spy-sp2" 2>/dev/null; then
    result settings-precedence 0 1 ""
else
    result settings-precedence 0 0 "env: $(sed -n 2p "$P/spy-sp1" 2>/dev/null); flag: $(sed -n 2p "$P/spy-sp2" 2>/dev/null)"
fi

rm -f "$P/spy-si"*
run split-ignored env ECO_RUN="$SPY" SPY_OUT="$P/spy-si" ECO_SPLIT_CODEGEN=4 "$ECO" run --optimize \
    --parallel-opt=dev --split-codegen=8 "$LOCAL" src/Args.elm
if [ "$(rc_of split-ignored)" = 1 ] && [ -s "$P/spy-si" ] \
    && ! grep -q -E '^--(split|parallel-opt|jit-threads|eager|speculate)' "$P/spy-si"; then
    result split-ignored 0 1 ""
else
    result split-ignored 0 0 "rc $(rc_of split-ignored); argv: $(tr '\n' ' ' < "$P/spy-si" 2>/dev/null || echo none)"
fi

# handover-state: eco's SIGPIPE ignore is undone, nothing else of the signal state changed, and
# no descriptor of eco's own passes to eco-run: the spy sees exactly the descriptors a plain child
# of this script has (0-2, plus any the caller left open without close-on-exec, which an
# executable started the same way would get too, e.g. a build tool's jobserver pipe). glibc's
# internal signals 32 and 33 (SIGCANCEL, SIGSETXID) are not compared: glibc installs its own
# handler for them at start-up, which the exec resets, so an ignore inherited from the caller
# does not survive any glibc program.
rm -f "$P/spy-hs"*
base=$(sh -c 'grep -E "^Sig(Blk|Ign):" /proc/$$/status')
base_fds=$(python3 -I -c '
import os
fds = []
for name in os.listdir("/proc/self/fd"):
    try:
        os.readlink("/proc/self/fd/" + name)
        fds.append(int(name))
    except OSError:
        pass
print(" ".join(str(n) for n in sorted(fds)))')
# a SigIgn mask without signals 32 and 33, as 16 hex digits
no_glibc() { printf '%016x' $(( 0x$1 & ~0x180000000 )); }
run handover-state env ECO_RUN="$SPY" SPY_OUT="$P/spy-hs" "$ECO" run --optimize "$LOCAL" src/Hello.elm
blk=$(awk '/^SigBlk:/ { print $2 }' "$P/spy-hs.sig" 2>/dev/null || true)
ign=$(awk '/^SigIgn:/ { print $2 }' "$P/spy-hs.sig" 2>/dev/null || true)
base_ign=$(echo "$base" | awk '/^SigIgn:/ { print $2 }')
fds=$(cat "$P/spy-hs.fd" 2>/dev/null || true)
if [ "$blk" = 0000000000000000 ] && [ -n "$ign" ] && [ "$(no_glibc "$ign")" = "$(no_glibc "$base_ign")" ] \
    && [ "$fds" = "$base_fds" ]; then
    result handover-state 0 1 ""
else
    result handover-state 0 0 "SigBlk '$blk'; SigIgn '$ign' (baseline '$base_ign'); fds '$fds' (baseline '$base_fds')"
fi

# stale-cleanup: a hand-off file of the same root older than a day goes, a fresh one stays.
B="$P/eco-stuff/$V/build"
touch -d '2 days ago' "$B/eco-run-Hello-1.mlir"
touch "$B/eco-run-Hello-2.mlir"
run stale "$ECO" run --optimize "$LOCAL" src/Hello.elm
if [ ! -e "$B/eco-run-Hello-1.mlir" ] && [ -e "$B/eco-run-Hello-2.mlir" ]; then
    result stale-cleanup 0 1 ""
else
    result stale-cleanup 0 0 "old: $([ -e "$B/eco-run-Hello-1.mlir" ] && echo kept || echo removed); fresh: $([ -e "$B/eco-run-Hello-2.mlir" ] && echo kept || echo removed)"
fi
rm -f "$B/eco-run-Hello-2.mlir"

run not-found env ECO_RUN=/nonexistent/eco-run "$ECO" run --optimize "$LOCAL" src/Hello.elm
kept=$(ls "$B" | grep -E '^eco-run-Hello-[0-9]+\.mlir$' | head -n 1 || true)
if [ "$(rc_of not-found)" = 1 ] && grep -q 'CANNOT RUN' "$P/not-found.err" && grep -q 'ECO_RUN' "$P/not-found.err" \
    && grep -q '/nonexistent/eco-run' "$P/not-found.err" && [ -n "$kept" ] && grep -q "$kept" "$P/not-found.err"; then
    result not-found 0 1 ""
else
    result not-found 0 0 "rc $(rc_of not-found); kept '$kept'; stderr $(head -c 400 "$P/not-found.err")"
fi
rm -f "$B"/eco-run-Hello-*.mlir

printf '#!/bin/sh\necho "eco-run: boom" >&2\nexit 125\n' > "$P/boom.sh"
chmod +x "$P/boom.sh"
run eco-run-failure env ECO_RUN="$P/boom.sh" "$ECO" run --optimize "$LOCAL" src/Hello.elm
if [ "$(rc_of eco-run-failure)" = 125 ] && [ "$(cat "$P/eco-run-failure.err")" = "eco-run: boom" ]; then
    result eco-run-failure 0 1 ""
else
    result eco-run-failure 0 0 "rc $(rc_of eco-run-failure); stderr '$(cat "$P/eco-run-failure.err")'"
fi

# eco-replaced: the pid of `eco run` becomes eco-run's, with no child.
( cd "$P" && exec "$ECO" run --optimize "$LOCAL" src/Sleep.elm ) > "$P/sleep.out" 2> "$P/sleep.err" &
pid=$!
exe=""
i=0
while [ $i -lt 300 ]; do
    exe=$(readlink "/proc/$pid/exe" 2>/dev/null || true)
    case "$exe" in */eco-run) break ;; esac
    sleep 0.1
    i=$((i + 1))
done
children=$(ps -o pid= --ppid "$pid" 2>/dev/null | tr -d ' ' || true)
kill -TERM "$pid" 2>/dev/null || true
rc=0; wait "$pid" || rc=$?
case "$exe" in
    */eco-run)
        if [ -z "$children" ] && [ "$rc" = 143 ]; then
            result eco-replaced 0 1 ""
        else
            result eco-replaced 0 0 "children '$children'; status $rc"
        fi ;;
    *) result eco-replaced 0 0 "pid $pid never became eco-run (exe '$exe'); status $rc" ;;
esac

echo "eco-run-cli: $cases cases, $failed failed"
[ "$failed" = 0 ]
