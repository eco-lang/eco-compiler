#!/usr/bin/env python3
"""jvm-compare-lowerings.py — compare two jars of the same program built by two JVM lowering
pipelines (plans/jvm-phase3-05-conversion.md gates): the member lists (classes, their access
flags, super class, interfaces, fields and methods with descriptors and flags) must be identical;
the code sizes are reported (total, per method, the largest methods, the methods that grew most).

Usage:
  jvm-compare-lowerings.py BASE.jar NEW.jar [--quiet]          one program
  jvm-compare-lowerings.py --pairs FILE [--report OUT]          many: lines "name<TAB>base.jar<TAB>new.jar"

Exit status 1 when a member list differs. Class files are parsed directly (JVMS 4), no javap.
"""
import struct
import sys
import zipfile


def parse_class(data):
    """Returns (this, super, access, interfaces, fields, methods) with methods as
    (access, name, descriptor, code_length)."""
    pos = 8
    (cp_count,) = struct.unpack_from('>H', data, pos)
    pos += 2
    cp = [None] * cp_count
    i = 1
    while i < cp_count:
        tag = data[pos]
        pos += 1
        if tag == 1:
            (ln,) = struct.unpack_from('>H', data, pos)
            cp[i] = ('utf8', data[pos + 2:pos + 2 + ln].decode('utf-8', 'surrogateescape'))
            pos += 2 + ln
        elif tag in (3, 4):
            pos += 4
        elif tag in (5, 6):
            pos += 8
            i += 1
        elif tag == 7:
            (idx,) = struct.unpack_from('>H', data, pos)
            cp[i] = ('class', idx)
            pos += 2
        elif tag in (8, 16, 19, 20):
            pos += 2
        elif tag in (9, 10, 11, 12, 17, 18):
            pos += 4
        elif tag == 15:
            pos += 3
        else:
            raise ValueError('bad constant tag %d' % tag)
        i += 1

    def utf8(idx):
        return cp[idx][1]

    def cls(idx):
        return utf8(cp[idx][1]) if idx else ''

    access, this_i, super_i, n_if = struct.unpack_from('>HHHH', data, pos)
    pos += 8
    ifaces = []
    for _ in range(n_if):
        (k,) = struct.unpack_from('>H', data, pos)
        ifaces.append(cls(k))
        pos += 2

    def members(pos, with_code):
        (n,) = struct.unpack_from('>H', data, pos)
        pos += 2
        out = []
        for _ in range(n):
            acc, name_i, desc_i, n_attr = struct.unpack_from('>HHHH', data, pos)
            pos += 8
            code_len = 0
            for _ in range(n_attr):
                an, alen = struct.unpack_from('>HI', data, pos)
                if with_code and utf8(an) == 'Code':
                    (code_len,) = struct.unpack_from('>I', data, pos + 6 + 4)
                pos += 6 + alen
            out.append((acc, utf8(name_i), utf8(desc_i), code_len))
        return pos, out

    pos, fields = members(pos, False)
    pos, methods = members(pos, True)
    return cls(this_i), cls(super_i), access, ifaces, fields, methods


def read_jar(path):
    classes = {}
    with zipfile.ZipFile(path) as z:
        for n in sorted(z.namelist()):
            if n.endswith('.class'):
                classes[n[:-6]] = parse_class(z.read(n))
    return classes


def member_list(classes):
    lines = []
    for name, (this, sup, acc, ifaces, fields, methods) in sorted(classes.items()):
        lines.append('class %s %04x extends %s implements %s' % (this, acc, sup, ','.join(ifaces)))
        for (a, n, d, _) in fields:
            lines.append('  field %04x %s %s' % (a, n, d))
        for (a, n, d, _) in methods:
            lines.append('  method %04x %s %s' % (a, n, d))
    return lines


def sizes(classes):
    out = {}
    for name, (_, _, _, _, _, methods) in classes.items():
        for (_, n, d, ln) in methods:
            out[name + '.' + n + d] = ln
    return out


def compare(base, new):
    a, b = read_jar(base), read_jar(new)
    same_members = member_list(a) == member_list(b)
    sa, sb = sizes(a), sizes(b)
    return same_members, sa, sb


def main(argv):
    if len(argv) >= 3 and argv[1] == '--pairs':
        pairs = [l.rstrip('\n').split('\t') for l in open(argv[2]) if l.strip()]
        report = argv[argv.index('--report') + 1] if '--report' in argv else None
        tot_a = tot_b = 0
        bad = []
        per_method = []
        largest = 0
        largest_name = ''
        for name, ja, jb in pairs:
            ok, sa, sb = compare(ja, jb)
            if not ok:
                bad.append(name)
            tot_a += sum(sa.values())
            tot_b += sum(sb.values())
            for m, v in sb.items():
                if v > largest:
                    largest, largest_name = v, name + ':' + m
                if m in sa:
                    per_method.append((name + ':' + m, sa[m], v))
        grow = sorted((p for p in per_method if p[1] > 0 and p[2] > p[1] * 1.10 and p[2] - p[1] >= 8),
                      key=lambda p: p[2] - p[1], reverse=True)
        buckets = [0, 64, 256, 1024, 4096, 16384, 32768, 60000, 65536]
        hist = [0] * len(buckets)
        for p in per_method:
            for i in range(len(buckets) - 1, -1, -1):
                if p[2] >= buckets[i]:
                    hist[i] += 1
                    break
        lines = ['programs: %d, member lists differ: %d %s' % (len(pairs), len(bad), ' '.join(bad[:20])),
                 'code bytes: base %d, new %d (%.2f%%)' % (tot_a, tot_b, 100.0 * tot_b / max(tot_a, 1)),
                 'largest new method: %d bytes (%s)' % (largest, largest_name),
                 'size distribution (new, by method): ' +
                 ', '.join('>=%d: %d' % (buckets[i], hist[i]) for i in range(len(buckets))),
                 'methods growing > 10%% (and >= 8 bytes): %d' % len(grow)]
        for p in grow[:40]:
            lines.append('  %s: %d -> %d' % p)
        text = '\n'.join(lines) + '\n'
        sys.stdout.write(text)
        if report:
            with open(report, 'w') as f:
                f.write(text)
                for p in grow:
                    f.write('grow\t%s\t%d\t%d\n' % p)
        return 1 if bad else 0
    ok, sa, sb = compare(argv[1], argv[2])
    if '--quiet' not in argv:
        print('members %s; code bytes %d -> %d' % ('identical' if ok else 'DIFFER', sum(sa.values()), sum(sb.values())))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
