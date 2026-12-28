# usage: ops.sh CASE  -> runs/CASE-{base,clean}.ops : text MLIR
cd /tmp/rel/opt; bash txt.sh $1
for k in base clean; do timeout 60 /opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect --mlir-print-op-generic runs/$1-$k.txt.mlir > runs/$1-$k.ops; done
