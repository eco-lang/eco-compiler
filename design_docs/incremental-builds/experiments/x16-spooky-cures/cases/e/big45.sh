ulimit -c 0; export ECO_HOME=/tmp/fix/eco-home; T=/tmp/ic/tree; mkdir -p /tmp/fix/e/big; cd /tmp/fix/e/big
cp /tmp/ic/base/project/elm.json .; [ -e src ] || cp -r $T/compiler/src src; [ -e version ] || cp -r /tmp/ic/proj/version version; ln -sfn $T/eco-kernel/src src-kernel
/tmp/fix/e/eco45 make --optimize --stats --kernel-package eco/compiler --local-package eco/kernel=$T/eco-kernel --local-package eco/system=$T/system-kernel --output=/tmp/fix/e/big/o.mlir src/Terminal/Main.elm > /tmp/fix/e/big45.log 2>&1
cmp o.mlir /tmp/ic/base/cold.mlir && echo same-output >> /tmp/fix/e/big45.log
echo finished >> /tmp/fix/e/big45.log
