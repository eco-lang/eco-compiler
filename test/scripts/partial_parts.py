#!/usr/bin/env python3
"""Says where the parts that a partial run made differ from those that the build wrote (names.facts with the value partial).

When the check of a partial run fails, the build writes the file of each part that differs, as the partial run made it, to OUTPUT.partial.0,
OUTPUT.partial.1, ... (Builder/Generate.elm, checkPartial). This reads them, finds the part of the same label in the caches under FOLDER, and prints
the rows that are not the same.

usage: partial_parts.py FOLDER OUTPUT [MOST]
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import facts_files


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    folder, output = sys.argv[1], sys.argv[2]
    most = int(sys.argv[3]) if len(sys.argv) == 4 else 12
    facts = facts_files.load(folder)
    if facts is None:
        sys.exit("the build did not leave an index with all of its parts")
    symbols = facts_files.symbols_in(facts)
    i = 0
    while os.path.exists(f"{output}.partial.{i}"):
        with open(f"{output}.partial.{i}", "rb") as f:
            data = f.read()
        i += 1
        symbols.update(facts_files.symbols_in({"x": data}))
        label, ours, _ = facts_files.part_of(data, symbols)
        if label not in facts:
            print(f"{label}: the build has no such part")
            continue
        _, theirs, _ = facts_files.part_of(facts[label], symbols)
        keys = [k for k in list(ours) + [k for k in theirs if k not in ours] if ours.get(k) != theirs.get(k)]
        print(f"{label}: {len(keys)} of {len(set(ours) | set(theirs))} entries differ")
        for k in keys[:most]:
            u, v = str(ours.get(k)), str(theirs.get(k))
            at = next((j for j, (p, q) in enumerate(zip(u, v)) if p != q), min(len(u), len(v)))
            print(f"    {k}:\n        partial ...{u[max(0, at - 100):at + 160]}...\n        build   ...{v[max(0, at - 100):at + 160]}...")
    if i == 0:
        print("no part of a partial run next to the output")


if __name__ == "__main__":
    main()
