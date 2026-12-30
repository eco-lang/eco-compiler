import sys,re,collections
exec(open('/tmp/fix/a/an.py').read().split("if __name__")[0])
print('ROOTS that name Maybe / mention Maybe(S')
for r in R['DUMP.ROOT']:
    if 'Maybe Maybe(S' in r[0] or r[0].startswith('elm/core:Maybe'): print('  ',r[1],r[0][:330])
print('ROOT heads'); c=collections.Counter(); 
for r in R['DUMP.ROOT']: c[r[0].split(' ')[0][:70]]+=int(r[1])
print(c.most_common(30))
want=['Xeco\0compiler\0Compiler.IR.Mono\0MonoType()','Xeco\0compiler\0Compiler.IR.Typed.TypeVars\0Point()','Xeco\0compiler\0Compiler.IR.Mono\0CallbackStamp()','Xeco\0compiler\0Compiler.IR.Mono\0LambdaId()']
for w in want:
    t='Xelm\0core\0Maybe\0Maybe('+w+')'
    print('MEETS of',t.replace('\0',' '))
    for a,b,root,via,site,spec,n in R['DUMP.MEETE']:
        if (a==t or b==t): print('    ',n,'root' if root=='1' else 'int',via,site,spec,'|',(b if a==t else a).replace('\0',' ')[:120])
S=collections.Counter(); T=collections.Counter()
def mv(x): return 'V0' in x
for a,b,root,via,site,spec,n in R['DUMP.MEET']:
    if via=='-' and (a.startswith('Xelm\0core\0Maybe') or b.startswith('Xelm\0core\0Maybe')):
        S[re.sub(r'\d+','N',site)]+=1; T[spec]+=1
print('Maybe meets by site',S.most_common(20)); print('by spec',T.most_common(12))
print('=== specs with Maybe meets: all their root meets')
for sp in [x for x,_ in T.most_common(40)]:
    rows=[r for r in R['DUMP.MEET'] if r[5]==sp and r[3]=='-' and r[2]=='1']
    print(sp,len(rows)); 
    for a,b,root,via,site,spec,n in rows[:3]: print('     ',n,site,a.replace('\0',' ')[:170],' ~ ',b.replace('\0',' ')[:170])
