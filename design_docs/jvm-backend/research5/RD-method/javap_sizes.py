#!/usr/bin/env python3
"""Bytecode size of each method in `javap -c -p` output: the offset of the last instruction plus its length
(approximated as last offset + 1..5; we print the last offset, which is within a few bytes of the size).
Usage: javap_sizes.py <javap.txt> [name-regex]"""
import re, sys
txt = open(sys.argv[1]).read().split('\n')
rx = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
name = None; last = None; out = []
for line in txt:
    m = re.match(r'^  (?:[a-z]+ )*[\w.$<>\[\]]+ ([\w$<>]+)\((.*)\);?$', line) or re.match(r'^  (?:[a-z]+ )*([\w$<>]+)\((.*)\);?$', line)
    if m and not line.startswith('    '):
        if name and last is not None: out.append((name, last))
        name = m.group(1) + '(' + m.group(2) + ')'; last = None; continue
    m = re.match(r'^\s+(\d+): ', line)
    if m and name: last = int(m.group(1))
if name and last is not None: out.append((name, last))
for n, l in out:
    if rx is None or rx.search(n): print(f'{l+1:6d}+ {n}')
