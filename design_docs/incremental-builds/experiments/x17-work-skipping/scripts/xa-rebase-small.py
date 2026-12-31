#!/usr/bin/env python3
"""small.py <eco> <bits,bits,..> [case ...]: each case of test/relations (and of small/cases.json) built, edited, and
built again in full (pm 0) and skipping; says if the bundles are equal. Needs no lock (tiny programs)."""
import json,os,shutil,subprocess,sys,re
T='/tmp/claude-1000/s/122492253417/scratchpad/inv/xa-rebase'; K='/work/local-dev/incremental-dev'
env=dict(os.environ,ECO_HOME=T+'/smallhome')
eco=sys.argv[1]; bits=[int(b) for b in sys.argv[2].split(',')]; want=sys.argv[3:]
def build(d,out,pm,extra=None):
    cfg={"incremental":True,"test":{"pm":pm,"loopSample":1 if pm else 0,"load":int(os.environ.get("LOAD","4")) if pm else 0}}
    if os.environ.get("OLDNAMES") and pm==24: cfg["test"]["loopSample"]=1
    if extra: cfg["names"]={"slicesDump":d+'/'+out+'.tsv'}
    json.dump(cfg,open(f'{d}/{out}.json','w'))
    r=subprocess.run([eco,'make','src/A.elm','--optimize','--stats','--config',out+'.json','--local-package','eco/kernel=/work/eco-kernel','--local-package','eco/system=/work/system-kernel','--local-package','eco/experimental=/work/experimental-kernel','--output='+out+'.mlir'],cwd=d,env=env,capture_output=True,text=True)
    open(f'{d}/{out}.log','w').write(r.stdout+r.stderr)
    return r.returncode,(open(f'{d}/{out}.mlir','rb').read() if os.path.exists(f'{d}/{out}.mlir') else b''),r.stdout+r.stderr
cases=[]
for root,f in (('/work/test/relations','/work/test/relations/cases.json'),(T+'/small/src',T+'/small/cases.json')):
    if os.path.exists(f):
        for n,c in json.load(open(f)).items(): cases.append((n,root+'/'+n,c))
for n,src,c in cases:
    if want and n not in want: continue
    d=f'{T}/small/run/{n}'; shutil.rmtree(d,ignore_errors=True); shutil.copytree(src,d)
    rc,_,log=build(d,'base',24)
    if rc: print(n,'BASE FAILED',log[-600:]); continue
    wrong=re.findall(r'PM decide.*',log)
    shutil.move(d+'/eco-stuff',d+'/stuff0')
    for f,a,b in c['edit']:
        p=f'{d}/src/{f}'; s=open(p).read(); assert s.count(a)==1,(n,f,a); open(p,'w').write(s.replace(a,b))
    res={}
    for b in [0]+bits:
        shutil.rmtree(d+'/eco-stuff',ignore_errors=True); shutil.copytree(d+'/stuff0',d+'/eco-stuff')
        res[b]=build(d,f'b{b}',b,True)
    base=open(d+'/base.mlir','rb').read()
    out=[]
    for b in bits:
        rounds=re.findall(r'PM skip-round\d+.*?(?=total)',res[b][2])
        s=re.findall(r'(dirtyUnits|movedMembers|settled|overruled|settleMoved)=(\S+)',rounds[-1]) if rounds else []
        ok='NOSKIP' if b&4 and res[b][0]==0 and (not rounds or 'no stored facts' in res[b][2]) else 'SAME' if res[b][0]==0 and res[b][1]==res[0][1] else ('CRASH' if res[b][0] else 'DIFF')
        if 'gave up' in res[b][2]: ok+='(gave up)'
        out.append(f"pm{b}:{ok} r{len(rounds)} "+' '.join('='.join(x) for x in s))
    if os.environ.get('BAD') and all('SAME' in o for o in out): continue
    print(n,'edit-changes' if res[0][1]!=base else 'EDIT-NO-CHANGE','|',' | '.join(out),wrong[0] if wrong and 'wrong: sret=0 psplit=0 thunk=0' not in wrong[0] else '',flush=True)
