#!/usr/bin/env python3
"""Every configuration field code generation reads is covered by Config.hash.

The MLIR fragment cache keys every unit on a stamp that includes `Config.hash`
(plans/incremental-front-end-04-mlir-fragment-cache.md, "The reuse check:
slices", step C3). A setting that code generation reads but the hash does not
cover would let a fragment generated under one value be reused under another.

The check: every `ecoConfig.<path>` and `config.<path>` read under
compiler/src/Compiler/GenerateMlir must be covered by a `cfg.<path>` in the
body of `Config.hash`, either the same path or a prefix of it (a whole record
given to a token function, as `cfg.repr` is). The paths in NOT_OUTPUT change
nothing that is emitted and are exempt, each with its reason.

usage: check-config-hash-coverage.py <repo root>
"""

import os
import re
import sys

# Paths read under GenerateMlir that change no emitted byte.
NOT_OUTPUT = {
    "endEarly": "whether a build with nothing changed writes the kept output (Compiler.Pipeline.KeptOutput), which is the one it would make",
    "incremental": "whether the fragment cache is used at all (Slices.unitCacheMode); a unit from it is the unit code generation makes",
    "names": "passed whole to typeDescsOn and bundleOn, whose fields have tokens",
    "hashedCensus": "counts for --stats only",
    "names.dump": "a report file (names dump)",
    "names.unitsDump": "a report file (unit dump)",
    "names.slicesDump": "a report file (slice dump)",
    "names.unitCache": "the fragment cache itself: a unit from it is the unit code generation makes (check-unit-cache.py)",
    "names.specState": "the solver's state file: a node from it is the node the solver makes (check-state-file.py)",
    "names.facts": "what is written beside the state file for a later build; nothing reads it to make output",
    "test": "taken whole by Slices.stamp to leave the two shuffle settings out of Config.hash (the output must not depend on them); any other read needs its field's own entry",
    "test.inject": "faults on purpose; the fragment cache is off with it",
    "test.permutePicks": "a probe whose every value must give the same bytes (the order-shuffle gate checks it)",
    "test.itemTimes": "times the solver's work items; the output is that of a run without it",
    "test.loopCheck": "checks of the solver's loop; the output is that of a run without them (check-loop.sh compares it)",
    "test.loopSample": "how many specs those checks take",
    "test.loopDump": "where those checks write their rows",
}

# Covered paths that are too broad to cover their fields by prefix: `cfg.names`
# is only passed to typeDescsOn and bundleOn.
NOT_A_PREFIX = {"names"}


def hash_body(config_src):
    start = config_src.index("\nhash : EcoConfig -> String")
    rest = config_src[start + 1:]
    m = re.search(r"\n[a-z][A-Za-z0-9_]* :", rest[10:])
    return rest[: 10 + m.start()] if m else rest


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else "."
    src = os.path.join(root, "compiler", "src")
    with open(os.path.join(src, "Compiler", "Config.elm"), encoding="utf-8") as f:
        body = hash_body(f.read())
    covered = {p.lstrip(".") for p in re.findall(r"\bcfg((?:\.[a-zA-Z]+)+)", body)}

    reads = {}
    gen = os.path.join(src, "Compiler", "GenerateMlir")
    for dirpath, _, files in os.walk(gen):
        for name in sorted(files):
            if not name.endswith(".elm"):
                continue
            path = os.path.join(dirpath, name)
            with open(path, encoding="utf-8") as f:
                for lineno, line in enumerate(f, 1):
                    code = line.split("--", 1)[0]
                    for m in re.finditer(r"\b(?:ecoConfig|config)((?:\.[a-zA-Z]+)+)", code):
                        p = m.group(1).lstrip(".")
                        reads.setdefault(p, f"{os.path.relpath(path, root)}:{lineno}")

    def is_covered(p):
        if p in covered or p in NOT_OUTPUT:
            return True
        parts = p.split(".")
        for i in range(1, len(parts)):
            prefix = ".".join(parts[:i])
            if prefix in covered and prefix not in NOT_A_PREFIX:
                return True
        return False

    missing = sorted(p for p in reads if not is_covered(p))
    if missing:
        print("check-config-hash-coverage: configuration read by code generation without a Config.hash token:")
        for p in missing:
            print(f"  {p}  (first read at {reads[p]})")
        print("Add a token to Config.hash, or, if it changes no emitted byte, list it in NOT_OUTPUT with the reason.")
        return 1
    print(f"check-config-hash-coverage: OK ({len(reads)} paths read under GenerateMlir)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
