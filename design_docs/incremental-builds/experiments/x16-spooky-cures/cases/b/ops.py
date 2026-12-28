"""ops.py FILE...: count the call forms in the printed MLIR of a bundle"""
import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
def count(F):
    C=collections.Counter()
    for n,v in F.items():
        for l in v.split('\n'):
            if '"eco.papExtend"' in l:
                k=re.search(r'_call_kind = "(\w+)"',l); k=k.group(1) if k else '?'
                C['papExtend '+k]+=1
                if k=='singleton_fast':
                    e=re.search(r'_fast_evaluator = @"?([\w$.]+)',l).group(1)
                    C['  fast '+('pap-of-global' if '_pap_prefix' in l and '_lambda_' not in e else 'pap-of-lambda' if '_pap_prefix' in l else 'lambda' if '_lambda_' in e else 'global')]+=1
                if '_stage_hint' in l: C['  with stage hint']+=1
            elif '"eco.call"' in l: C['eco.call']+=1
            elif 'callback' in l and 'eco.' in l:
                m=re.search(r'"(eco\.[\w.]+)"',l)
                if m and re.search(r'(callee|_callback|evaluator|callback)\w* = @',l): C['template '+m.group(1)]+=1
    return C
if __name__=='__main__':
    R=[]
    for p in sys.argv[1:]:
        A=frags(p); F=load(A,[k for k in A if code(k)]); c=count(F); c['functions']=len(F); c['text KB']=sum(map(len,F.values()))//1000; R.append(c)
    for k in sorted(set().union(*R)): print(f'{k:34}',*(f'{c[k]:>9}' for c in R))
