cd /tmp/rel/opt; export ECO_HOME=$PWD/eco-home; echo '{"names":{"bundle":false},"inline":{"postMonoThreshold":25}}' > runs/txt.json
for k in base clean; do (cd cases/$1-$k && timeout 60 /tmp/ic/bin/eco-cur make --optimize --config ../../runs/txt.json --output=../../runs/$1-$k.txt.mlir src/A.elm >/dev/null 2>&1); done
