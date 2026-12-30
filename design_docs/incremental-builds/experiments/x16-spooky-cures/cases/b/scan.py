"""scan.py ECO TAG [every]: compile every test program with ECO and the statistics settings (no run); keep the interesting lines in scan-TAG.json"""
import sys,os,re,json,subprocess,shutil,glob
from concurrent.futures import ThreadPoolExecutor
eco,tag=sys.argv[1:3]; every=int(sys.argv[3]) if len(sys.argv)>3 else 1
R=f'/tmp/fix/b/scan/{tag}'; os.makedirs(R,exist_ok=True)
json.dump({'mono':{'stagingReport':True,'lss':{'report':True,'census':True}}},open(f'/tmp/fix/b/scan/cfg.json','w'))
F=[(d,f) for d in ('elm','elm-core') for f in sorted(glob.glob(f'/work/test/{d}/src/*Test.elm'))][::every]
def one(x):
    d,f=x; m=os.path.basename(f)[:-4]; w=f'{R}/{d}-{m}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy(f'/work/test/{d}/elm.json',w); shutil.copy(f,w+'/src')
    for y in glob.glob(f'/work/test/{d}/src/**/*.elm',recursive=True):
        r=os.path.relpath(y,f'/work/test/{d}/src')
        if not r.endswith('Test.elm'): os.makedirs(os.path.dirname(f'{w}/src/{r}'),exist_ok=True); shutil.copy(y,f'{w}/src/{r}')
    try: r=subprocess.run([eco,'make','--optimize','--debug','--stats','--config','/tmp/fix/b/scan/cfg.json','--output=o.mlir',f'src/{m}.elm'],cwd=w,env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'),stdin=subprocess.DEVNULL,capture_output=True,timeout=100)
    except subprocess.TimeoutExpired: return m,'TIMEOUT'
    t=(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n')
    return m,'\n'.join(l for l in t.split('\n') if re.match(r'\s*(muTie|lss globalopt|NAMES|sites|gencall|staging|\[)',l) or 'disagree' in l.lower())
with ThreadPoolExecutor(3) as ex: O=dict(ex.map(one,F))
json.dump(O,open(f'/tmp/fix/b/scan-{tag}.json','w')); print(len(O))
