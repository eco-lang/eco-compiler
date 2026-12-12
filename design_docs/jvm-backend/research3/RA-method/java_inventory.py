#!/usr/bin/env python3
"""RA-shapes, section 3: count the Java code's direct uses of the generic heap shapes.

Usage: python3 -I java_inventory.py /work/jvm OUT_DIR
Writes OUT_DIR/RA-shapes-java-inventory.tsv (file, pattern, count) and
OUT_DIR/RA-shapes-java-files.tsv (file, total, per-group totals, class).
Comments (// and /* */) are stripped before matching. The tuple-field pattern
(.a/.b/.c) is approximate: it counts `<expr>.a` etc. only in files that name
Tuple2 or Tuple3.
"""
import os
import re
import sys

PATTERNS = [
    # (group, name, regex)
    ("read", ".fields", r"\.fields\b"),
    ("build", "new Record(", r"\bnew\s+Record\s*\("),
    ("build", "new Custom(", r"\bnew\s+Custom\s*\("),
    ("build", "new Tuple2(", r"\bnew\s+Tuple2\s*\("),
    ("build", "new Tuple3(", r"\bnew\s+Tuple3\s*\("),
    ("build", "new Cons(", r"\bnew\s+Cons\s*\("),
    ("build", "Rt.record(", r"\bRt\.record\s*\("),
    ("build", "Rt.custom(", r"\bRt\.custom\s*\("),
    ("build", "Rt.tuple2(", r"\bRt\.tuple2\s*\("),
    ("build", "Rt.tuple3(", r"\bRt\.tuple3\s*\("),
    ("build", "Rt.cons(", r"\bRt\.cons\s*\("),
    ("list", ".head", r"\.head\b(?!\s*\()"),
    ("list", ".tail", r"\.tail\b(?!\s*\()"),
    ("read", ".tag", r"\.tag\b(?!\s*\()"),
    ("tuple", ".a/.b/.c (tuple files)", r"[\w\)\]]\.(?:a|b|c)\b(?!\s*\()"),
    ("test", "instanceof Record", r"\binstanceof\s+Record\b"),
    ("test", "instanceof Custom", r"\binstanceof\s+Custom\b"),
    ("test", "instanceof Tuple2", r"\binstanceof\s+Tuple2\b"),
    ("test", "instanceof Tuple3", r"\binstanceof\s+Tuple3\b"),
    ("test", "instanceof Cons", r"\binstanceof\s+Cons\b"),
    ("cast", "(Record)", r"\(\s*Record\s*\)"),
    ("cast", "(Custom)", r"\(\s*Custom\s*\)"),
    ("cast", "(Tuple2)/(Tuple3)", r"\(\s*Tuple[23]\s*\)"),
    ("cast", "(Cons)", r"\(\s*Cons\s*\)"),
    ("closure", "Closure.applied", r"\.applied\b"),
    ("box", "Rt.box*/unbox*", r"\bRt\.(?:un)?box(?:Int|Float|Char|Bool)\s*\("),
    ("box", "Long.valueOf", r"\bLong\.valueOf\s*\("),
    ("box", "Double.valueOf", r"\bDouble\.valueOf\s*\("),
    ("box", "ElmChar.of", r"\bElmChar\.of\s*\("),
    ("box", "(Long)/(Double)/(ElmChar) cast", r"\(\s*(?:Long|Double|ElmChar)\s*\)"),
    ("box", "instanceof Long/Double/ElmChar", r"\binstanceof\s+(?:Long|Double|ElmChar)\b"),
]

GROUP_ORDER = ["build", "read", "test", "cast", "list", "tuple", "closure", "box"]


def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    src = re.sub(r"//[^\n]*", "", src)
    # string literals: blank their contents so patterns inside text do not count
    src = re.sub(r'"(?:\\.|[^"\\\n])*"', '""', src)
    return src


def main():
    root, out = sys.argv[1], sys.argv[2]
    rows = []
    files = []
    for base in ("runtime/src", "kernel/src"):
        for d, _, fs in os.walk(os.path.join(root, base)):
            for f in sorted(fs):
                if f.endswith(".java"):
                    files.append(os.path.join(d, f))
    files.sort()
    per_file = []
    for path in files:
        rel = os.path.relpath(path, root)
        src = strip_comments(open(path, encoding="utf-8").read())
        tuple_file = re.search(r"\bTuple[23]\b", src) is not None
        counts = {}
        for group, name, rx in PATTERNS:
            if group == "tuple" and not tuple_file:
                continue
            n = len(re.findall(rx, src))
            if n:
                counts[(group, name)] = n
                rows.append((rel, name, n))
        if counts:
            g = {k: 0 for k in GROUP_ORDER}
            for (group, _), n in counts.items():
                g[group] += n
            total_shape = sum(v for k, v in g.items() if k != "box")
            per_file.append((rel, total_shape, g, len(src.splitlines())))
    with open(os.path.join(out, "RA-shapes-java-inventory.tsv"), "w") as fh:
        fh.write("file\tpattern\tcount\n")
        for r in rows:
            fh.write("%s\t%s\t%d\n" % r)
    per_file.sort(key=lambda x: -x[1])
    with open(os.path.join(out, "RA-shapes-java-files.tsv"), "w") as fh:
        fh.write("file\tlines\tshape_total\t" + "\t".join(GROUP_ORDER) + "\n")
        for rel, tot, g, lines in per_file:
            fh.write("%s\t%d\t%d\t%s\n" % (rel, lines, tot, "\t".join(str(g[k]) for k in GROUP_ORDER)))
    # summary
    tot = {}
    for rel, name, n in rows:
        tot[name] = tot.get(name, 0) + n
    for _, name, _ in PATTERNS:
        print("%-36s %6d" % (name, tot.get(name, 0)))
    print("files with any shape use:", sum(1 for p in per_file if p[1] > 0), "of", len(files))


if __name__ == "__main__":
    main()
