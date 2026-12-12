#!/usr/bin/env python3
"""RA-shapes: where does a primitive eco.box (i64/f64/i32 -> !eco.value) go?
Usage: python3 -I box_users.py FILE.mlir... ; prints user-op histogram (callee for eco.call)."""
import re, sys
from collections import Counter
users = Counter()
RE_BOX = re.compile(r'^\s*(%[\w$.\-]+) = eco\.box (%[\w$.\-]+) : (i64|f64|i32) ')
for path in sys.argv[1:]:
    boxed = set()
    for line in open(path, encoding='utf-8', errors='replace'):
        s = line.strip()
        if s.startswith('func.func'):
            boxed = set()
            continue
        m = RE_BOX.match(line)
        if m:
            boxed.add(m.group(1))
            continue
        if not boxed:
            continue
        lhs, _, rhs = s.partition(' = ') if ' = ' in s.split('"')[0] or s.startswith('%') else ('', '', s)
        body = rhs if rhs else s
        names = set(re.findall(r'%[\w$.\-]+', body.split(' : ')[0]))
        hit = names & boxed
        if hit:
            op = re.search(r'"?(eco\.[\w.]+|scf\.\w+|func\.\w+)"?', body)
            opn = op.group(1) if op else body[:20]
            if opn == 'eco.call':
                c = re.search(r'callee = @([^\s,}>]+)', body)
                opn = 'eco.call ' + (re.sub(r'_\$_\d+$', '', c.group(1)) if c else '?')
            users[opn] += len(hit)
for k, v in users.most_common(40):
    print('%6d  %s' % (v, k))
