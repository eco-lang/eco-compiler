#!/usr/bin/env python3
"""runs.py <eco> [case ...]: holes+plain, test/relations and xa-rebase's own small programs. Each: base (everything on, facts), then the edit
built from the base's caches in full (all switches off) and with everything on; then a chain edit, back, edit with write-back.
CHECK=1 adds the check mode (front 16) to every warm build. Prints per build: bundle, whether passes were skipped, whether the front was used.
Env: J threads, SET=holes|relations|small, KEEP=1."""
import json,os,shutil,subprocess,sys,re
from concurrent.futures import ThreadPoolExecutor
D='/tmp/claude-1000/s/122492253417/scratchpad/inv/xd-fronttail'; I=os.path.dirname(D)
env=dict(os.environ,ECO_HOME=D+'/smallhome')
REV='r' if os.environ.get('REV') else ''   # the edited program is the base, the edit takes it back
CK=16 if os.environ.get('CHECK') else 0
MODES={'base':(24,1,196,15),'full':(0,0,0,0),'on':(132,1,int(os.environ.get('LOAD','4')),15+CK),'wb':(196,1,int(os.environ.get('LOAD','4')),15+CK)}
def build(eco,d,out,mode,entry='src/A.elm'):
    pm,ls,ld,fr=MODES[mode]
    json.dump({"incremental":True,"test":{"pm":pm,"loopSample":ls,"load":ld,"front":fr}},open(f'{d}/{out}.json','w'))
    if os.path.exists(f'{d}/{out}.mlir'): os.remove(f'{d}/{out}.mlir')
    r=subprocess.run([eco,'make',entry,'--optimize',*(['--debug'] if os.environ.get('DEBUG') else []),'--stats','--config',out+'.json','--local-package','eco/kernel=/work/eco-kernel','--local-package','eco/system=/work/system-kernel','--local-package','eco/experimental=/work/experimental-kernel','--output='+out+'.mlir'],cwd=d,env=env,capture_output=True,text=True,errors='replace')
    log=r.stdout+r.stderr; open(f'{d}/{out}.log','w').write(log)
    return r.returncode,(open(f'{d}/{out}.mlir','rb').read() if os.path.exists(f'{d}/{out}.mlir') else b''),log
def judge(r,want):
    rc,b,log=r; v='CRASH' if rc else 'same' if b==want else 'DIFF'
    if 'PROBE cutoff: no input' in log: return v+'(end1)'
    if 'PROBE cutoff: the prog' in log: v+='(end2)'
    elif 'gave up' in log: v+='(GAVEUP)'
    elif 'no stored facts' in log or 'PM skip-round' not in log: v+='(NOSKIP)'
    if 'FRONT not used' in log: v+='(WHOLE:'+re.search('FRONT not used: (.{0,60})',log).group(1)+')'
    elif 'FRONT decode' not in log: v+='(NOFRONT)'
    if CK and 'FRONT CHECK ok' not in log: v+='(NOCHECK)'
    return v
def cases():
    S=os.environ.get('SET','holes,relations,small').split(',')
    for k,root,f in (('holes',I+'/we-front/holes',I+'/we-front/holes/cases.json'),('relations','/work/test/relations','/work/test/relations/cases.json'),('small',I+'/xa-rebase/small/src',I+'/xa-rebase/small/cases.json')):
        if k in S:
            for n,c in json.load(open(f)).items(): yield (k+'-'+n if k=='relations' else n),root+'/'+n,c
def one(a):
    n,src,c=a; d=f'{D}/small/run{CK}{REV}/{n}'; shutil.rmtree(d,ignore_errors=True); shutil.copytree(src,d,ignore=shutil.ignore_patterns('eco-stuff'))
    E=[(f,y,x) if REV else (f,x,y) for f,x,y in c['edit']]
    if REV:
        for f,y,x in E[::-1]:
            p=f'{d}/src/{f}'; s=open(p).read(); assert s.count(x)==1,(n,f,x); open(p,'w').write(s.replace(x,y))
    b0=build(ECO,d,'base','base')
    if b0[0]: return n,['BASE FAILED '+b0[2][-300:]]
    shutil.copytree(d+'/eco-stuff',d+'/stuff0'); shutil.copytree(d+'/src',d+'/src0')
    for f,x,y in (E[::-1] if REV else E):
        p=f'{d}/src/{f}'; s=open(p).read()
        if s.count(x)!=1: return n,['[not reversible]']
        open(p,'w').write(s.replace(x,y))
    shutil.copytree(d+'/src',d+'/src1')
    def fresh(): shutil.rmtree(d+'/eco-stuff',ignore_errors=True); shutil.copytree(d+'/stuff0',d+'/eco-stuff')
    fresh(); full=build(ECO,d,'full','full')
    if full[0]: return n,['EDIT FAILED '+full[2][-300:]]
    shutil.rmtree(d+'/eco-stuff'); clean=build(ECO,d,'clean','full')
    out=['clean=full' if clean[1]==full[1] else 'CLEAN-DIFFERS']
    fresh(); out.append('on:'+judge(build(ECO,d,'on','on'),full[1])); fresh()
    for st,s,w in (('c1','src1',full[1]),('c2','src0',b0[1]),('c3','src1',full[1])):
        shutil.rmtree(d+'/src'); shutil.copytree(d+'/'+s,d+'/src'); out.append(st+':'+judge(build(ECO,d,st,'wb'),w))
    if full[1]==b0[1]: out.append('[edit changes nothing]')
    if not os.environ.get('KEEP') and all('DIFF' not in o and 'CRASH' not in o for o in out):
        for x in ('eco-stuff','stuff0','src0','src1'): shutil.rmtree(d+'/'+x,ignore_errors=True)
    return n,out
if __name__=='__main__':
    ECO=sys.argv[1]; want=sys.argv[2:]; t={}
    with ThreadPoolExecutor(int(os.environ.get('J','4'))) as ex:
        for n,o in ex.map(one,[c for c in cases() if not want or c[0] in want]):
            print(n,' '.join(o),flush=True)
            for x in o:
                x=re.sub(r'moved.*|again.*','',x.split(':',1)[-1]); t[x]=t.get(x,0)+1
    print('TOTAL',t)
