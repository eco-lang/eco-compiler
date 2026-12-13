#!/usr/bin/env python3
"""Kind census of closure targets in a compiled Eco jar: for every `<m>~entry` method, the signature
(kind letters of the target method's parameters, captures included, and result) of `<m>`.
usage: javap -cp JAR -p <all eco.program classes> > sigs.txt; closure-kinds.py sigs.txt"""
import re, sys, collections
meth = {}
for l in open(sys.argv[1]):
    m = re.match(r'\s*(?:public |private )?static (\S+) (\S+)\((.*)\);', l)
    if m: meth[m.group(2)] = (m.group(1), m.group(3))
k = lambda t: {'long': 'J', 'double': 'D', 'int': 'C', 'boolean': 'Z'}.get(t, 'O')
cnt = collections.Counter(); ar = collections.Counter()
for n in meth:
    if n.endswith('~entry') and n[:-6] in meth:
        r, p = meth[n[:-6]]; ps = [x.strip() for x in p.split(',') if x.strip()]
        cnt[''.join(map(k, ps)) + '_' + k(r)] += 1; ar[len(ps)] += 1
tot = sum(cnt.values())
print('targets', tot, 'distinct signatures', len(cnt), 'arity histogram', sorted(ar.items()))
print('all-O', sum(c for s, c in cnt.items() if set(s) <= set('O_')))
for s, c in cnt.most_common(25): print(f'{s:14} {c}')
