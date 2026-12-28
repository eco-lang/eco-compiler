"""usage: runcases.py NAME: every case of track c and of x15 mono/hunt/opt/codegen/types, before and after its edit, made to print its results; output with v/NAME/eco compared with the unchanged compiler's"""
import resource; resource.setrlimit(resource.RLIMIT_CORE,(0,0))
import sys,os,re,subprocess,importlib.util,shutil,json
from concurrent.futures import ThreadPoolExecutor
n=sys.argv[1]; R='/tmp/fix/c/rc'; RUN='/work/build/runtime/src/codegen/eco-run'
files=['/tmp/fix/c/more.py','/tmp/rel/mono/cases.py','/tmp/rel/hunt/cases.py','/tmp/rel/opt/cases.py','/tmp/rel/codegen/cases.py','/tmp/rel/types/cases.py']
P=[]
for f in files:
    if not os.path.exists(f): continue
    s=importlib.util.spec_from_file_location('m'+str(len(P)),f); m=importlib.util.module_from_spec(s)
    try: s.loader.exec_module(m)
    except Exception as e: print('skip',f,e); continue
    for k,c in m.CASES.items():
        md=dict(c['mods']); P.append((os.path.basename(os.path.dirname(f))+'-'+k+'-0',md)); ok=True; m2=dict(md)
        for q,a,b in c['edit']:
            if q not in m2 or m2[q].count(a)!=1: ok=False; break
            m2[q]=m2[q].replace(a,b)
        if ok: P.append((os.path.basename(os.path.dirname(f))+'-'+k+'-1',m2))
def prep(md):
    a=md.get('A','')
    if '(results n)' not in a or 'Program Int Int ()' not in a: return None
    a=a.replace('Program Int Int ()','Program () Int ()').replace('init = \\n -> ( n, out (String.join "," (results n)) )','init = \\_ -> ( 1, out (String.join "," (List.map (\\n -> String.join "," (results n)) (Debug.log "r" (List.map (\\_ -> 1) [ Debug.log "r3" (results 3), Debug.log "r5" (results 5), Debug.log "r11" (results 11) ])))) )')
    return dict(md,A=a) if 'r11' in a else None
def one(who,k,md):
    w=f'{R}/{who}/{k}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy('/tmp/ic/trace/base/elm.json',w)
    for q,s in md.items(): open(f'{w}/src/{q}.elm','w').write(s)
    eco='/tmp/ic/bin/eco-cur' if who=='cur' else f'/tmp/fix/v/{who}/eco'
    try:
        r=subprocess.run([eco,'make','--optimize','--debug','--output=o.mlir','src/A.elm'],cwd=w,env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'),stdin=subprocess.DEVNULL,capture_output=True,timeout=100)
        if r.returncode: return 'COMPILE'
        r=subprocess.run([RUN,'--optimize','--no-cache','--jit-threads=2','o.mlir'],cwd=w,env=dict(os.environ,ECO_RUN_CRASH_REPORT='0'),stdin=subprocess.DEVNULL,capture_output=True,timeout=40)
    except subprocess.TimeoutExpired: return 'TIMEOUT'
    return '\n'.join(l for l in (r.stdout+r.stderr).decode(errors='replace').split('\n') if re.match(r'r\d*:',l))+f'\nrc={r.returncode}'
Q=[(k,x) for k,x in ((k,prep(m)) for k,m in P) if x]
def res(who):
    p=f'{R}/{who}.json'
    if who=='cur' and os.path.exists(p): return {k:('COMPILE' if v.startswith('COMPILE') else v) for k,v in json.load(open(p)).items()}
    with ThreadPoolExecutor(3) as ex: o=dict(zip([k for k,_ in Q],ex.map(lambda a:one(who,*a),Q)))
    json.dump(o,open(p,'w')); return o
os.makedirs(R,exist_ok=True); B=res('cur'); O=B if n=='cur' else res(n)
good=[k for k in B if re.search(r'r11: \[',B[k])]; dif=[k for k in B if B[k]!=O.get(k)]
print(f'{n}: {len(B)} programs, {len(good)} print results with the unchanged compiler; output differs: {len(dif)}'); [print('  ',k,'\n    cur:',B[k][-200:].replace('\n',' / '),'\n    new:',O.get(k,'')[-200:].replace('\n',' / ')) for k in dif[:10]]
if n=='cur': [print('  no result:',k,B[k][-120:].replace('\n',' / ')) for k in B if k not in good][:8]
