cd /tmp/fix/c; for n in "$@"; do while [ ! -f ../v/$n/eco ]; do sleep 5; done; python3 runcases.py $n > $n.rc 2>&1; done
