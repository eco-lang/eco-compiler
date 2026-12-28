#!/bin/bash
# wait.sh FILE... : wait (max 172 s) until all files exist, or a log shows an error
for i in $(seq 1 34); do ok=1; for f in "$@"; do [ -e "$f" ] || ok=0; done; [ $ok = 1 ] && break; grep -q "^-- " /tmp/fix/e/mk-*.log 2>/dev/null && break; sleep 5; done
ls -la "$@" 2>&1; grep -l "^-- " /tmp/fix/e/mk-*.log
