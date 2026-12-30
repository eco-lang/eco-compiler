"""census.py ECO TAG: compile the 764 test programs with inline.report, keep the report lines"""
import sys,os,re,glob,subprocess,shutil,json
from concurrent.futures import ThreadPoolExecutor
eco,tag=sys.argv[1:3]; R=f'/tmp/fix/a/census/{tag}'
F=[(d,f) for d in ('elm','elm-core') for f in sorted(glob.glob(f'/work/test/{d}/src/*Test.elm'))]
def one(x):
    d,f=x; m=os.path.basename(f)[:-4]; w=f'{R}/{d}-{m}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy(f'/work/test/{d}/elm.json',w); shutil.copy(f,w+'/src')
    for y in glob.glob(f'/work/test/{d}/src/**/*.elm',recursive=True):
        r=os.path.relpath(y,f'/work/test/{d}/src')
        if not r.endswith('Test.elm'): os.makedirs(os.path.dirname(f'{w}/src/{r}'),exist_ok=True); shutil.copy(y,f'{w}/src/{r}')
    open(w+'/cfg.json','w').write('{"inline":{"report":true}}')
    r=subprocess.run([eco,'make','--optimize','--debug','--config','cfg.json','--output=o.mlir',f'src/{m}.elm'],cwd=w,env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'),stdin=subprocess.DEVNULL,capture_output=True)
    t=(r.stdout+b'\n'+r.stderr).decode(errors='replace').replace('\r','\n'); open(w+'/rep.txt','w').write('\n'.join(l for l in t.split('\n') if re.match('DUMP|erase-w|nullable-m|tagged-u|repr-meets',l)))
    return f,r.returncode
with ThreadPoolExecutor(3) as ex: L=list(ex.map(one,F))
print(tag,len(L),'failed',sum(1 for x in L if x[1]))
