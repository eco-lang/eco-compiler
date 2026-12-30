#!/usr/bin/env python3
"""prove.py CASE... : build base and edit, lower both, compare machine code function by function and object cache hits."""
import os,re,subprocess,sys,hashlib,shutil
CURES=os.environ.get('CURES',''); R='/tmp/fix/d/p/'+(CURES.replace(',','_') or 'none'); BIN=os.environ.get('BIN','/tmp/fix/d/tree/build-native/runtime/src/codegen/')
CUR='/tmp/ic/bin/eco-cur'
env=dict(os.environ,ECO_HOME='/tmp/fix/d/eco-home',ECO_CURES=CURES)
from cases import CASES, MAIN
def run(cmd,cwd,e=env,t=100):
    p=subprocess.run(['timeout',str(t)]+cmd,cwd=cwd,env=e,stdin=subprocess.DEVNULL,capture_output=True,text=True,errors='replace')
    return p
def funcs(obj):
    """symbol -> normalised disassembly with relocations, no addresses or bytes"""
    o=subprocess.run(['/opt/llvm-mlir/bin/llvm-objdump','-dr','--no-show-raw-insn','--no-leading-addr','--symbolize-operands',obj],capture_output=True,text=True).stdout
    r={};cur=None
    for l in o.splitlines():
        m=re.match(r'^(?:[0-9a-f]+ )?<([^>]+)>:$',l)
        if m and not re.match(r'^L\d+$',m.group(1)): cur=m.group(1); r[cur]=[]; continue
        if cur is not None and l.strip():
            l=re.sub(r'#.*$','',l); l=re.sub(r'^\s*[0-9a-f]{8,}:?','',l)
            r[cur].append(re.sub(r'\s+',' ',l).strip())
    return {k:'\n'.join(v) for k,v in r.items()}
def lower(d,lvl):
    out=f'{d}/o{lvl}'; os.makedirs(out,exist_ok=True)
    p=run([BIN+'eco-native-lower-check','out.mlir',f'-O{lvl}',f'--out={out}']+(['--hot-all'] if lvl==0 else []),d)
    if p.returncode: print('LOWER-CHECK FAILED',p.stderr[-800:],p.stdout[-300:])
    plan={}
    for l in open(out+'/plan.txt'):
        m=re.match(r'unit (\d+) ops (\d+): (.*)',l)
        if m: plan[int(m.group(1))]=m.group(3).split()
    return out,plan
def main():
    for c in sys.argv[1:]:
        base,edit=CASES[c]
        ds=[]
        for k,mods in (('base',base),('edit',{**base,**edit})):
            d=f'{R}/{c}/{k}'; os.makedirs(d+'/src',exist_ok=True)
            shutil.copy('/tmp/ic/trace/base/elm.json',d)
            for m,t in {'A':MAIN,**mods}.items(): open(f'{d}/src/{m}.elm','w').write(t.strip()+'\n')
            if os.path.exists(d+'/out.mlir'): os.rename(d+'/out.mlir',d+'/old.mlir')
            p=run([CUR,'make','--optimize','--output=out.mlir','src/A.elm'],d)
            if not os.path.exists(d+'/out.mlir'): print(p.stdout[-1500:],p.stderr[-500:]); return
            ds.append(d)
        print('=====',c)
        for lvl in (0,2):
            (o1,p1),(o2,p2)=lower(ds[0],lvl),lower(ds[1],lvl)
            for pre in (['unit','hot'] if lvl==0 else ['unit']):
                def coll(o,p):
                    r={}
                    for k,ms in p.items():
                        f=f'{o}/{pre}-{k}.o'
                        if os.path.exists(f):
                            fs=funcs(f)
                            r[ms[0]]=(ms,fs,hashlib.sha256(open(f,'rb').read()).hexdigest())
                    return r
                a,b=coll(o1,p1),coll(o2,p2)
                fa={k:v for h in a.values() for k,v in h[1].items()}; fb={k:v for h in b.values() for k,v in h[1].items()}
                tag={'unit':f'tier0 -O{lvl}' if lvl==0 else 'level -O2','hot':'tier1 -O2'}[pre]
                print(f'--- {tag}: units {len(a)} -> {len(b)}; object changed:',[h for h in b if h in a and a[h][2]!=b[h][2]],' new units:',[h for h in b if h not in a])
                ma={m for h in a.values() for m in h[0]}; mb={m for h in b.values() for m in h[0]}
                len(sys.argv)>99 and print('    functions gone:',sorted(ma-mb),' new:',sorted(mb-ma))
                print('    machine code differs:',sorted(k for k in fa if k in fb and fa[k]!=fb[k]))
                print('    unit membership differs:',{h:(a[h][0][1:],b[h][0][1:]) for h in a if h in b and a[h][0]!=b[h][0]})
        kc={}
        # object cache: base then edit in one cache
        cd=f'{R}/{c}/cache-{os.getpid()}'; os.makedirs(cd,mode=0o700)
        for lvl in ('-O0','-O2'):
            for k,d in zip(('base','edit'),ds):
                rep=f'{R}/{c}/rep{lvl}-{k}.txt'
                if os.path.exists(rep): os.rename(rep,rep+'.old')
                p=run([BIN+'eco-run','--eager','--tier=off',lvl,'--speculate=off',f'--cache-dir={cd}','out.mlir'],d,dict(env,ECO_RUN_CACHE_REPORT=rep),60)
                if p.returncode: print('RUN rc',p.returncode,p.stderr[:300])
            def keys(k):
                r={}
                for l in open(f'{R}/{c}/rep{lvl}-{k}.txt'):
                    l=l.split('\t')
                    if l[0] in('hit','miss') and not l[1].startswith('program'): r.setdefault(l[1],set()).add(l[2])
                return r
            kb,ke=keys('base'),keys('edit')
            nk=[l.split('\t') for l in open(f'{R}/{c}/rep{lvl}-edit.txt')]
            print('    heads with a new key:',sorted({x[4] if len(x)>4 else '' for x in nk if x[1]=='code' and x[0]=='miss'})[:40])
            print(f'--- eco-run {lvl} cache keys (edit: total/new vs base):',{t:f'{len(v)}/{len(v-kb.get(t,set()))}' for t,v in sorted(ke.items())})
main()
