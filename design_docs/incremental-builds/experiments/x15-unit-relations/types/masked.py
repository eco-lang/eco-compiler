"""masked.py BASE.txt.mlir EDIT.txt.mlir : functions compared as printed, then with hashes in names masked"""
import re, sys, collections
def funcs(p):
    out={}; cur=None; name=None
    for l in open(p, errors='replace'):
        if re.match(r'^  (?:\S+ = )?"?(func\.func|eco\.\w+|llvm\.\w+)', l) or (l.startswith('  ') and len(l)>2 and l[2] not in ' }"'):
            pass
        m=re.match(r'^  "?func\.func"?.*?(?:sym_name = "([^"]+)"|@"?([\w$.]+)"?)', l)
        if m: name=m.group(1) or m.group(2); cur=[]; out[name]=cur
        elif re.match(r'^  "?func\.func"?', l): name='?%d'%len(out); cur=[]; out[name]=cur
        elif re.match(r'^  "eco\.type_desc|^  "?eco\.type', l): cur=None
        if cur is not None: cur.append(l)
    return {k:''.join(v) for k,v in out.items()}
def ren(t):
    n={}; return re.sub(r'%(?:arg)?\d+', lambda x:n.setdefault(x.group(0),'%%%d'%len(n)), t)
def mask(t):
    t=re.sub(r'_\$_\d+(_\d+)?', '_$_H', t); t=re.sub(r'__eco_type_[0-9a-f_]+','__eco_type_T',t); return ren(t)
if __name__=='__main__':
    B,E=funcs(sys.argv[1]),funcs(sys.argv[2])
    same=[k for k in E if k in B and B[k]==E[k]]; rest=[k for k in E if not(k in B and B[k]==E[k])]
    MB=collections.Counter(mask(v) for k,v in B.items() if not (k in E and B[k]==E[k])); nameonly=[];real=[]
    for k in rest:
        q=mask(E[k])
        if MB[q]>0: MB[q]-=1; nameonly.append(k)
        else: real.append(k)
    print(f'{len(E)} functions: identical {len(same)}, differ only in hashes inside names {len(nameonly)}, really differ {len(real)}')
    print('  really differ:', ', '.join(sorted(set(re.sub(r"_\$_\d+","",k) for k in real)))[:1500])
