#!/usr/bin/env python3
"""RA-shapes baseline: allocation share by class and, for Object[] and boxes, by allocating frame.
Usage: jfr print --json --stack-depth 6 --events jdk.ObjectAllocationSample x.jfr > x.json
       python3 -I jfr_alloc.py x.json"""
import json, sys
from collections import Counter
d = json.load(open(sys.argv[1]))
ev = d["recording"]["events"]
by_cls = Counter()
by_site = Counter()
total = 0
def frame_name(f):
    m = f.get("method", {})
    t = m.get("type", {}).get("name", "?")
    return "%s.%s" % (t.replace("/", "."), m.get("name", "?"))
for e in ev:
    v = e["values"]
    w = v.get("weight", 0)
    cls = v.get("objectClass", {}).get("name", "?").replace("/", ".")
    if cls.startswith("[L") and cls.endswith(";"):
        cls = cls[2:-1] + "[]"
    total += w
    by_cls[cls] += w
    if cls in ("java.lang.Object[]", "java.lang.Long", "java.lang.Double", "eco.runtime.ElmChar"):
        frames = (v.get("stackTrace") or {}).get("frames") or []
        # first frame outside java.* / jdk.*: the caller that asked for the allocation
        site = "?"
        for f in frames:
            n = frame_name(f)
            if not (n.startswith("java.") or n.startswith("jdk.")):
                site = n
                break
        by_site[(cls, site)] += w
print("total sampled weight %.1f MB, %d events" % (total / 1e6, len(ev)))
print("\nby class")
for k, w in by_cls.most_common(25):
    print("%6.2f%%  %10.1f MB  %s" % (100.0 * w / total, w / 1e6, k))
print("\nObject[] / boxes by first non-JDK frame")
for (c, s), w in by_site.most_common(40):
    print("%6.2f%%  %-22s %s" % (100.0 * w / total, c, s))

# Object[] grouped by who allocates it
groups = Counter()
for (c, s), w in by_site.items():
    if c != "java.lang.Object[]":
        continue
    if s.startswith("eco.runtime.Closure."):
        g = "Closure.apply* (argument and slot arrays)"
    elif s.startswith("eco.runtime.ListOps."):
        g = "ListOps (list templates)"
    elif s.startswith("eco.kernel.elm.JsArray."):
        g = "JsArray kernel"
    elif s.startswith("eco.runtime.Structural.") or s.startswith("eco.runtime.Printer."):
        g = "Structural/Printer"
    elif s.startswith("eco.program."):
        g = "generated code (Custom/Record field arrays, papCreate captures, apply>4 args)"
    elif s.startswith("eco.kernel."):
        g = "other kernels"
    else:
        g = "other: " + s
    groups[g] += w
print("\nObject[] by allocator group")
for g, w in groups.most_common():
    print("%6.2f%%  %s" % (100.0 * w / total, g))
