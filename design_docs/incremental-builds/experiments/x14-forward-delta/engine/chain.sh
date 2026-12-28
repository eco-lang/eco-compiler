#!/bin/bash
# chain.sh NAME b0 b1 b2 ... : one store, built from b0, taken through the builds in turn; after each step compared with a clean store of that build
cd /tmp/ic/scale/engine; export PRECISE=1; N=$1; shift; ST=../stores/chain-$N; cp ../stores/precise/$1 $ST; : > $ST.free; prev=$1; shift
for b in "$@"; do unset DECL; for e in $prev $b; do P=/work/test/incremental/edits/$e.patch; [ -e $P ] || P=../edits/$e.patch; [ -e $P ] && timeout 5 grep -qE '^[+-](type [A-Z]|    [|=] [A-Z][A-Za-z]*( |$))' $P && export DECL=1; done
 COMMIT=1 timeout 100 ./engine replay $ST $prev $b > ../logs/chain-step.log 2>&1 || { tail -3 ../logs/chain-step.log; }
 timeout 5 grep -h "COMMIT" ../logs/chain-step.log; timeout 5 grep -h "MISSED units" ../logs/chain-step.log | cut -c1-75; timeout 5 grep -h "STORE AFTER" ../logs/chain-step.log | cut -c1-120
 timeout 100 ./engine same $ST ../stores/precise/$b; prev=$b; done
