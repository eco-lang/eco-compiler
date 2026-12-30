#!/bin/bash
ulimit -c 0
# selfdump.sh VARIANT: compile the compiler with a dumping variant, keep the DUMP rows
V=/tmp/fix/v/$1; T=/tmp/ic/tree; export ECO_HOME=/tmp/fix/eco-home; mkdir -p $V
[ -d $V/dumpp ] || cp -a /tmp/ic/base/project $V/dumpp
echo '{ "names": { "unitCache": "off", "specState": "off" }, "inline": { "report": true } }' > /tmp/fix/a/dumpcfg.json
cd $V/dumpp; mv eco-stuff eco-stuff-warm 2>/dev/null
flock /tmp/fix/heavy.lock $V/eco make --optimize --kernel-package eco/compiler --local-package eco/kernel=$T/eco-kernel --local-package eco/system=$T/system-kernel --config /tmp/fix/a/dumpcfg.json --output=$V/dump.mlir src/Terminal/Main.elm < /dev/null > $V/dump.log 2>&1; echo "exit $?"; grep -c '^DUMP' $V/dump.log
