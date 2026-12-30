#!/bin/bash
# wait.sh FILE...: return when one of the files has content (or after 170 s)
for i in $(seq 1 34); do for f in "$@"; do [ -s "$f" ] && { echo "ready: $f"; tail -n 30 "$f"; exit 0; }; done; sleep 5; done; echo "not yet; jobs in the queue: $(pgrep -fc 'flock /tmp/fix/heavy')"
