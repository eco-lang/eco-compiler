import re
d=open('/work/design_docs/incremental-builds/14-relations-between-units.md').read()
have=set(re.findall(r'\b(?:FE|MO|OP|CG|BE|HU)-\d+b?\b',d))
for a,b in re.findall(r'\b((?:FE|MO|OP|CG|BE|HU)-\d+) to ((?:FE|MO|OP|CG|BE|HU)-\d+)\b',d):
    p,i=a.split('-');j=b.split('-')[1]; have|={f'{p}-{n:02d}' if p=='MO' else f'{p}-{n}' for n in range(int(i),int(j)+1)}
for t,p in (('front','FE'),('mono','MO'),('opt','OP'),('codegen','CG'),('backend','BE'),('hunt','HU')):
    ids=re.findall(rf'(?m)^\| ({p}-\d+b?) \|',open(f'{t}/REPORT.md').read()); print(p,len(set(ids)),'missing:',[i for i in ids if i not in have])
rs=re.findall(r'(?m)^\| (R\d+) \|',d); print(len(rs),'relations', sorted(int(x[1:]) for x in rs)==list(range(1,len(rs)+1)))
import collections; t=collections.Counter()
for l in d.split('\n'):
    if re.match(r'\| R\d+ \|',l):
        c=l.split(' | ')[3].lower(); t['bug' if 'bug' in c else 'avoidable (whole or part)' if 'avoidable' in c else 'trade' if 'trade' in c else 'needed']+=1
print(t)
np=[l.split('|')[1].strip() for l in d.split('\n') if re.match(r'\| R\d+ \|',l) and '**no path**' in l]; print('no path',np)
