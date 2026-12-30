import sys,re,collections; sys.path[:0]=['/tmp/fix','/tmp/ic/trace/tools']
import state as S
e=S.entries(sys.argv[1]); st=S.state(e['state'])[2]; G=collections.defaultdict(set)
for s in st.values():
    for x in s['specs']:
        if x['body']: G[x['name'],re.sub(r'-\{[^{}]*\}->','->',x['type'])].add(x['type'])
D={k:v for k,v in G.items() if len(v)>1}
print(len(G),'layouts',len(D),'with several instances')
free={k:v for k,v in D.items() if not re.search(r'\(\([^()]*->',k[1])}
def inner(t): return re.search(r'\([^()]*->[^()]*\)',t) is not None
n=0
for k,v in sorted(D.items(),key=lambda z:len(z[0][1])):
    t=k[1].replace('(','').replace(')','')
    # arrow only on the spine: every '->' at nesting depth given by right-nesting only
    d=0; ok=True; stack=[]; 
    for i,c in enumerate(k[1]):
        if c=='(':
            # is this paren the result of an arrow or the outermost one?
            stack.append(i==0 or k[1][:i].endswith('-> '))
        elif c==')': stack.pop()
        elif k[1].startswith('->',i) and not all(stack): ok=False
    if ok:
        n+=1
        if n<=12: print(k[0]); [print('     ',x[:420]) for x in list(v)[:3]]
print(n,'with arrows only on the spine')
