"""lit.py CURES [pattern]: run the RUN lines of a copy of test/codegen/*.mlir with my ecoc; print failures."""
import sys,os,re,glob,subprocess
from concurrent.futures import ThreadPoolExecutor
cures=sys.argv[1]; pat=sys.argv[2] if len(sys.argv)>2 else ''
E=os.environ.get('ECOC','/tmp/fix/d/tree/build-native/runtime/src/codegen/ecoc'); T='/tmp/fix/d/tree/test/codegen'
def one(f):
    s=open(f).read(); bad=[]
    env=dict(os.environ,ECO_CURES=cures)
    if cures=='none': env.pop('ECO_CURES')
    for l in re.findall(r'(?m)^// RUN: (.*)$',s):
        c=l.replace('%ecoc',E).replace('%FileCheck','/usr/bin/FileCheck-14').replace('%s',f).replace('%t','/tmp/fix/d/lit-tmp/'+os.path.basename(f))
        c=re.sub(r'\bnot (--status=\d+|--crash)?','/opt/llvm-mlir/bin/not ' if os.path.exists('/opt/llvm-mlir/bin/not') else r'/tmp/fix/d/not.sh \1 ',c)
        try: r=subprocess.run(['bash','-c',c],cwd='/tmp/fix/d/lit-tmp',env=env,capture_output=True,timeout=120,stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired: bad.append((c,'TIMEOUT')); continue
        if r.returncode: bad.append((c,(r.stdout+r.stderr).decode(errors='replace')[:700]))
    return f,bad
F=[f for f in sorted(glob.glob(T+'/*.mlir')) if pat in f]
os.makedirs('/tmp/fix/d/lit-tmp',exist_ok=True)
with ThreadPoolExecutor(4) as ex: R=list(ex.map(one,F))
b=[(f,x) for f,x in R if x]
print(f'{len(F)} files, failing: {len(b)}'); 
for f,x in b: print('FAIL',os.path.basename(f)); (os.environ.get('V') and [print('   ',c,'\n',o) for c,o in x])
