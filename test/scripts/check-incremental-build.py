#!/usr/bin/env python3
"""The gate of incremental builds of the compiler itself, with the front end's caches on as they are by default.

The compiler's source is copied and compiled once with the caches empty. Then it is edited, compiled again with the caches
of the build before, and compiled clean: with no eco-stuff folder and with the caches off. (Turning the caches off is not
enough. Such a build still reuses the modules that are there, so a stale one would be in both outputs.) The last two must
write the same bytes, and the one with the caches must have taken specs from the state file and units of specs from the
fragment cache (units of the type descriptor pool, which most edits leave alone, do not count), or it would show nothing. For each build with the caches the script prints how many modules it compiled, counted as
the .ecot files it wrote.

The edits are the patches of test/incremental/edits (MANIFEST.tsv). Without --replay, each edit is made alone, starting
from the caches of the unedited source. With --replay N, there are N steps, and each makes or takes back an edit picked
at random (of all, unless --edits says otherwise), starting from the caches that the step before left. The seed is
printed, and --seed repeats a run.

With --reference OLD, another native eco, every state of the source (the unedited one too) is also compiled clean by OLD,
and it must write the bytes of the clean build by ECO. That shows that a change of the compiler did not change its output.
OLD gets no eco-stuff folder either, so it never reads a module file that ECO wrote.

Every build by ECO must print `ASKED fallback=0`: each module compiled against the parts of its imports' interfaces that it
asks for (CANON_007). Another count, or none, fails the run. The build is still right then, but the compiler does not see all
that a module depends on.

With --state-file, each state of the source is compiled once more with no eco-stuff folder, but writing the solver's state
file, and the file that the build with the caches left must have the same content (MONO_043).

With --unit-cache verify, the build with the caches left also generates every unit that the fragment cache has, and the compiler
stops if one comes out different from the unit stored under its key (CGEN_118). Such a build takes no unit from the cache, so
its count of units taken is of those it found and compared.

With --facts on|verify, every build by ECO is made with that value of `names.facts`, and the facts that the build with the caches left for
the next one must be those of the clean build (facts_files.py). The clean build then starts with no eco-stuff folder too, but keeps its caches.
Its line says how many parts were written.

With --require-build-id, on Linux, ECO must hold a build id (`readelf -n`). A compiler without one hashes its whole file
on every build, which is slower and nothing else would show it. The `eco` that CMake links has one. A compiler made by
`eco make --output=<exe>` has none.

usage: check-incremental-build.py --eco ECO --out DIR [--reference OLD] [--state-file] [--unit-cache on|verify] [--facts on|verify] [--require-build-id] [--build optimized|dev] [--edits all|ID,ID...] [--replay N] [--seed S]

ECO is a native eco. DIR must not exist, or be one that this script made. Exit 0 iff every step was as described.
"""

import argparse
import contextlib
import filecmp
import json
import os
import random
import re
import shutil
import subprocess
import sys
import time

import facts_files
from small_edits_common import fell_back

# An optimized build keeps caches only when it is asked to (the setting `incremental`), and this gate is about them.
os.environ["ECO_INCREMENTAL"] = "1"

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EDITS = os.path.join(ROOT, "test", "incremental", "edits")
OFF = os.path.join(ROOT, "compiler", "cmake", "bootstrap", "caches-off.json")
STATE_ONLY = '{"names":{"specState":"on","unitCache":"off"}}'
MARK = ".incremental-build"


def manifest():
    with open(os.path.join(EDITS, "MANIFEST.tsv"), encoding="utf-8") as f:
        return [line.split("\t")[0] for line in f.read().splitlines()[1:] if line]


def state_payload(project):
    """The content of the solver's state file in the project's cache, or None unless there is exactly one.

    An entry (Compiler/GenerateMlir/Store.elm) has a header of 112 bytes, whose third field is its kind. The definitions
    file has the same kind as the state file, and its content starts with its name."""
    found = []
    for folder, _, names in os.walk(os.path.join(project, "eco-stuff")):
        for name in names:
            if name.endswith(".ecuk"):
                with open(os.path.join(folder, name), "rb") as f:
                    header = f.read(112)
                    if header[:4] == b"ECUK" and int.from_bytes(header[8:12], "little") == 2:
                        payload = f.read()
                        if b"definitions " not in payload[:16]:
                            found.append(payload)
    return found[0] if len(found) == 1 else None


def build_id(path):
    """The build id in the ELF file at `path`, or None if it has none."""
    try:
        run = subprocess.run(["readelf", "-n", path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, errors="replace", env={**os.environ, "LC_ALL": "C"})
    except FileNotFoundError:
        sys.exit("incremental-build: --require-build-id needs readelf")
    if run.returncode != 0:
        sys.exit(f"incremental-build: readelf -n {path} failed: {run.stderr.strip()}")
    found = re.search(r"Build ID: ([0-9a-f]+)", run.stdout)
    return found and found.group(1)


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

    def build(self, tag, config=None, eco=None):
        """Compiles with `eco`, or else the compiler under test, and with the file `config` or else the defaults. Returns the bundle's path, or None, with the seconds taken and the counts of the STATE, CACHE and ASKED lines. A build by the compiler under test fails the run unless its ASKED line has fallback=0."""
        out = os.path.join(self.out, tag + ".mlir")
        cmd = [os.path.abspath(eco or self.args.eco), "make"] + ["--optimize"] * (self.args.build == "optimized") + ["--stats"]
        cmd += ["--config", config] if config else []
        cmd += ["--kernel-package", "eco/compiler", "--local-package", f"eco/kernel={ROOT}/eco-kernel",
                "--local-package", f"eco/system={ROOT}/system-kernel", f"--output={out}", "src/Terminal/Main.elm"]
        start = time.time()
        with open(os.path.join(self.out, tag + ".log"), "wb") as log:
            rc = subprocess.run(cmd, cwd=self.project, stdout=log, stderr=subprocess.STDOUT, timeout=3600).returncode
        with open(os.path.join(self.out, tag + ".log"), encoding="utf-8", errors="replace") as f:
            text = f.read()
        counts = {}
        for kind, rest in re.findall(r"^(STATE|CACHE|ASKED) (.*)$", text, re.M):
            counts.update({k: int(v) for k, v in (p.split("=") for p in rest.split() if "=" in p) if v.isdigit()})
        ended = re.search(r"^INCREMENTAL-STATS .*\bendedAt=(\w+)", text, re.M)
        counts["endedAt"] = ended.group(1) if ended else "none"
        if rc != 0 or not os.path.exists(out):
            self.failures += 1
            print(f"FAIL {tag}: the compiler exited {rc} (see {self.out}/{tag}.log)", flush=True)
            return None, 0, counts
        if eco is None and fell_back(text):
            self.failures += 1
            print(f"FAIL {tag}: it did not use the stored state file to the end: {fell_back(text)}", flush=True)
        if eco is None and counts.get("fallback") != 0:
            self.failures += 1
            print(f"FAIL {tag}: ASKED fallback={counts.get('fallback', 'missing')}, so ImportUse.elm misses a name that a module asks an import for", flush=True)
        return out, time.time() - start, counts

    @contextlib.contextmanager
    def no_store(self):
        """Takes the eco-stuff folder out of the way, and in the end removes the one made since and puts it back."""
        store, aside = os.path.join(self.project, "eco-stuff"), os.path.join(self.out, "eco-stuff-aside")
        os.rename(store, aside)
        try:
            yield
        finally:
            shutil.rmtree(store, ignore_errors=True)
            os.rename(aside, store)

    def clean_build(self, tag, eco=None):
        """Builds with no eco-stuff folder and the caches off, and puts back the folder that was there."""
        with self.no_store():
            return self.build(tag, OFF, eco)

    def clean_with_facts(self, tag):
        """Builds with no eco-stuff folder. Returns the bundle's path, the seconds, and the facts the build left."""
        with self.no_store():
            out, seconds, _ = self.build(tag, self.warm_config())
            return out, seconds, facts_files.load(self.project)

    def facts_line(self, tag):
        """How many files of the facts the build wrote, from its log."""
        with open(os.path.join(self.out, tag + ".log"), encoding="utf-8", errors="replace") as f:
            found = re.search(r"^FACTS written=.*$", f.read(), re.M)
        return found[0] if found else "no FACTS line"

    def state_file_problems(self, tag, warm):
        """Builds from nothing with the state file on, and returns what is wrong with `warm`, the content of the file that the build with the caches left."""
        config = os.path.join(self.out, "state-only.json")
        with open(config, "w", encoding="utf-8") as f:
            f.write(STATE_ONLY)
        with self.no_store():
            out, _, _ = self.build(tag + "-state", config)
            clean = state_payload(self.project)
        if out is None:
            return ["the build for the state file failed"]
        os.remove(out)
        if warm is None or clean is None:
            return ["a build did not leave exactly one state file"]
        return [] if warm == clean else [f"the state file ({len(warm)} bytes) is not that of a clean build ({len(clean)} bytes)"]

    def ecot_times(self):
        """The modification time of each .ecot file of the project."""
        return {os.path.join(folder, name): os.stat(os.path.join(folder, name)).st_mtime_ns
                for folder, _, names in os.walk(os.path.join(self.project, "eco-stuff")) for name in names if name.endswith(".ecot")}

    def reference_problems(self, tag, clean):
        """Builds clean with the --reference compiler, if there is one, and returns what is wrong with `clean` against it."""
        if not self.args.reference:
            return []
        reference, _, _ = self.clean_build(tag + "-reference", self.args.reference)
        if reference is None:
            return ["the reference compiler failed"]
        if not filecmp.cmp(clean, reference, shallow=False):
            return ["the output is not that of the reference compiler"]
        os.remove(reference)
        return []

    def compare_base(self, base):
        """Compares the bundle of the first build, made with the caches empty, with the reference compiler's."""
        problems = self.reference_problems("base", base)
        self.failures += bool(problems)
        if self.args.reference:
            print(f"{'FAIL' if problems else 'OK'} base against the reference compiler" + "".join("; " + p for p in problems), flush=True)
        if not problems:
            os.remove(base)

    def warm_config(self):
        """The settings of a build with the caches left, or None for the defaults."""
        if self.args.unit_cache == "on" and not self.args.facts:
            return None
        config = os.path.join(self.out, "unit-cache.json")
        with open(config, "w", encoding="utf-8") as f:
            json.dump({"names": {"unitCache": self.args.unit_cache, "facts": self.args.facts or "off"}}, f)
        return config

    def compare(self, tag, what):
        before = self.ecot_times()
        warm, warm_s, counts = self.build(tag + "-warm", self.warm_config())
        state = state_payload(self.project) if self.args.state_file else None
        modules = sum(before.get(path) != at for path, at in self.ecot_times().items())
        if self.args.facts:
            facts = facts_files.load(self.project)
            clean, clean_s, clean_facts = self.clean_with_facts(tag + "-clean")
        else:
            clean, clean_s, _ = self.clean_build(tag + "-clean")
        if warm is None or clean is None:
            print(f"     {tag} ({what}): the build with the caches wrote {modules} .ecot files", flush=True)
            return
        problems = []
        if not filecmp.cmp(warm, clean, shallow=False):
            problems.append("the output is not that of a clean build")
        early = counts.get("endedAt", "none") != "none"  # nothing had changed, and the kept output was written
        if not early and counts.get("taken", 0) == 0:
            problems.append("no spec was taken from the state file")
        if not early and counts.get("hits", 0) - counts.get("pool", 0) <= 0:
            problems.append("no unit of specs was taken from the fragment cache")
        if self.args.facts:
            difference = facts_files.difference(facts, clean_facts)
            problems += [f"the facts are not those of a clean build; {difference}"] if difference else []
        if self.args.state_file:
            problems += self.state_file_problems(tag, state)
        problems += self.reference_problems(tag, clean)
        self.failures += bool(problems)
        print(f"{'FAIL' if problems else 'OK'} {tag} ({what}): warm {warm_s:.1f} s{' (ended early)' if early else ''}, clean {clean_s:.1f} s, .ecot files written {modules}, specs taken {counts.get('taken', 0)}, "
              f"sections copied {counts.get('copied', '-')} of {counts.get('sections', '-')}, units taken {counts.get('hits', 0)} ({counts.get('pool', 0)} of the descriptor pool) and made {counts.get('misses', 0)}" + (f"; {self.facts_line(tag + '-warm')}" if self.args.facts else "") + "".join("; " + p for p in problems), flush=True)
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
            # The files get new modification times, which the next build must not take for a change (BUILD_002).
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
    p.add_argument("--reference", default=None, help="another native eco, whose clean builds must write the same bytes")
    p.add_argument("--state-file", action="store_true", help="also compare the state file with that of a build from nothing")
    p.add_argument("--unit-cache", choices=["on", "verify"], default="on", help="verify: also generate every unit found in the fragment cache, and fail if one differs")
    p.add_argument("--facts", choices=["on", "verify"], default=None, help="keep facts for the next build (names.facts), and compare them with those of a clean build")
    p.add_argument("--require-build-id", action="store_true", help="on Linux, fail if ECO holds no build id")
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
    if args.require_build_id and sys.platform.startswith("linux"):
        found = build_id(args.eco)
        if not found:
            sys.exit(f"incremental-build: {args.eco} has no build id, so it hashes its whole file on every build (eco_apply_unified_link in compiler/CMakeLists.txt)")
        print(f"build id {found}", flush=True)
    gate = Gate(args)
    base, seconds, _ = gate.build("base", gate.warm_config() if args.facts else None)
    if base is not None:
        print(f"OK base: {seconds:.1f} s", flush=True)
        gate.compare_base(base)
        if args.replay:
            gate.replay(edits, args.replay, args.seed if args.seed is not None else random.randrange(1 << 31))
        else:
            gate.alone(edits)
    print(f"incremental-build ({args.build}): " + (f"{gate.failures} FAILED" if gate.failures else "all as expected"), flush=True)
    sys.exit(1 if gate.failures else 0)


if __name__ == "__main__":
    main()
