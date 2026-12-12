import os, re, sys, subprocess, json, shlex
from concurrent.futures import ThreadPoolExecutor
W='/work'
JVMC=W+'/build/runtime/src/codegen/jvm/eco-jvmc'
JAVA=W+'/build/toolchain/jdk/bin/java'
RT=W+'/build/jvm/eco-runtime.jar'
ECOC=W+'/build/runtime/src/codegen/ecoc'
OUT='/tmp/jvm2/rc/out'
SUITES=['test/codegen','test/span-codegen','test/jvm/lowering','test/max']

def parse_runs(txt):
    runs=[]
    for line in txt.splitlines():
        s=line.strip()
        if not s.startswith('// RUN:'): continue
        t=s[len('// RUN:'):].strip()
        left=t.split('|')[0]; right='|'.join(t.split('|')[1:])
        toks=left.split()
        r={'text':t,'not':False,'crash':False,'env':[],'emit':'mlir-llvm','args':[],'prefixes':['CHECK']}
        i=0
        if toks[i]=='not':
            r['not']=True; i+=1
            if toks[i]=='--crash': r['crash']=True; i+=1
        if toks[i]=='env':
            i+=1
            while '=' in toks[i]: r['env'].append(toks[i]); i+=1
        i+=2  # %ecoc %s
        for tk in toks[i:]:
            if tk.startswith('-emit='): r['emit']=tk[6:]
            elif tk=='2>&1': pass
            else: r['args'].append(tk)
        m=re.search(r'--check-prefix(?:es)?=(\S+)',right)
        if m: r['prefixes']=m.group(1).split(',')
        runs.append(r)
    return runs

def kind_of(suite,txt,runs):
    if suite=='test/max': return 'D','MAX graph dialect fixture (mo/rmo), not eco dialect'
    if suite=='test/jvm/lowering': return 'J','JVM lowering fixture (own runner)'
    if not runs: return 'C','no RUN line: must parse and lower natively (statepoint probe)'
    jitpos=[r for r in runs if r['emit']=='jit']
    nonjit=[r for r in runs if r['emit']!='jit']
    if jitpos:
        if any(r['emit'] not in ('jit','mlir') for r in runs): return 'A','jit + IR-shape lines'
        return 'A','jit'
    if all(r['not'] for r in runs): return 'B','all RUN lines expect rejection'
    if all(r['emit']=='mlir' for r in runs): return 'D','parse/print only (-emit=mlir)'
    return 'C','IR shape: '+','.join(sorted(set(r['emit'] for r in runs)))

# --- check matcher (port of CheckPatterns ordered) ---
def directives(txt,prefix):
    pats=[]  # dict kind,pattern,neg,cont[]
    last=None
    rx=re.compile(r'//\s*'+re.escape(prefix)+r'(-(NOT|NEXT|SAME|DAG|LABEL))?:(.*)$')
    for line in txt.splitlines():
        m=rx.search(line)
        if not m: continue
        v=m.group(2); p=m.group(3).strip()
        if v=='NOT': pats.append({'k':'N','p':p}); last=None
        elif v in ('NEXT','SAME'):
            if last is not None: last['cont'].append((v,p))
        else:
            d={'k':{'DAG':'D','LABEL':'L',None:'C'}[v],'p':p,'cont':[]}; pats.append(d); last=d
    return pats
def tore(p):
    if '{{' not in p: return re.escape(p)
    out='';pos=0
    while pos<len(p):
        o=p.find('{{',pos)
        if o<0: out+=re.escape(p[pos:]); break
        out+=re.escape(p[pos:o]); c=p.find('}}',o+2)
        if c<0: out+=re.escape(p[o:]); break
        out+=p[o+2:c]; pos=c+2
    return out
def find(out,frm,to,p):
    try: r=re.compile(tore(p),re.M)
    except re.error: r=re.compile(re.escape(p))
    m=r.search(out,frm,to)
    return (m.start(),m.end()) if m else None
def findgroup(out,frm,to,d):
    s=frm
    while True:
        m=find(out,s,to,d['p'])
        if not m: return None
        ok=True; cur=m
        for (v,p) in d['cont']:
            le=out.find('\n',cur[1]);
            if le<0: le=len(out)
            if v=='SAME':
                mm=find(out,cur[1],le,p)
            else:
                ns=le+1; ne=out.find('\n',ns);
                if ne<0: ne=len(out)
                mm=find(out,ns,ne,p) if ns<=len(out) else None
            if not mm: ok=False;break
            cur=mm
        if ok: return (m[0],cur[1])
        s=m[0]+1
def verify(out,pats):
    for d in pats:
        if d['k']=='N' and find(out,0,len(out),d['p']): return 'CHECK-NOT matched: '+d['p']
    labels=[i for i,d in enumerate(pats) if d['k']=='L']
    lm=[];cur=0
    for i in labels:
        m=findgroup(out,cur,len(out),pats[i])
        if not m: return 'missing LABEL '+pats[i]['p']
        lm.append(m);cur=m[1]
    def block(a,b,frm,to):
        c=frm;i=a
        while i<b:
            d=pats[i]
            if d['k']=='N': i+=1;continue
            if d['k']!='D':
                m=findgroup(out,c,to,d)
                if not m: return 'missing: '+d['p']
                c=m[1];i+=1;continue
            taken=[];ge=c
            while i<b and pats[i]['k'] in ('D','N'):
                dd=pats[i];i+=1
                if dd['k']=='N': continue
                s=c
                while True:
                    m=findgroup(out,s,to,dd)
                    if not m: return 'missing DAG: '+dd['p']
                    if any(m[0]<t[1] and t[0]<m[1] for t in taken): s=m[0]+1;continue
                    break
                taken.append(m);ge=max(ge,m[1])
            c=ge
        return ''
    fe=labels[0] if labels else len(pats); ft=lm[0][0] if lm else len(out)
    e=block(0,fe,0,ft)
    if e: return e
    for k,li in enumerate(labels):
        last=labels[k+1] if k+1<len(labels) else len(pats)
        to=lm[k+1][0] if k+1<len(lm) else len(out)
        e=block(li+1,last,lm[k][1],to)
        if e: return e
    return ''

def run(cmd,timeout=60):
    try:
        p=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=timeout)
        return p.returncode,p.stdout.decode('utf-8','replace')
    except subprocess.TimeoutExpired as e:
        return 'timeout',(e.stdout or b'').decode('utf-8','replace')

def firstline(s):
    for l in s.splitlines():
        if l.strip(): return l.strip()
    return ''

def work(path):
    suite=os.path.dirname(path); name=os.path.basename(path)[:-5]
    txt=open(W+'/'+path,encoding='utf-8',errors='replace').read()
    runs=parse_runs(txt)
    k,why=kind_of(suite,txt,runs)
    tag=suite.replace('/','_')+'__'+name
    jar=OUT+'/'+tag+'.jar'
    rc,o=run([JVMC,W+'/'+path,'-o',jar],120)
    open(OUT+'/'+tag+'.lower.txt','w').write(o)
    res={'file':path,'suite':suite,'name':name,'kind':k,'why':why,'nruns':len(runs),
         'emits':','.join(r['emit']+('!' if r['not'] else '') for r in runs),
         'xfail':'// XFAIL:' in txt,'lower_rc':rc,'lower_err':'' if rc==0 else firstline([l for l in o.splitlines() if 'eco-jvmc' in l or 'error' in l.lower()][0] if any(('eco-jvmc' in l or 'error' in l.lower()) for l in o.splitlines()) else o),
         'run':'','match':'','detail':''}
    if k=='B':
        rc2,o2=run([ECOC,W+'/'+path,'--emit=mlir'],60)
        res['ecoc_mlir_rc']=rc2
    if rc==0 and k=='A':
        jr=[r for r in runs if r['emit']=='jit']
        jrc,jo=run([JAVA,'-Xverify:all','-cp',RT+':'+jar,'eco.program.Main'],60)
        open(OUT+'/'+tag+'.run.txt','w').write(jo)
        res['run']=str(jrc)
        errs=[]
        for r in jr:
            if r['not'] and jrc==0: errs.append('expected non-zero exit')
            if not r['not'] and jrc!=0: errs.append('exit %s'%jrc)
            for p in r['prefixes']:
                e=verify(jo,directives(txt,p))
                if e: errs.append(p+': '+e)
        res['match']='yes' if not errs else 'no'
        res['detail']='; '.join(errs)[:300]
    return res

files=[]
for s in SUITES:
    for f in sorted(os.listdir(W+'/'+s)):
        if f.endswith('.mlir'): files.append(s+'/'+f)
with ThreadPoolExecutor(6) as ex:
    rows=list(ex.map(work,files))
json.dump(rows,open('/tmp/jvm2/rc/results.json','w'),indent=1)
print(len(rows))
