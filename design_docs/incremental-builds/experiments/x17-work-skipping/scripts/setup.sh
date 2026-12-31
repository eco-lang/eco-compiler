#!/bin/bash
# setup.sh <P> <source dir to copy>: make a private compiler workspace P.
#   P/src     your copy of a compiler source tree (edit this, never /work/compiler/src)
#   P/cbuild  where P/src is compiled to a native compiler (build.sh)
#   P/wl      where your compiler compiles the frozen workload (run.sh)
#   P/bin P/log P/stuff
. /work/local-dev/incremental-dev/env.sh
P=${1:?P}; S=${2:?source dir}
mkdir -p $P/cbuild $P/wl $P/bin $P/log
[ -e $P/src ] || cp -a $S $P/src
cp $K/cbuild/elm.json $P/cbuild/; ln -sfn $P/src $P/cbuild/src; ln -sfn $R/eco-kernel/src $P/cbuild/src-kernel; ln -sfn $R/build/compiler/version $P/cbuild/version
cp $K/workload/elm.json $P/wl/; cp -a $K/workload/version $P/wl/version 2>/dev/null; ln -sfn $R/eco-kernel/src $P/wl/src-kernel
echo "workspace $P ready"
