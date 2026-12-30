import sys; sys.path.insert(0,'/tmp/rel/types'); from fragcmp import *; import difflib
c,mod,fn=sys.argv[1:4]
def get(p): 
    return next(v for k,v in frags(p).items() if k[2]==mod)
def pick(p): return [mask(v) for k,v in funcs(text(get(p))).items() if re.sub(r'_\$_\d+','',k)==fn]
b,e=pick(f'runs/{c}-base.mlir'),pick(f'runs/{c}-warm.mlir')
print('\n'.join(l[:420] for l in difflib.unified_diff(b[0].split('\n'),e[0].split('\n'),lineterm='',n=0)))
