import subprocess,glob,re,os,collections
from concurrent.futures import ThreadPoolExecutor
B='/tmp/fix/d/tree/build-native/runtime/src/codegen/ecoc-1'
P=sorted(glob.glob('/tmp/fix/e2e/cur/*/o.mlir'))
def one(p):
    r={}
    for c in ('','47,48,49u,50,55,56'):
        e=dict(os.environ,ECO_CURES=c,ECO_LIST_TEMPLATE_DEBUG='1',ECO_CAPHOIST_PLAN_STATS='1')
        o=subprocess.run([B,p,'-emit=unit-plan'],env=e,capture_output=True,text=True,stdin=subprocess.DEVNULL); t=o.stdout+o.stderr
        g=lambda x:sum(map(int,re.findall(x,t)))
        r[c]=(g(r'unwind rewritten=(\d+)'),g(r'another type=(\d+)'),g(r'pairs\)=(\d+)'),g(r'value_eq_leaf=(\d)'),len(re.findall(r'(?m)^unit \d',t)),len(re.findall(r'(?m)^unit .*: __closure_sat',t)),g(r' covered=(\d+)'))
    return r
with ThreadPoolExecutor(4) as ex: R=list(ex.map(one,P))
N=('unwind-rewritten','callees with mismatch','mismatch pairs','veq leaf','units','sat entries','covered')
for i,n in enumerate(N):
    a=[r[''][i] for r in R]; b=[r['47,48,49u,50,55,56'][i] for r in R]
    print(f'{n}: total {sum(a)} -> {sum(b)}; programs with any {sum(x>0 for x in a)} -> {sum(x>0 for x in b)}; programs where it differs {sum(x!=y for x,y in zip(a,b))}')
