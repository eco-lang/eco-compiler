cd /tmp/fix; for n in "$@"; do while [ ! -f v/$n/eco ]; do sleep 5; done; python3 self.py $n > c/$n.self 2>&1; done
