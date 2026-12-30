import pickle,re,collections
B=pickle.load(open('r45b.pkl','rb')); R=re.compile(r'@"?([\w$.]+)')
by=collections.defaultdict(set)
for k,v in B.items():
    for r in set(R.findall(v)):
        if r!=k: by[r].add(k)
fam={re.sub(r'\$(sret|psplit)$','',k) for k in B if re.search(r'\$(sret|psplit)$',k)}
fe=be=n2=0; onlyplain=onlyw=0; small=0
for f in fam:
    first=f+'$sret' if f+'$sret' in B else f+'$psplit'; body=len(B[first]); fe+=body-len(B[f])
    ws=[w for w in (f+'$sret',f+'$psplit') if w in B]
    pu=bool(by[f]-set(ws)); wu=any(by[w]-{f} for w in ws)
    if pu and wu: n2+=1; be+=body
    elif pu: onlyplain+=1; small+= B[first].count('\n')<15
    elif wu: onlyw+=1
print('functions with a worker',len(fam),'used only plain',onlyplain,'(of these under 15 lines of MLIR:',small,') only as worker',onlyw,'both ways',n2)
print('front-end text if the plain function kept its own body: +%.2f MB; second bodies that both stay in the program: %.2f MB'%(fe/1e6,be/1e6))
