#!/usr/bin/env python3
"""Rewrite the bytes-family span ops of a fused-encoder JVM-profile text MLIR into kernel calls that
eco-jvmc already lowers, so the rest of the program goes through the real eco-jvmc unchanged.

A bytes cursor becomes an i64 (the write position); the buffer stays the !eco.value the alloc returns
(an ElmBytes, or Empty for 0 bytes). This is the helper-call lowering proposed for eco-jvmc, done as a
text rewrite for measurement only:

  %B, %C = eco.span.alloc(%n)            -> %B = eco.call @Eco_Kernel_R2span_alloc(%n) ; %C = 0 : i64
  %R = eco.span.write_scalar(%B, %C, %v) -> %R = eco.call @Eco_Kernel_R2span_put<S><E>(%B, %C, %v) : i64
  %R = eco.span.write(%B, %C, %v)        -> %R = eco.call @Eco_Kernel_R2span_putU8(%B, %C, %v)
  %R = eco.string.utf8_encode(%C, %s)    -> %R = eco.call @Eco_Kernel_R2span_utf8Encode(%B, %C, %s)
                                            (%B: the buffer of the nearest preceding alloc in the function)
  %w = eco.string.utf8_width(%s)         -> %w = eco.call @Eco_Kernel_R2span_utf8Width(%s) : i32
  eco.span.finish(...)                   -> removed
Usage: rewrite_spans.py in.mlir out.mlir
"""
import re
import sys

CUR = '!eco.span.cursor<bytes, u8>'
SCALAR = {1: 'U16', 2: 'U16', 3: 'U32', 4: 'U32', 5: 'F32', 6: 'F64'}
ENDIAN = {0: 'LE', 1: 'BE'}

decls = {}  # name -> (param types, result type)


def call(res, args, argtys, name, resty):
    decls[name] = (argtys, resty)
    return f'{res} = "eco.call"({", ".join(args)}) <{{callee = @{name}}}> : ({", ".join(argtys)}) -> {resty}\n'


def main():
    src, dst = sys.argv[1], sys.argv[2]
    out = []
    last_buf = None
    counts = {}
    C = re.escape(CUR)
    with open(src) as f:
        for line in f:
            if line.startswith('  func.func'):
                last_buf = None
            ind = line[:len(line) - len(line.lstrip())]
            m = re.match(r'\s*(%\S+), (%\S+) = eco\.span\.alloc (%\S+) : i32 -> !eco\.value, ' + C, line)
            if m:
                b, c, n = m.groups()
                last_buf = b
                out.append(ind + call(b, [n], ['i32'], 'Eco_Kernel_R2span_alloc', '!eco.value'))
                out.append(ind + f'{c} = arith.constant 0 : i64\n')
                counts['alloc'] = counts.get('alloc', 0) + 1
                continue
            m = re.match(r'\s*(%\S+) = eco\.span\.write_scalar (%\S+), (%\S+), (%\S+) (u16|i16|u32|i32|f32|f64)\((le|be)\) : (i64|f64) -> ' + C, line)
            if m:
                r, b, c, v, s, e, vt = m.groups()
                sc = {'u16': 'U16', 'i16': 'U16', 'u32': 'U32', 'i32': 'U32', 'f32': 'F32', 'f64': 'F64'}[s]
                name = f'Eco_Kernel_R2span_put{sc}{e.upper()}'
                out.append(ind + call(r, [b, c, v], ['!eco.value', 'i64', vt], name, 'i64'))
                counts['write_scalar'] = counts.get('write_scalar', 0) + 1
                continue
            m = re.match(r'\s*(%\S+) = eco\.span\.write (%\S+), (%\S+), (%\S+) : i64, ' + C, line)
            if m:
                r, b, c, v = m.groups()
                out.append(ind + call(r, [b, c, v], ['!eco.value', 'i64', 'i64'], 'Eco_Kernel_R2span_putU8', 'i64'))
                counts['write'] = counts.get('write', 0) + 1
                continue
            m = re.match(r'\s*(%\S+) = eco\.string\.utf8_encode (%\S+), (%\S+) : \(!eco\.value\) -> ' + C, line)
            if m:
                r, c, s = m.groups()
                assert last_buf, line
                out.append(ind + call(r, [last_buf, c, s], ['!eco.value', 'i64', '!eco.value'], 'Eco_Kernel_R2span_utf8Encode', 'i64'))
                counts['utf8_encode'] = counts.get('utf8_encode', 0) + 1
                continue
            m = re.match(r'\s*(%\S+) = eco\.string\.utf8_width (%\S+) : !eco\.value -> i32', line)
            if m:
                r, s = m.groups()
                out.append(ind + call(r, [s], ['!eco.value'], 'Eco_Kernel_R2span_utf8Width', 'i32'))
                counts['utf8_width'] = counts.get('utf8_width', 0) + 1
                continue
            if re.match(r'\s*eco\.span\.finish ', line):
                counts['finish'] = counts.get('finish', 0) + 1
                continue
            if CUR in line and not re.search(r'scf\.|\^bb', line):
                raise SystemExit('unhandled: ' + line[:200])
            if re.search(r'eco\.bytes\.|eco\.span\.(?!length|cursor)', line):
                raise SystemExit('unhandled: ' + line[:200])
            out.append(line.replace(CUR, 'i64'))
    zero = {'i64': ('%c0 = arith.constant 0 : i64', '%c0'),
            'i32': ('%c0 = arith.constant 0 : i32', '%c0'),
            '!eco.value': ('%c0 = eco.constant Empty : !eco.value', '%c0')}
    text = []
    for name, (argtys, resty) in sorted(decls.items()):
        args = ', '.join(f'%arg{i}: {t}' for i, t in enumerate(argtys))
        z, v = zero[resty]
        text.append(f'  func.func private @{name}({args}) -> {resty} attributes {{is_kernel = true}} {{\n')
        text.append(f'    {z}\n')
        text.append(f'    eco.return {v} : {resty}\n')
        text.append('  }\n')
    close = len(out) - 1
    while out[close].strip() != '}':
        close -= 1
    out[close:close] = text
    with open(dst, 'w') as f:
        f.writelines(out)
    print(counts, file=sys.stderr)


main()
