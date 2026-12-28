"""How many specs of a project are keyed by OTHER functions on their own arrow; groups that differ only in that."""
import sys; sys.path[:0]=['/tmp/rel/hunt','/tmp/ic/trace/tools']
import state as S,re,collections as C
def top(t):
    """spine: list of (set text) of the outermost arrows, and the type with these sets blanked"""
    out=[]; i=0; s=''
    # type is '(args -{..}-> res)'
    def go(t):
        if not t.startswith('('): return t
        d=0
        for i,c in enumerate(t):
            if c in '({[': 
                if c=='{' and d==1 and t[i-1]=='-':
                    j=i; e=0
                    while True:
                        e+= (t[j]=='{')-(t[j]=='}'); j+=1
                        if e==0: break
                    out.append(t[i:j]); return t[:i]+'{}'+t[j:j+3]+go(t[j+3:-1])+')'
                d+=1
            elif c in ')}]': d-=1
        return t
    r=go(t); return out,r
e=S.entries(sys.argv[1]); st=S.state(e['state'])[2]; n=0; foreign=0; grp=C.defaultdict(list)
for h,s in st.items():
    for x in s['specs']:
        if not x['body']: continue
        n+=1; o,r=top(x['type']); me='author.project.'+x['name']
        mem=[m for q in o for m in re.findall(r'm22:([\w.$/-]+)',q) if '.'.join(m.split('.')[2:])!=x['name']]
        grp[(x['name'],r)].append(x['type'])
        if mem: foreign+=1
dup=sum(len(v)-1 for v in grp.values()); print('specs',n,'with other functions on their own arrow',foreign,'specs that differ from another one only there',dup)
for k,v in sorted(grp.items(),key=lambda q:-len(q[1]))[:8]: print(len(v),k[0],k[1][:120])
