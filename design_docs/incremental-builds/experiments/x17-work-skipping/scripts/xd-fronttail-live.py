#!/usr/bin/env python3
"""live.py <log>...: the live bytes the old generation had at each major collection (before - garbage is not exact; 'after' is), highest first"""
import sys,re
for f in sys.argv[1:]:
    rows=[]; on=False
    for l in open(f,errors='replace'):
        if 'at(s)' in l: on=True; continue
        if on:
            if '(times ms' in l: break
            w=l.split(); rows.append((float(w[-7]) if 0 else float(re.split(r'\s{2,}',l.strip())[7]),float(w[0])))
    p=re.search(r'Old-gen in-use peak:\s+([\d.]+)',open(f,errors='replace').read())
    print(f.split('/')[-1],'majors',len(rows),'in-use peak',p and p.group(1),'highest after (MB, at s):',sorted(rows,reverse=True)[:4])
