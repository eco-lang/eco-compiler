#!/usr/bin/env python3
"""The gate of incremental builds of the compiler itself, with the front end's caches on as they are by default.

The compiler's source is copied and compiled once with the caches empty. Then it is edited, compiled again with the caches
of the build before, and compiled with the caches off. The last two must write the same bytes, and the one with the
caches must have taken specs from the state file and units from the fragment cache, or it would show nothing.

The edits are the patches of test/incremental/edits (MANIFEST.tsv). Without --replay, each edit is made alone, starting
from the caches of the unedited source. With --replay N, there are N steps, and each makes or takes back an edit picked
at random (of all, unless --edits says otherwise), starting from the caches that the step before left. The seed is
printed, and --seed repeats a run.

usage: check-incremental-build.py --eco ECO --out DIR [--build optimized|dev] [--edits all|ID,ID...] [--replay N] [--seed S]

ECO is a native eco. DIR must not exist, or be one that this script made. Exit 0 iff every step was as described.
"""

import argparse
import filecmp
import os
import random
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EDITS = os.path.join(ROOT, "test", "incremental", "edits")
OFF = os.path.join(ROOT, "compiler", "cmake", "bootstrap", "caches-off.json")
MARK = ".incremental-build"


def manifest():
    with open(os.path.join(EDITS, "MANIFEST.tsv"), encoding="utf-8") as f:
        return [line.split("\t")[0] for line in f.read().splitlines()[1:] if line]


class Gate:
    def __init__(self, args):
        self.args = args
        self.out = os.path.abspath(args.out)
        self.project = os.path.join(self.out, "project")
        self.failures = 0
        if os.path.exists(self.out):
            if not os.path.exists(os.path.join(self.out, MARK)):
                sys.exit(f"incremental-build: {self.out} exists and is not ours")
            shutil.rmtree(self.out)
        os.makedirs(self.project)
        open(os.path.join(self.out, MARK), "w").close()
        version = os.path.join(args.kernel_project, "version")
        if not os.path.isdir(version):
            sys.exit(f"incremental-build: no generated version module at {version}")
        shutil.copy(os.path.join(ROOT, "compiler", "cmake", "bootstrap", "build-kernel", "elm.json"), self.project)
        shutil.copytree(os.path.join(ROOT, "compiler", "src"), os.path.join(self.project, "src"))
        shutil.copytree(version, os.path.join(self.project, "version"))
        os.symlink(os.path.join(ROOT, "eco-kernel", "src"), os.path.join(self.project, "src-kernel"))

    def patch(self, edit, back=False, dry=False):
        cmd = ["patch", "-p1", "-s", "-f", "--no-backup-if-mismatch", "-r", "-"] + ["-R"] * back + ["--dry-run"] * dry
        with open(os.path.join(EDITS, edit + ".patch"), "rb") as f:
            return subprocess.run(cmd, cwd=os.path.join(self.project, "src"), stdin=f, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0

    def build(self, tag, caches):
        """Returns the bundle's path, or None, with the seconds taken and the counts of the STATE and CACHE lines."""
        out = os.path.join(self.out, tag + ".mlir")
        cmd = [os.path.abspath(self.args.eco), "make"] + ["--optimize"] * (self.args.build == "optimized") + ["--stats"]
        cmd += [] if caches else ["--config", OFF]
        cmd += ["--kernel-package", "eco/compiler", "--local-package", f"eco/kernel={ROOT}/eco-kernel",
                "--local-package", f"eco/system={ROOT}/system-kernel", f"--output={out}", "src/Terminal/Main.elm"]
        start = time.time()
        with open(os.path.join(self.out, tag + ".log"), "wb") as log:
            rc = subprocess.run(cmd, cwd=self.project, stdout=log, stderr=subprocess.STDOUT, timeout=3600).returncode
        with open(os.path.join(self.out, tag + ".log"), encoding="utf-8", errors="replace") as f:
            text = f.read()
        counts = {}
        for kind, rest in re.findall(r"^(STATE|CACHE) (.*)$", text, re.M):
            counts.update({k: int(v) for k, v in (p.split("=") for p in rest.split() if "=" in p) if v.isdigit()})
        if rc != 0 or not os.path.exists(out):
            self.failures += 1
            print(f"FAIL {tag}: the compiler exited {rc} (see {self.out}/{tag}.log)", flush=True)
            return None, 0, counts
        return out, time.time() - start, counts

    def compare(self, tag, what):
        warm, warm_s, counts = self.build(tag + "-warm", True)
        clean, clean_s, _ = self.build(tag + "-clean", False)
        if warm is None or clean is None:
            return
        problems = []
        if not filecmp.cmp(warm, clean, shallow=False):
            problems.append("the output is not that of a build without the caches")
        for count, name in (("taken", "spec was taken from the state file"), ("hits", "unit was taken from the fragment cache")):
            if counts.get(count, 0) == 0:
                problems.append("no " + name)
        self.failures += bool(problems)
        print(f"{'FAIL' if problems else 'OK'} {tag} ({what}): warm {warm_s:.1f} s, clean {clean_s:.1f} s, specs taken {counts.get('taken', 0)}, "
              f"units taken {counts.get('hits', 0)} and made {counts.get('misses', 0)}" + "".join("; " + p for p in problems), flush=True)
        if not problems:
            os.remove(warm)
            os.remove(clean)

    def alone(self, edits):
        store, kept = os.path.join(self.project, "eco-stuff"), os.path.join(self.out, "eco-stuff-before")
        shutil.copytree(store, kept)
        for edit in edits:
            if not self.patch(edit):
                self.failures += 1
                print(f"FAIL {edit}: the patch does not apply (test/incremental/make-edit-corpus.py refreshes it)", flush=True)
                continue
            self.compare(edit, "alone")
            if not self.patch(edit, back=True):
                sys.exit(f"incremental-build: {edit} could not be taken back")
            shutil.rmtree(store)
            shutil.copytree(kept, store)

    def replay(self, edits, steps, seed):
        rng, made = random.Random(seed), []
        print(f"replay of {steps} steps, --seed {seed}", flush=True)
        for step in range(1, steps + 1):
            for edit in rng.sample(edits, len(edits)):
                back = edit in made
                if self.patch(edit, back, dry=True) and self.patch(edit, back):
                    break
            else:
                sys.exit("incremental-build: no edit can be made or taken back")
            (made.remove if back else made.append)(edit)
            self.compare(f"step{step:02d}", f"{edit} {'taken back' if back else 'made'}; in place: {','.join(made) or 'none'}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--eco", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--build", choices=["optimized", "dev"], default="optimized")
    p.add_argument("--edits", default=None, help="default: nl-e1, or all with --replay")
    p.add_argument("--replay", type=int, default=0)
    p.add_argument("--seed", type=int, default=None)
    p.add_argument("--kernel-project", default=os.path.join(ROOT, "build", "compiler", "build-kernel"), help="the bootstrap's project, for its version module")
    args = p.parse_args()
    known = manifest()
    args.edits = args.edits or ("all" if args.replay else "nl-e1")
    edits = known if args.edits == "all" else args.edits.split(",")
    unknown = [e for e in edits if e not in known]
    if unknown:
        sys.exit(f"incremental-build: not in MANIFEST.tsv: {', '.join(unknown)}")
    gate = Gate(args)
    base, seconds, _ = gate.build("base", True)
    if base is not None:
        print(f"OK base: {seconds:.1f} s", flush=True)
        os.remove(base)
        if args.replay:
            gate.replay(edits, args.replay, args.seed if args.seed is not None else random.randrange(1 << 31))
        else:
            gate.alone(edits)
    print(f"incremental-build ({args.build}): " + (f"{gate.failures} FAILED" if gate.failures else "all as expected"), flush=True)
    sys.exit(1 if gate.failures else 0)


if __name__ == "__main__":
    main()
