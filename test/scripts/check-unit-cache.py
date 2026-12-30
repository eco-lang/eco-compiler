#!/usr/bin/env python3
"""The gate of the MLIR fragment cache on disk (plans/incremental-front-end-04-mlir-fragment-cache.md, C4 and C5).

Every program is compiled to a bundle with the cache off, which is the reference. Then, with `names.unitCache` on in
the mode under test, every build below must succeed and write the reference's bytes:

  cold      an empty cache: every unit is written (and in `verify` mode read back)
  warm      the same again: every unit is found
  poison    a random part of the cache's files damaged, once for each kind of damage: cut short, emptied, one bit
            changed, a byte added, two files of a kind swapped, an entry and a fragment swapped, removed. Each
            damaged file is found out and counts as missing.
  healed    after each poisoning, every unit is found again: what was damaged was written again
  blocked   a file stands where the cache's directory should be: the build goes on without a cache

With --edits, in `on` mode, each edit of test/read-set/edits.json is made to test/read-set/program with a warm cache
and the output compared with a build of the edited program with the cache off (gate G1), and the edit is then built once more in `verify` mode
(gate G2), which fails if a unit has another fragment than the cache has under its key. The same is done with the edits of
test/layout-set, each of which changes the layout of a type and must change the output
(plans/incremental-build-costs-05-layout-in-slices.md, LS3). An edit can name modules under `cached`, whose units must all be
found in the cache, and settings under `config`, with which the program is then compiled before the edit and after it.

With --edit-set NAME only the edits of test/NAME are made. PROGRAM `none` leaves the programs out.

usage: check-unit-cache.py --eco ECO --out DIR [--mode verify|on] [--build optimized|dev] [--edits [--edit-set NAME]] [--seed N] [SUITE/PROGRAM ...]

Exit 0 iff every build was as described. Local only (CMake target `unit-cache`).
"""

import argparse
import json
import os
import random
import re
import shutil
import subprocess
import sys
import time

# An optimized build keeps caches only when it is asked to (the setting `incremental`), and this gate is about them.
os.environ["ECO_INCREMENTAL"] = "1"

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

PROGRAMS = [
    "eco-elm/FunctionParameterSetShapesTest",
    "elm/PortEchoTest",
    "elm/HelloTest",
    "elm-bytes/BytesLargeHeterogeneousBufferTest",
]


# The edited programs: the folder below test, and the options that the program needs.
EDIT_SETS = {
    "read-set": ("--kernel-package", "eco/readset"),
    "layout-set": (),
}


class Gate:
    def __init__(self, args):
        self.args = args
        self.failures = 0
        self.rng = random.Random(args.seed)
        self.run_id = f"unit-cache-{os.getpid()}"

    def fail(self, what):
        self.failures += 1
        print("FAIL " + what, flush=True)

    def build(self, cwd, main, tag, cache, workdir, extra=(), slices=None, config=None):
        """Compiles `main` in `cwd`, writing the slice dump to the file `slices` if one is given, with the settings `config` too; returns (bundle bytes or None, CACHE counts, log)."""
        cfg = os.path.join(workdir, f"{cache}.json")
        with open(cfg, "w", encoding="utf-8") as f:
            json.dump({"names": {"unitCache": cache, "specState": "off", **({"slicesDump": slices} if slices else {})}, **(config or {})}, f)
        out = os.path.join(workdir, "out.mlir")
        if os.path.exists(out):
            os.remove(out)
        flags = ["--optimize", "--debug"] if self.args.build == "optimized" else []
        cmd = [self.args.eco, "make", main, *flags, *extra, "--stats", "--config", cfg]
        for name, d in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")):
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        cmd += [f"--builddir={self.run_id}", f"--output={out}"]
        r = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1200)
        log = r.stdout.decode("utf-8", "replace")
        with open(os.path.join(workdir, f"{tag}.log"), "w", encoding="utf-8") as f:
            f.write(log)
        m = re.search(r"^CACHE (.*)$", log, re.M)
        counts = {k: int(v) for k, v in (p.split("=") for p in m.group(1).split())} if m else None
        if r.returncode != 0 or not os.path.exists(out):
            return None, counts, log
        with open(out, "rb") as f:
            return f.read(), counts, log

    def expect(self, name, ref, got, want):
        """`want` is a list of (description, predicate on the counts)."""
        data, counts, log = got
        if data is None:
            self.fail(f"{name}: the build failed: {log.strip().splitlines()[-1:] }")
        elif data != ref:
            self.fail(f"{name}: the output differs from the build with the cache off")
        elif counts is None and want is not None:
            self.fail(f"{name}: no CACHE line")
        elif want is None and counts is not None:
            self.fail(f"{name}: a cache was used")
        else:
            for text, ok in want or []:
                if not ok(counts):
                    self.fail(f"{name}: expected {text}, got {counts}")
        return counts

    def cache_dir(self, cwd):
        base = os.path.join(cwd, "eco-stuff")
        found = []
        for ver in sorted(os.listdir(base)):
            for sub in ("", "dev"):
                d = os.path.join(base, ver, self.run_id, sub, "mlir-cache")
                if os.path.lexists(d):
                    found.append(d)
        assert len(found) == 1, found
        return found[0]

    def files(self, cache):
        entries, frags = [], []
        for d, _, names in os.walk(cache):
            for n in names:
                p = os.path.join(d, n)
                if n.endswith(".ecuk"):
                    entries.append(p)
                elif n.endswith(".mlirbc"):
                    frags.append(p)
                elif n != "FORMAT" and not n.endswith(".ecum"):  # the manifests: check-store-sweep.py
                    self.fail(f"a stray file in the cache: {p}")
        return sorted(entries), sorted(frags)

    def poison(self, cache, kind):
        """Damages files of the cache; returns how many."""
        entries, frags = self.files(cache)
        pick = lambda xs: self.rng.sample(xs, max(1, len(xs) // 3))
        read = lambda p: open(p, "rb").read()

        def write(p, data):
            with open(p, "wb") as f:
                f.write(data)

        some = pick(entries) + pick(frags)
        if kind in ("swap", "cross"):
            pairs = [(xs[i], xs[i + 1]) for xs in (entries, frags) for i in range(0, len(xs) - 1, 2)] if kind == "swap" else list(zip(pick(entries), pick(frags)))
            for a, b in pairs:
                da, db = read(a), read(b)
                write(a, db)
                write(b, da)
            return 2 * len(pairs)
        for p in some:
            data = read(p)
            if kind == "cut":
                write(p, data[: self.rng.randrange(1, len(data))])
            elif kind == "empty":
                write(p, b"")
            elif kind == "bit":
                i = self.rng.randrange(len(data))
                write(p, data[:i] + bytes([data[i] ^ (1 << self.rng.randrange(8))]) + data[i + 1:])
            elif kind == "longer":
                write(p, data + b"\0")
            elif kind == "removed":
                os.remove(p)
        return len(some)

    def program(self, name):
        suite, prog = name.split("/")
        cwd = os.path.join(ROOT, "test", suite)
        main = f"src/{prog}.elm"
        workdir = os.path.join(self.args.out, f"{suite}.{prog}")
        os.makedirs(workdir)
        mode = self.args.mode
        before = self.failures
        ref, counts, log = self.build(cwd, main, "off", "off", workdir)
        if ref is None:
            self.fail(f"{name}: does not compile with the cache off")
            return
        if counts is not None:
            self.fail(f"{name}: a cache was used with the cache off")
        whole = [("every unit found", lambda c: c["hits"] > 0 and c["misses"] == c["damaged"] == c["noFragment"] == c["written"] == 0)]
        first = self.expect(f"{name} cold", ref, self.build(cwd, main, "cold", mode, workdir),
                            [("every unit written", lambda c: c["written"] > 0 and c["written"] == c["misses"] and c["unwritten"] == c["unread"] == c["hits"] == 0)])
        self.expect(f"{name} warm", ref, self.build(cwd, main, "warm", mode, workdir), whole)
        cache = self.cache_dir(cwd)
        damaged = 0
        for kind in ("cut", "empty", "bit", "longer", "swap", "cross", "removed"):
            if self.poison(cache, kind) == 0:
                continue  # one unit: no two files to swap
            c = self.expect(f"{name} poison-{kind}", ref, self.build(cwd, main, f"poison-{kind}", mode, workdir),
                            [("damage found and repaired", lambda c: c["hits"] < c["hits"] + c["misses"] + c["damaged"] + c["noFragment"] == c["written"] + c["hits"] and c["unread"] == 0),
                             ("damage seen as damage", (lambda c: c["damaged"] == 0) if kind == "removed" else (lambda c: c["damaged"] > 0))])
            damaged += c["damaged"] if c else 0
            self.expect(f"{name} healed-{kind}", ref, self.build(cwd, main, f"healed-{kind}", mode, workdir), whole)
        aside = os.path.join(workdir, "cache")
        shutil.move(cache, aside)
        with open(cache, "w", encoding="utf-8") as f:
            f.write("not a directory\n")
        self.expect(f"{name} blocked", ref, self.build(cwd, main, "blocked", mode, workdir), None)
        os.remove(cache)
        self.retire(cwd, workdir)
        if self.failures == before:
            print(f"OK {name}: {first['written']} units, {damaged} damaged units found", flush=True)

    def retire(self, cwd, workdir):
        base = os.path.join(cwd, "eco-stuff")
        for ver in sorted(os.listdir(base)):
            d = os.path.join(base, ver, self.run_id)
            if os.path.isdir(d):
                shutil.move(d, os.path.join(workdir, f"builddir-{time.time_ns()}"))

    def not_found(self, slices, modules):
        """Which units of `modules` the build that wrote the slice dump `slices` did not find in the cache; a module without units counts."""
        found = {}
        with open(slices, encoding="utf-8") as f:
            for row in (line.rstrip("\n").split("\t") for line in f):
                if row[0] == "cache":
                    found.setdefault(row[1].split(":")[-1].split("#")[0], []).append((row[1], row[2]))
        return [m for m in modules if m not in found] + [f"{unit} ({state})" for m in modules for unit, state in found.get(m, []) if state != "hit"]

    def edits(self, folder, extra):
        with open(os.path.join(ROOT, "test", folder, "edits.json"), encoding="utf-8") as f:
            spec = json.load(f)
        source = os.path.join(ROOT, "test", folder, "program")
        work = os.path.join(self.args.out, f"edits-{folder}")
        os.makedirs(work)
        shutil.copytree(source, os.path.join(work, "program"), ignore=shutil.ignore_patterns("eco-stuff"))
        cwd = os.path.join(work, "program")
        main = "src/Main.elm"
        base = self.build(cwd, main, "base", "on", work, extra)
        if base[0] is None:
            self.fail(f"edits of {folder}: the program does not compile")
            return
        # Each edit starts from the cache of the unedited program, so that a wrong unit that one edit leaves behind does not fail the next.
        kept = os.path.join(work, "cache-of-base")
        shutil.copytree(self.cache_dir(cwd), kept)
        for name, edit in spec.items():
            if any(":" in file and not file.startswith("new:") for file, _, _ in edit["edit"]):
                print(f"  edit {name}: of a package, left out")
                continue
            cache = self.cache_dir(cwd)
            shutil.rmtree(cache)
            shutil.copytree(kept, cache)
            config = edit.get("config")
            unedited = self.build(cwd, main, f"{name}-base", "on", work, extra, config=config) if config else base
            if unedited[0] is None:
                self.fail(f"edit {name}: the program does not compile with its settings")
                continue
            old = {}
            for file, a, b in edit["edit"]:
                path = os.path.join(cwd, "src", file.removeprefix("new:"))
                if file.startswith("new:"):
                    old.setdefault(path, None)
                    with open(path, "w", encoding="utf-8") as f:
                        f.write(b)
                    continue
                with open(path, encoding="utf-8") as f:
                    text = f.read()
                old.setdefault(path, text)
                if a not in text:
                    self.fail(f"edit {name}: its text is gone from {file}")
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text.replace(a, b, 1))
            entry = f"src/{edit.get('main', 'Main.elm')}"
            slices = os.path.join(work, f"{name}.slices") if edit.get("cached") else None
            warm = self.build(cwd, entry, f"{name}-on", "on", work, extra, slices, config)
            verify = self.build(cwd, entry, f"{name}-verify", "verify", work, extra, config=config)
            clean = self.build(cwd, entry, f"{name}-off", "off", work, extra, config=config)
            if clean[0] is None:
                self.fail(f"edit {name}: does not compile")
            else:
                c = self.expect(f"edit {name}", clean[0], warm, [("some unit of specs found", lambda c: c["hits"] - c["pool"] > 0)])
                self.expect(f"edit {name} verify", clean[0], verify, [("every unit found", lambda c: c["misses"] == 0)])
                if folder == "layout-set" and clean[0] == unedited[0]:
                    self.fail(f"edit {name}: does not change the output, so it shows nothing")
                missed = self.not_found(slices, edit["cached"]) if slices and warm[0] is not None else []
                if missed:
                    self.fail(f"edit {name}: not found in the cache, although nothing they depend on has changed: {', '.join(missed)}")
                if c:
                    print(f"  edit {name}: {c['hits']} found ({c['pool']} of the descriptor pool), {c['misses']} generated", flush=True)
            for path, text in old.items():
                if text is None:
                    os.remove(path)
                    continue
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
            self.expect(f"edit {name} undone", unedited[0], self.build(cwd, main, f"{name}-undone", "on", work, extra, config=config), [("every unit found", lambda c: c["misses"] == 0)])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--mode", choices=("verify", "on"), default="verify")
    ap.add_argument("--build", choices=("optimized", "dev"), default="optimized")
    ap.add_argument("--edits", action="store_true")
    ap.add_argument("--edit-set", choices=sorted(EDIT_SETS), default=None, help="with --edits: only these edits")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("programs", nargs="*")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = os.path.abspath(args.out)
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    gate = Gate(args)
    for name in args.programs or PROGRAMS:
        if name != "none":
            gate.program(name)
    if args.edits:
        for folder, extra in EDIT_SETS.items():
            if args.edit_set in (None, folder):
                gate.edits(folder, extra)
    print(f"unit-cache ({args.mode}, {args.build}): " + ("PASS" if gate.failures == 0 else f"FAIL ({gate.failures})"))
    return 1 if gate.failures else 0


if __name__ == "__main__":
    sys.exit(main())
