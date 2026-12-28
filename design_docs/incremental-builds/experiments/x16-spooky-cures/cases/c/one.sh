# one.sh NAME FILE:cases... : wait for the build, then cases, case programs, test programs; one variant at a time
cd /tmp/fix; n=$1; shift
while [ ! -f v/$n/eco ] || pgrep -f "mk.sh $n\$" >/dev/null; do sleep 5; done
exec 9>c/one.lock; flock 9
export ECO=/tmp/fix/v/$n/eco; : > c/$n.cases
for x in "$@"; do python3 h.py ${x%%:*} c/out-$n $(echo ${x#*:} | tr , ' ') >> c/$n.cases 2>&1 9>&-; done
python3 c/runcases.py $n > c/$n.rc 2>&1 9>&-
python3 e2e.py $n --jobs 3 > c/$n.e2e 2>&1 9>&-
