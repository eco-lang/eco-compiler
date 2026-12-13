#!/usr/bin/env python3
"""List kernel aliases (`name = Elm.Kernel.X.y` / `Eco.Kernel.X.y`) whose annotation takes a function
argument. Usage: ho_kernels.py SRC_DIR... ; prints TSV kernel, alias, annotation."""
import os, re, sys
seen = {}
for root in sys.argv[1:]:
    for d, _, fs in os.walk(root):
        for f in fs:
            if not f.endswith(".elm"):
                continue
            txt = open(os.path.join(d, f), errors="replace").read()
            for m in re.finditer(r"^([a-z]\w*) :((?:.|\n(?=\s))*?)\n\1[^\n=]*=\s*\n?\s*((?:Elm|Eco)\.Kernel\.\w+\.\w+)\s*$", txt, re.M):
                name, ann, k = m.group(1), " ".join(m.group(2).split()), m.group(3)
                if re.search(r"\([^()]*->", ann):
                    seen.setdefault(k, (name, ann, os.path.relpath(os.path.join(d, f), root)))
for k, (n, a, p) in sorted(seen.items()):
    print("%s\t%s\t%s\t%s" % (k, n, a, p))
