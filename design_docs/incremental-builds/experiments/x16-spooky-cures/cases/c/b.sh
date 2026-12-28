cd /tmp/fix
for n in c-r40 c-r19 c-r76 c-r19b; do ./mk.sh $n || echo "FAILED $n"; done
