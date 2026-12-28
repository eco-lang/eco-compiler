#!/bin/bash
# wait2.sh FILE...: return when one of the files is newly filled (remembered in .seen)
touch /tmp/fix/b/.seen
for i in $(seq 1 34); do for f in "$@"; do if [ -s "/tmp/fix/b/$f" ] && ! grep -qx "$f" /tmp/fix/b/.seen; then echo "$f" >> /tmp/fix/b/.seen; echo "ready: $f"; tail -n 20 "/tmp/fix/b/$f"; exit 0; fi; done; sleep 5; done; echo "not yet; queue $(pgrep -fc 'flock /tmp/fix/heavy')"
