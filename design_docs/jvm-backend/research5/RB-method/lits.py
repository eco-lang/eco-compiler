import re, sys, collections
txt = open(sys.argv[1], encoding='utf-8', errors='surrogateescape').read()
lit = re.compile(r'eco\.string_literal "((?:[^"\\]|\\.)*)"')
def dec(s):
    out = bytearray(); i = 0
    b = s.encode('utf-8', 'surrogateescape')
    while i < len(b):
        if b[i] == 0x5c:
            n = b[i+1:i+3]
            if n[:1] in (b'\\', b'"'): out += n[:1]; i += 2
            elif n[:1] == b'n': out += b'\n'; i += 2
            elif n[:1] == b't': out += b'\t'; i += 2
            else: out.append(int(n, 16)); i += 3
        else: out.append(b[i]); i += 1
    return bytes(out)
vals = [dec(m.group(1)) for m in lit.finditer(txt)]
c = collections.Counter(vals)
tot = len(vals); distinct = len(c)
empty = c.get(b'', 0)
nonascii = [v for v in c if any(x > 127 for x in v)]
units = lambda v: len(v.decode('utf-8', 'replace').encode('utf-16-le')) // 2
print('total literal ops', tot)
print('distinct', distinct)
print('empty-literal ops', empty)
print('bytes total (UTF-8, all ops)', sum(len(v) for v in vals))
print('bytes distinct (UTF-8)', sum(len(v) for v in c))
print('distinct non-ASCII', len(nonascii), 'bytes', sum(len(v) for v in nonascii))
lens = sorted(len(v) for v in c)
print('distinct length median/p90/max', lens[len(lens)//2], lens[int(len(lens)*.9)], lens[-1])
print('distinct with length 1', sum(1 for v in c if len(v) == 1))
pats = re.findall(r'string_patterns = \[([^\]]*)\]', txt)
print('case-on-string ops', len(pats), 'patterns', sum(p.count('"')//2 for p in pats))
# per function
funcs = re.split(r'\n\s*(?:func\.func|eco\.func)\b', txt)
per = [len(lit.findall(f)) for f in funcs]
withl = [p for p in per if p]
print('functions', len(per), 'with literals', len(withl), 'max per fn', max(per))
print('top repeated', [(k.decode()[:20], n) for k, n in c.most_common(12)])
