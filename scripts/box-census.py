#!/usr/bin/env python3
"""Reports the box census (plans/primitive-boxing-elimination.md step 0).

A run with ECO_BOX_CENSUS_OUT=<file> set writes one row per stack that boxed an Int, Float or Char:
`int<TAB>float<TAB>char<TAB>frame0 < frame1 < ...`, the frames named by `dladdr` where the dynamic symbol table
names them, as `module+0xoffset` where it does not (functions of an executable), and as a raw `0x...` address
where no module is known (JIT code).

    box-census.py [--binary NAME=PATH ...] [--by producer|site|stack|file] [--top N]
                  [--helpers REGEX] [--keep-ids] [--max N] [-o SYM.tsv] FILE.tsv [FILE.tsv ...]

--binary NAME=PATH  symbolize `NAME+0xOFF` frames against `nm -n --defined-only PATH` (repeatable)
--by producer       (default) the first frame that is not a boxing helper, and its caller
--by site           the first frame that is not a boxing helper
--by stack          whole stacks
--by file           per input file (a corpus run writes one file per test)
--helpers REGEX     frames to skip before the producer (default: the runtime's boxing helpers)
--keep-ids          keep specialization ids and closure-wrapper names (`_$_123`, `$sret`, `__closure_*`)
--max N             exit 1 when the total is above N
-o SYM.tsv          also write the symbolized rows

Always prints `total int float char`; exits 2 if the aggregate does not add up to the input.
"""

import argparse
import bisect
import collections
import os
import re
import subprocess
import sys

DEFAULT_HELPERS = (
    r"^(eco_alloc_(int|float|char)(_fast|_slow)?|eco_init_(int|float|char)_at|eco_box_census_note"
    r"|Elm::alloc::(allocInt|allocFloat|allocChar|boxElement)\b.*"
    r"|Elm::DirectCall::box\b.*"
    r"|Elm::(dyn::)?(HeapStore|DirectStore)::box\b.*"
    r"|Elm::snapshot::SnapshotStore::box\b.*)$"
)


class Symbols:
    """The defined text symbols of one module, for address lookups."""

    def __init__(self, path):
        self.addrs = []
        self.names = []
        self.base = self._load_base(path)
        out = subprocess.run(["nm", "-n", "--defined-only", path], capture_output=True, text=True, check=True).stdout
        for line in out.splitlines():
            parts = line.split(None, 2)
            if len(parts) == 3 and parts[1] in "tTwW":
                self.addrs.append(int(parts[0], 16))
                self.names.append(parts[2])
        self.demangled = {}

    @staticmethod
    def _load_base(path):
        # The lowest PT_LOAD p_vaddr, page-aligned: 0 for a position-independent executable.
        try:
            out = subprocess.run(["readelf", "-lW", path], capture_output=True, text=True, check=True).stdout
        except (OSError, subprocess.CalledProcessError):
            return 0
        vaddrs = [int(l.split()[2], 16) for l in out.splitlines() if l.strip().startswith("LOAD")]
        return (min(vaddrs) & ~0xFFF) if vaddrs else 0

    def lookup(self, offset):
        # A return address points after the call: look up the byte before it.
        i = bisect.bisect_right(self.addrs, offset - 1 + self.base) - 1
        if i < 0:
            return None
        return self.names[i]


def demangle_all(names):
    names = sorted(set(n for n in names if n.startswith("_Z")))
    if not names:
        return {}
    try:
        out = subprocess.run(["c++filt"], input="\n".join(names), capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return {}
    return dict(zip(names, out.splitlines()))


FRAME_OFFSET = re.compile(r"^(?P<mod>.+)\+0x(?P<off>[0-9a-fA-F]+)$")


def normalize(name, keep_ids):
    if keep_ids:
        return name
    name = re.sub(r"^__closure_wrapper_typed_", "", name)
    name = re.sub(r"^__closure_sat_", "", name)
    name = re.sub(r"_n\d+(_r[ifc])?$", "", name)
    name = re.sub(r"\$cap(_n\d+)?", "", name)
    name = re.sub(r"\$sret", "", name)
    name = re.sub(r"_\$_\d+", "", name)
    return name


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--binary", action="append", default=[])
    ap.add_argument("--by", default="producer", choices=["producer", "site", "stack", "file"])
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--helpers", default=DEFAULT_HELPERS)
    ap.add_argument("--keep-ids", action="store_true")
    ap.add_argument("--max", type=int)
    ap.add_argument("-o", dest="out")
    ap.add_argument("files", nargs="+")
    args = ap.parse_args()

    symbols = {}
    for spec in args.binary:
        name, _, path = spec.partition("=")
        symbols[name] = Symbols(path)
    helpers = re.compile(args.helpers)

    rows = []   # (file, [int, float, char], [frames])
    raw_total = [0, 0, 0]
    for path in args.files:
        with open(path) as f:
            for k, line in enumerate(f):
                if k == 0 and line.startswith("int\t"):
                    continue
                parts = line.rstrip("\n").split("\t", 3)
                if len(parts) < 4:
                    continue
                counts = [int(x) for x in parts[:3]]
                for i in range(3):
                    raw_total[i] += counts[i]
                rows.append((os.path.basename(path), counts, parts[3].split(" < ") if parts[3] else []))

    def symbolize(frame):
        m = FRAME_OFFSET.match(frame)
        if m and m.group("mod") in symbols:
            found = symbols[m.group("mod")].lookup(int(m.group("off"), 16))
            if found:
                return found
        if frame.startswith("0x"):
            return "<jit>"
        return frame

    raw_names = [symbolize(fr) for _, _, frames in rows for fr in frames]
    dem = demangle_all(raw_names)
    sym_rows = []
    for fname, counts, frames in rows:
        names = [normalize(dem.get(n, n), args.keep_ids) for n in (symbolize(fr) for fr in frames)]
        sym_rows.append((fname, counts, names))

    if args.out:
        with open(args.out, "w") as f:
            f.write("file\tint\tfloat\tchar\tstack\n")
            for fname, counts, names in sym_rows:
                f.write(f"{fname}\t{counts[0]}\t{counts[1]}\t{counts[2]}\t{' < '.join(names)}\n")

    agg = collections.defaultdict(lambda: [0, 0, 0])
    for fname, counts, names in sym_rows:
        i = 0
        while i < len(names) and helpers.match(names[i]):
            i += 1
        site = names[i] if i < len(names) else "?"
        caller = names[i + 1] if i + 1 < len(names) else "?"
        if args.by == "producer":
            key = f"{site}  <=  {caller}"
        elif args.by == "site":
            key = site
        elif args.by == "stack":
            key = " < ".join(names)
        else:
            key = fname
        for j in range(3):
            agg[key][j] += counts[j]

    agg_total = [sum(v[j] for v in agg.values()) for j in range(3)]
    total = sum(raw_total)
    print(f"total {total} int {raw_total[0]} float {raw_total[1]} char {raw_total[2]}")
    for key, v in sorted(agg.items(), key=lambda kv: -sum(kv[1]))[: args.top]:
        n = sum(v)
        share = 100.0 * n / total if total else 0.0
        print(f"{n:9d} {share:5.1f}%  int {v[0]} float {v[1]} char {v[2]}  {key}")
    if agg_total != raw_total:
        print(f"box-census: aggregate {agg_total} differs from the input {raw_total}", file=sys.stderr)
        return 2
    if args.max is not None and total > args.max:
        print(f"box-census: {total} boxes, more than --max {args.max}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
