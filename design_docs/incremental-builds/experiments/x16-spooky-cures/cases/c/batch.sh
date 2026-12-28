# batch.sh NAME CASEFILE:case,case ... ; then e2e and self
cd /tmp/fix; n=$1; shift
while [ ! -f v/$n/eco ] || pgrep -f "mk.sh $n\$" >/dev/null; do sleep 5; done
export ECO=/tmp/fix/v/$n/eco
: > c/$n.cases
for x in "$@"; do python3 h.py ${x%%:*} c/out-$n $(echo ${x#*:} | tr , ' ') >> c/$n.cases 2>&1; done
python3 e2e.py $n --jobs 3 > c/$n.e2e 2>&1
python3 self.py $n > c/$n.self 2>&1
echo done >> c/$n.self
