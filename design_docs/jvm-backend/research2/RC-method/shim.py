import re,sys,os,json,subprocess
from concurrent.futures import ThreadPoolExecutor
W='/work'; OUT='/tmp/jvm2/rc/shimout'; os.makedirs(OUT,exist_ok=True)
JVMC=W+'/build/runtime/src/codegen/jvm/eco-jvmc'; JAVA=W+'/build/toolchain/jdk/bin/java'
CP=W+'/build/jvm/eco-runtime.jar:/tmp/jvm2/rc/shim/classes'
sys.path.insert(0,'/tmp/jvm2/rc/scripts')
import importlib.util
spec=importlib.util.spec_from_file_location('rc','/tmp/jvm2/rc/scripts/rcmatch.py'); rc=importlib.util.module_from_spec(spec); spec.loader.exec_module(rc)
def splittop(s):
    out=[];d=0;cur=''
    for ch in s:
        if ch in '<([{': d+=1
        if ch in '>)]}': d-=1
        if ch==',' and d==0: out.append(cur.strip());cur=''
        else: cur+=ch
    if cur.strip(): out.append(cur.strip())
    return out
cnt=[0]
def fresh():
    cnt[0]+=1; return '%%rcshim_%d' % cnt[0]
def transform(txt):
    out=[]; used=set()
    for line in txt.splitlines():
        s=line.strip()
        ind=line[:len(line)-len(line.lstrip())]
        if s.startswith('//'): out.append(line); continue
        m=re.match(r'^eco\.dbg\s+(.*?)\s*:\s*(.*?)\s*$',s)
        if m and 'arg_type_ids' not in s:
            args=splittop(m.group(1)); tys=splittop(m.group(2))
            if len(args)==len(tys):
                for a,t in zip(args,tys):
                    v=a
                    if t!='!eco.value':
                        v=fresh(); out.append(f'{ind}{v} = eco.box {a} : {t} -> !eco.value')
                    out.append(f'{ind}"eco.call"({v}) {{callee = @Elm_Kernel_RcShim_dbg}} : (!eco.value) -> ()')
                used.add('dbg'); continue
        m=re.match(r'^(?:func\.)?return\b(.*)$',s)
        if m:
            out.append(f'{ind}eco.return{m.group(1)}'); continue
        m=re.match(r'^(%[\w#:]+\s*=\s*)?func\.call\s+(@[\w$.]+)\((.*?)\)\s*:\s*\((.*?)\)\s*->\s*(.*)$',s)
        if m:
            res=m.group(5).strip()
            out.append(f'{ind}{m.group(1) or ""}"eco.call"({m.group(3)}) {{callee = {m.group(2)}}} : ({m.group(4)}) -> {res}'); continue
        out.append(line)
    t='\n'.join(out)+'\n'
    # main wrapper
    m=re.search(r'func\.func\s+(?:public\s+)?@main\s*\(\s*\)\s*(->\s*([^{]+?))?\s*(attributes\s*\{[^}]*\}\s*)?\{',t)
    if m:
        res=(m.group(2) or '').strip()
        if res!='!eco.value':
            t=t[:m.start()]+t[m.start():].replace('@main','@rc_main_body',1)
            rty=res if res and res!='()' else '()'
            call=f'%rcm = "eco.call"() {{callee = @rc_main_body}} : () -> {rty}' if rty!='()' else '"eco.call"() {callee = @rc_main_body} : () -> ()'
            wrapper=f'''  func.func @main() -> !eco.value {{
    {call}
    %rcu = eco.constant Empty : !eco.value
    eco.return %rcu : !eco.value
  }}
'''
            used.add('main')
            t=insert_in_module(t,wrapper)
    if 'dbg' in used:
        t=insert_in_module(t,'  func.func private @Elm_Kernel_RcShim_dbg(!eco.value) attributes {is_kernel = true}\n')
    return t
def insert_in_module(t,s):
    import re as _r
    ms=list(_r.finditer(r'^}\s*$',t,_r.M))
    i=ms[-1].start()
    return t[:i]+s+t[i:]
def work(r):
    tag=r['file'].replace('/','_')[:-5]
    src=open(W+'/'+r['file']).read()
    t=transform(src)
    p=OUT+'/'+tag+'.mlir'; open(p,'w').write(t)
    jar=OUT+'/'+tag+'.jar'
    lrc,lo=rc.run([JVMC,p,'-o',jar],120)
    res={'file':r['file'],'lower_rc':lrc,'lower_err':'' if lrc==0 else next((l for l in lo.splitlines() if l.strip()),'')}
    if lrc==0:
        runs=rc.parse_runs(src)
        jrc,jo=rc.run([JAVA,'-Xverify:all','-cp',CP+':'+jar,'eco.program.Main'],60)
        open(OUT+'/'+tag+'.run.txt','w').write(jo)
        errs=[]
        for ru in [x for x in runs if x['emit']=='jit']:
            if ru['not'] and jrc==0: errs.append('expected non-zero exit')
            if not ru['not'] and jrc!=0: errs.append('exit %s'%jrc)
            for pf in ru['prefixes']:
                e=rc.verify(jo,rc.directives(src,pf))
                if e: errs.append(pf+': '+e)
        res.update(run=str(jrc),match='yes' if not errs else 'no',detail='; '.join(errs)[:300])
    return res
R=json.load(open('/tmp/jvm2/rc/census.json'))
A=[r for r in R if r['kind']=='A']
with ThreadPoolExecutor(6) as ex: rows=list(ex.map(work,A))
json.dump(rows,open('/tmp/jvm2/rc/shim.json','w'),indent=1)
