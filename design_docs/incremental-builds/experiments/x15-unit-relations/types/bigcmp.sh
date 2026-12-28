for t in x12-e4 r3 x13-e4 x13-e5 nl-e5 r2 nl-e4; do echo "== $t"; timeout 100 python3 /tmp/rel/types/fragcmp.py /tmp/ic/scale/dumps/base/out.mlir /tmp/ic/scale/dumps/$t/out.mlir; done
