import re,sys,difflib
c,rx=sys.argv[1:3]
def fn(k):
    t=open(f'/tmp/rel/opt/runs/{c}-{k}.ops').read(); o={}
    for f in re.split(r'\n(?=  "func\.func")',t):
        m=re.search(r'sym_name = "([^"]+)"',f)
        if m and re.search(rx,m.group(1)):
            n={}; o[m.group(1)]=re.sub(r'%(arg)?\d+',lambda x:n.setdefault(x.group(0),'%'+str(len(n))),f)
    return o
b,e=fn('base'),fn('clean')
for k in sorted(set(b)|set(e)):
    if b.get(k)==e.get(k): print('SAME',k); continue
    if k not in b or k not in e: print('ONLY IN','clean' if k in e else 'base',k); continue
    print('DIFF',k)
    for l in difflib.unified_diff(b[k].split('\n'),e[k].split('\n'),lineterm='',n=0): print('   ',l[:330])
