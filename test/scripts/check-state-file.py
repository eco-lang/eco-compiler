#!/usr/bin/env python3
"""The gate of the solver's state file (plans/incremental-front-end-05-skip-global-phase.md, S5 to S7).

Every program is compiled to a bundle with the state file off, which is the reference. Then, with `names.specState`,
every build below must succeed and write the reference's bytes, and every state file written must have the bytes of
the one written from nothing:

  cold      no file: every spec is translated and the file is written
  warm      every record is taken, and the file is left alone
  shuffled  the same with the solver's work order shuffled; and from nothing with another shuffled order
  verify    everything is translated: no record that holds differs from its translation, no section that would be
            copied differs from the one made, and every node reads back
  poison    the file damaged, once for each kind of damage: cut short, emptied, one bit changed, a byte added,
            another program's file under its name, removed. No record is taken and the file is written again.
  healed    after each poisoning, every record is taken again
  blocked   a file stands where the cache's directory should be: the build goes on without a state file

With --edits, each edit of test/read-set/edits.json is made to test/read-set/program. Starting from the file of the
program before the edit, a build in `on` mode and one in `verify` mode are compared with a build of the edited program
without a file. At least one of the first must copy a section, and at least one of the second must find a section that would
be copied and is the one made, or the edits would show nothing about sections.

usage: check-state-file.py --eco ECO --out DIR [--build optimized|dev] [--edits] [--seed N] [SUITE/PROGRAM ...]

Exit 0 iff every build was as described. Local only (CMake target `state-file`).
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

from small_edits_common import fell_back

# An optimized build keeps caches only when it is asked to (the setting `incremental`), and this gate is about them.
os.environ["ECO_INCREMENTAL"] = "1"

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

PROGRAMS = [
    "eco-elm/FunctionParameterSetShapesTest",
    "elm/PortEchoTest",
    "elm/HelloTest",
    "elm-bytes/BytesLargeHeterogeneousBufferTest",
    "elm/CombinatorIIdentityTest",
]

OFF = {"names": {"specState": "off", "unitCache": "off"}}
ON = {"names": {"specState": "on", "unitCache": "off"}}
VERIFY = {"names": {"specState": "verify", "unitCache": "off"}}


def shuffled(seed):
    return {**ON, "test": {"shuffle": seed, "shuffleSolver": True}}


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


class Gate:
    def __init__(self, args):
        self.args = args
        self.failures = 0
        self.rng = random.Random(args.seed)
        self.run_id = f"state-file-{os.getpid()}"
        self.other = None  # the state file of the program before this one

    def fail(self, what):
        self.failures += 1
        print("FAIL " + what, flush=True)

    def build(self, cwd, main, tag, config, workdir, extra=()):
        """Compiles `main` in `cwd`; returns (bundle bytes or None, STATE counts or None, last line of the log)."""
        cfg = os.path.join(workdir, f"{tag}.json")
        write(cfg, json.dumps(config).encode())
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
        write(os.path.join(workdir, f"{tag}.log"), r.stdout)
        m = re.search(r"^STATE (.*)$", log, re.M)
        counts = {k: int(v) for k, v in (p.split("=") for p in m.group(1).split())} if m else None
        data = read(out) if r.returncode == 0 and os.path.exists(out) else None
        if fell_back(log):
            return None, counts, "it did not use the stored state file to the end: " + fell_back(log)
        return data, counts, (log.strip().splitlines() or [""])[-1]

    def expect(self, name, ref, got, checks):
        """`checks` is a list of (description, predicate on the counts), or None when no state file may be used."""
        data, counts, last = got
        if data is None:
            self.fail(f"{name}: the build failed: {last}")
        elif data != ref:
            self.fail(f"{name}: the output differs from the build without a state file")
        elif checks is None:
            if counts is not None and counts.get("written", 0) != 0:
                self.fail(f"{name}: a state file was written: {counts}")
        elif counts is None:
            self.fail(f"{name}: no STATE line")
        else:
            for text, ok in checks:
                if not ok(counts):
                    self.fail(f"{name}: expected {text}, got {counts}")
        return counts or {}

    def cache_dir(self, cwd):
        base = os.path.join(cwd, "eco-stuff")
        found = [d for ver in sorted(os.listdir(base)) for sub in ("", "dev")
                 for d in [os.path.join(base, ver, self.run_id, sub, "mlir-cache")] if os.path.lexists(d)]
        assert len(found) == 1, found
        return found[0]

    def files(self, cwd):
        return sorted(os.path.join(d, n) for d, _, names in os.walk(self.cache_dir(cwd)) for n in names if n.endswith(".ecuk"))

    def state_file(self, name, cwd):
        # The definitions file, which lies beside it, starts with its name after the entry's header; check-definitions.py tests it.
        found = [p for p in self.files(cwd) if b"definitions " not in read(p)[112:128]]
        if len(found) != 1:
            self.fail(f"{name}: expected one state file, found {found}")
        return found[0]

    def same_file(self, name, path, want):
        if not os.path.exists(path) or read(path) != want:
            self.fail(f"{name}: the state file is not the one written from nothing")

    ALL_TAKEN = [("every record taken", lambda c: c.get("taken", 0) == c["live"] > 0 and c["written"] == 0)]
    NONE_TAKEN = [("no record taken and the file written", lambda c: c.get("taken", 0) == 0 and c["written"] == 1)]
    VERIFIED = [("no wrong record, no stale section and no node that reads back otherwise",
                 lambda c: c.get("kept", 0) > 0 and all(c.get(k) == 0 for k in ("wrong", "staleSections", "differ", "unread")))]

    def poison(self, path, kind):
        data = read(path)
        if kind == "cut":
            write(path, data[: self.rng.randrange(1, len(data))])
        elif kind == "empty":
            write(path, b"")
        elif kind == "bit":
            i = self.rng.randrange(len(data))
            write(path, data[:i] + bytes([data[i] ^ (1 << self.rng.randrange(8))]) + data[i + 1:])
        elif kind == "longer":
            write(path, data + b"\0")
        elif kind == "swapped":
            write(path, self.other)
        elif kind == "removed":
            os.remove(path)

    def program(self, name):
        suite, prog = name.split("/")
        cwd = os.path.join(ROOT, "test", suite)
        main = f"src/{prog}.elm"
        workdir = os.path.join(self.args.out, f"{suite}.{prog}")
        os.makedirs(workdir)
        before = self.failures
        ref, counts, _ = self.build(cwd, main, "off", OFF, workdir)
        if ref is None or counts is not None:
            self.fail(f"{name}: does not compile without a state file, or used one")
            return

        def step(tag, config, checks):
            return self.expect(f"{name} {tag}", ref, self.build(cwd, main, tag, config, workdir), checks)

        first = step("cold", ON, self.NONE_TAKEN)
        path = self.state_file(name, cwd)
        clean = read(path)
        step("warm", ON, self.ALL_TAKEN)
        step("shuffled-warm", shuffled(51), self.ALL_TAKEN)
        self.same_file(f"{name} warm", path, clean)
        step("verify", VERIFY, self.VERIFIED)
        self.same_file(f"{name} verify", path, clean)
        os.remove(path)
        step("shuffled-cold", shuffled(1001), self.NONE_TAKEN)
        self.same_file(f"{name} shuffled-cold", path, clean)
        for kind in ("cut", "empty", "bit", "longer", "swapped", "removed"):
            if kind == "swapped" and self.other is None:
                continue
            self.poison(path, kind)
            step(f"poison-{kind}", ON, self.NONE_TAKEN)
            self.same_file(f"{name} poison-{kind}", path, clean)
            step(f"healed-{kind}", ON, self.ALL_TAKEN)
        self.other = clean
        cache = self.cache_dir(cwd)
        shutil.move(cache, os.path.join(workdir, "cache"))
        write(cache, b"not a directory\n")
        step("blocked", ON, None)
        os.remove(cache)
        base = os.path.join(cwd, "eco-stuff")
        for ver in sorted(os.listdir(base)):
            d = os.path.join(base, ver, self.run_id)
            if os.path.isdir(d):
                shutil.move(d, os.path.join(workdir, f"builddir-{time.time_ns()}"))
        if self.failures == before:
            print(f"OK {name}: {first['live']} records, {len(clean)} bytes", flush=True)

    def edits(self):
        with open(os.path.join(ROOT, "test", "read-set", "edits.json"), encoding="utf-8") as f:
            spec = json.load(f)
        work = os.path.join(self.args.out, "edits")
        cwd = os.path.join(work, "program")
        os.makedirs(work)
        shutil.copytree(os.path.join(ROOT, "test", "read-set", "program"), cwd, ignore=shutil.ignore_patterns("eco-stuff"))
        extra = ("--kernel-package", "eco/readset")

        def run(tag, main, config):
            return self.build(cwd, main, tag, config, work, extra)

        if run("base", "src/Main.elm", ON)[0] is None:
            self.fail("edits: the program does not compile")
            return
        base_path = self.state_file("edits", cwd)
        base_file = read(base_path)
        copied = same_sections = 0
        for name, edit in spec.items():
            if any(":" in file and not file.startswith("new:") for file, _, _ in edit["edit"]):
                print(f"  edit {name}: of a package, left out")
                continue
            old = {}
            for file, a, b in edit["edit"]:
                path = os.path.join(cwd, "src", file.removeprefix("new:"))
                old.setdefault(path, None if file.startswith("new:") else read(path))
                text = "" if file.startswith("new:") else read(path).decode()
                if a and a not in text:
                    self.fail(f"edit {name}: its text is gone from {file}")
                write(path, (b if file.startswith("new:") else text.replace(a, b, 1)).encode())
            main = f"src/{edit.get('main', 'Main.elm')}"
            for p in self.files(cwd):
                os.remove(p)
            clean = run(f"{name}-off", main, OFF)
            cold = run(f"{name}-cold", main, ON)
            if clean[0] is None:
                self.fail(f"edit {name}: does not compile")
            else:
                self.expect(f"edit {name} cold", clean[0], cold, self.NONE_TAKEN)
                path = self.state_file(f"edit {name}", cwd)
                want = read(path)
                for tag, config in (("on", ON), ("verify", VERIFY)):
                    # Another entry module has a file of its own: it starts from the one just written.
                    if path == base_path:
                        write(path, base_file)
                    c = self.expect(f"edit {name} {tag}", clean[0], run(f"{name}-{tag}", main, config), self.VERIFIED if tag == "verify" else [])
                    self.same_file(f"edit {name} {tag}", path, want)
                    if tag == "on":
                        # There is no `copied` when no file was written.
                        copied += c.get("copied", 0)
                        print(f"  edit {name}: {c.get('taken', 0)} of {c.get('live')} taken, {c.get('copied')} of {c.get('sections')} sections copied", flush=True)
                    else:
                        same_sections += c.get("sameSections", 0)
            for path, data in old.items():
                os.remove(path) if data is None else write(path, data)
        if copied == 0:
            self.fail("edits: no build copied a section")
        if same_sections == 0:
            self.fail("edits: no verify build found a section that would be copied")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--build", choices=("optimized", "dev"), default="optimized")
    ap.add_argument("--edits", action="store_true")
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
        gate.program(name)
    if args.edits:
        gate.edits()
    print(f"state-file ({args.build}): " + ("PASS" if gate.failures == 0 else f"FAIL ({gate.failures})"))
    return 1 if gate.failures else 0


if __name__ == "__main__":
    sys.exit(main())
