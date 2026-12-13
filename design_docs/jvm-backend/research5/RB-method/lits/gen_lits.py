#!/usr/bin/env python3
"""Generates the literal-holder startup test (RB report, A4): 12 classes L0..L11 holding every distinct
string literal of the compiler's M1 MLIR as `static final Object S<i> = Lit.of("...")` (a byte[] string
built in <clinit>), and J0..J11 holding the java.lang.String itself (baseline). Main.java times the
initialisation of all 12 in a fresh JVM.

usage: gen_lits.py <m1 text dump (ecoc --emit=mlir)> <out src dir>
then:  javac --release 27 -d classes <src>/*.java CandA.java Model.java Lit.java Main.java
       java -cp classes Main L ; java -cp classes Main J
"""
import re, sys

txt = open(sys.argv[1], encoding='utf-8', errors='surrogateescape').read()
out = sys.argv[2]
lit = re.compile(r'eco\.string_literal "((?:[^"\\]|\\.)*)"')


def dec(s):
    o = bytearray(); i = 0; b = s.encode('utf-8', 'surrogateescape')
    while i < len(b):
        if b[i] == 0x5c:
            n = b[i + 1:i + 3]
            if n[:1] in (b'\\', b'"'): o += n[:1]; i += 2
            elif n[:1] == b'n': o += b'\n'; i += 2
            elif n[:1] == b't': o += b'\t'; i += 2
            else: o.append(int(n, 16)); i += 3
        else: o.append(b[i]); i += 1
    return bytes(o).decode('utf-8', 'replace')


def jlit(s):
    o = []
    for ch in s:
        c = ord(ch)
        if ch == '"': o.append('\\"')
        elif ch == '\\': o.append('\\\\')
        elif 32 <= c < 127: o.append(ch)
        elif c < 32: o.append('\\%03o' % c)  # never \u000a: unicode escapes are processed before lexing
        elif c > 0xffff:
            c -= 0x10000; o.append('\\u%04x\\u%04x' % (0xd800 + (c >> 10), 0xdc00 + (c & 0x3ff)))
        else: o.append('\\u%04x' % c)
    return '"' + ''.join(o) + '"'


vals = list(dict.fromkeys(dec(m.group(1)) for m in lit.finditer(txt)))
K = 12; per = (len(vals) + K - 1) // K
for k in range(K):
    chunk = vals[k * per:(k + 1) * per]
    for prefix, factory in (('L', 'Lit.of'), ('J', 'Lit.java')):
        with open(f'{out}/{prefix}{k}.java', 'w') as f:
            f.write(f'final class {prefix}{k} {{\n    private {prefix}{k}() {{}}\n\n')
            for i, v in enumerate(chunk):
                f.write(f'    static final Object S{i} = {factory}({jlit(v)});\n')
            f.write('    static Object first() {\n        return S0;\n    }\n}\n')
print(len(vals), 'distinct literals,', per, 'per class')
