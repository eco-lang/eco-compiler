cd /tmp/ic/scale/engine; export PRECISE=1
one(){ e=$1; unset DECL; P=/work/test/incremental/edits/$e.patch; [ -e $P ] || P=../edits/$e.patch; timeout 5 grep -qE '^[+-](type [A-Z]|    [|=] [A-Z][A-Za-z]*( |$))' $P && export DECL=1; timeout 60 ./cutoff base $e; timeout 60 ./cutoff $e base; }
export -f one; ls ../dumps | grep -v '^base$' | timeout 170 xargs -P 4 -I{} bash -c 'one {}' > ../logs/cutoff.tsv
