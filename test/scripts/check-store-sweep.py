#!/usr/bin/env python3
"""The gate of the sweep of the MLIR fragment cache.

A copy of test/read-set/program is built over and over with `names.unitCache` and `names.specState` on: edited, rebuilt,
undone, from another entry point, under another configuration, and with the store's files made to look old. Beside it a
second copy goes through the same builds with nothing ever removed (`cacheMaxKB` 0). Every build must write the bytes
of a build without any cache. What a build of each program needs is known from a build of it into an empty store.

  history    going back and forth between the last three programs, with every file older than the grace period: the swept
             store finds exactly what the unswept one does
  dead       after four edits, the swept store holds what its last three builds need and nothing else
  grace      files younger than the grace period stay, whoever needs them
  refresh    a build that takes a file sets its time, so files that looked old no longer do
  entries    a build of another entry point removes nothing that the first one needs, its state file included
  stamps     the last three configurations stay however old; a fourth goes, with its directory; one just used stays
  limit      with a size limit the store is not larger, and the next build still finds everything; a limit smaller than
             one build needs leaves exactly what that build used
  strangers  files and directories the store did not make are never touched; an old temporary file goes
  damage     a damaged manifest, a missing one, and a file in place of the manifests' directory: the build goes on

usage: check-store-sweep.py --eco ECO --out DIR [--build optimized|dev]

Exit 0 iff every build was as described. Local only (part of the CMake targets `unit-cache` and `state-file`).
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
CACHES = {"unitCache": "on", "specState": "on"}
NO_CACHES = {"unitCache": "off", "specState": "off"}
HOUR = 3600
# Settings with a token in Config.hash: each makes a stamp of its own.
CONFIGS = [{}] + [{"inline": {"hofThreshold": n}} for n in (101, 102, 103, 104)]


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


class Project:
    """A copy of the program with a store of its own."""

    def __init__(self, gate, name, limits):
        self.gate, self.name, self.limits = gate, name, limits
        self.cwd = os.path.join(gate.out, name)
        shutil.copytree(os.path.join(ROOT, "test", "read-set", "program"), self.cwd, ignore=shutil.ignore_patterns("eco-stuff"))
        self.n = 0

    def source(self, edit):
        for file in ("Lib.elm", "Main.elm"):
            shutil.copyfile(os.path.join(ROOT, "test", "read-set", "program", "src", file), os.path.join(self.cwd, "src", file))
        other = os.path.join(self.cwd, "src", "Other.elm")
        if edit != "entry" and os.path.exists(other):
            os.remove(other)
        for file, a, b in self.gate.edits.get(edit, {"edit": []})["edit"]:
            path = os.path.join(self.cwd, "src", file.removeprefix("new:"))
            if file.startswith("new:"):
                write(path, b.encode())
                continue
            text = read(path).decode()
            assert a in text, f"edit {edit}: its text is gone from {file}"
            write(path, text.replace(a, b, 1).encode())

    def build(self, edit, config=0, caches=True, limits=None):
        """Builds the program after `edit`; returns (bundle or None, {line: counts})."""
        self.source(edit)
        self.n += 1
        tag = f"{self.name}-{self.n:02d}-{edit}-{config}"
        cfg = os.path.join(self.gate.out, tag + ".json")
        names = {**CACHES, **(self.limits if limits is None else limits)} if caches else NO_CACHES
        write(cfg, json.dumps({**CONFIGS[config], "names": names}).encode())
        out = os.path.join(self.gate.out, tag + ".mlir")
        main = self.gate.edits.get(edit, {}).get("main", "Main.elm")
        flags = ["--optimize", "--debug"] if self.gate.mode == "optimized" else []
        cmd = [self.gate.eco, "make", f"src/{main}", *flags, "--stats", "--config", cfg, "--kernel-package", "eco/readset", f"--output={out}"]
        for name, d in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")):
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        r = subprocess.run(cmd, cwd=self.cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        write(os.path.join(self.gate.out, tag + ".log"), r.stdout)
        lines = {}
        for kind, rest in re.findall(r"^(CACHE|STATE|SWEEP) (.*)$", r.stdout.decode("utf-8", "replace"), re.M):
            lines[kind] = {k: int(v) for k, v in (p.split("=") for p in rest.split())}
        data = read(out) if r.returncode == 0 and os.path.exists(out) else None
        if data is not None:
            os.remove(out)
        return data, lines

    def store(self):
        base = os.path.join(self.cwd, "eco-stuff")
        found = [d for ver in sorted(os.listdir(base)) for sub in ("", "dev")
                 for d in [os.path.join(base, ver, sub, "mlir-cache")] if os.path.isdir(d)]
        assert len(found) == 1, found
        return found[0]

    def files(self):
        """The entries and fragments, as paths in the store."""
        store = self.store()
        return {os.path.relpath(os.path.join(d, n), store) for d, _, names in os.walk(store) for n in names
                if n.endswith((".ecuk", ".mlirbc"))}

    def stamps(self):
        store = self.store()
        return sorted(n for n in os.listdir(store) if re.fullmatch(r"[0-9a-f]{32}", n))

    def size(self):
        store = self.store()
        return sum(os.path.getsize(os.path.join(d, n)) for d, _, names in os.walk(store) for n in names if n != "FORMAT")

    def age(self, hours):
        """Makes every file and directory look unused for `hours` longer than now."""
        store = self.store()
        for d, _, names in os.walk(store, topdown=False):
            for p in [os.path.join(d, n) for n in names] + [d]:
                t = os.path.getmtime(p) - hours * HOUR
                os.utime(p, (t, t))


class Gate:
    def __init__(self, args):
        self.eco, self.out, self.mode = os.path.abspath(args.eco), os.path.abspath(args.out), args.build
        self.failures = 0
        self.refs, self.need = {}, {}
        with open(os.path.join(ROOT, "test", "read-set", "edits.json"), encoding="utf-8") as f:
            self.edits = json.load(f)

    def fail(self, what):
        self.failures += 1
        print("FAIL " + what, flush=True)

    def check(self, what, ok, detail=""):
        if not ok:
            self.fail(f"{what} {detail}".rstrip())

    def ref(self, edit, config=0):
        """The program's output without a cache."""
        if (edit, config) not in self.refs:
            self.refs[edit, config] = self.plain.build(edit, config, caches=False)[0]
            assert self.refs[edit, config] is not None, f"{edit} does not compile"
        return self.refs[edit, config]

    def needed(self, edit):
        """The files a build of the program leaves in an empty store."""
        if edit not in self.need:
            p = Project(self, f"alone-{edit}", {"cacheMaxKB": 0})
            self.check(f"alone {edit}: output", p.build(edit)[0] == self.ref(edit))
            self.need[edit] = p.files()
        return self.need[edit]

    def build(self, what, project, edit, config=0, limits=None):
        data, lines = project.build(edit, config, limits=limits)
        self.check(f"{what}: {project.name} {edit}: output", data is not None and data == self.ref(edit, config),
                   "the build failed" if data is None else "differs from a build without the cache")
        for kind in ("CACHE", "STATE", "SWEEP"):
            if kind not in lines:
                self.fail(f"{what}: {project.name} {edit}: no {kind} line")
                lines[kind] = {}
        return lines

    def found_all(self, what, lines, records=True):
        """`records`: also those of the state file, which has one build's, that of the entry point's last."""
        c, s = lines["CACHE"], lines["STATE"]
        self.check(f"{what}: every unit found", c.get("hits", 0) > 0 and c.get("misses") == c.get("damaged") == c.get("noFragment") == 0, str(c))
        self.check(f"{what}: every record taken", not records or s.get("taken") == s.get("live"), str(s))

    def run(self):
        os.makedirs(self.out)
        self.plain = Project(self, "plain", {})
        swept = Project(self, "swept", {"cacheGraceMinutes": 60})
        unswept = Project(self, "unswept", {"cacheMaxKB": 0})
        aged = 24

        for edit in ("base", "body", "base", "union", "body", "base", "union", "base"):
            a, b = self.build("history", swept, edit), self.build("history", unswept, edit)
            for kind, keys in (("CACHE", ("hits", "misses", "noFragment", "damaged")), ("STATE", ("live", "taken"))):
                for k in keys:
                    self.check(f"history {edit}: {k}", a[kind].get(k) == b[kind].get(k), f"swept {a[kind]}, unswept {b[kind]}")
            swept.age(aged)
            unswept.age(aged)
        self.found_all("history", a, records=False)
        self.check("history: nothing ran for a manifest that did not change", self.build("history", swept, "base")["SWEEP"].get("ran") == 0)

        for edit in ("body", "union", "signature", "interface"):
            swept.age(aged)
            sweep = self.build("dead", swept, edit)["SWEEP"]
        want = {os.path.join(s, *f.split(os.sep)[1:]) for s in swept.stamps() for e in ("union", "signature", "interface") for f in self.needed(e)}
        have = swept.files()
        self.check("dead: files left", have == want, f"{len(have - want)} too many, {len(want - have)} gone")
        self.check("dead: base was removed", len(self.needed("base") - have) > 0 and sweep.get("dead", 0) > 0, str(sweep))
        for edit in ("union", "signature", "interface"):
            self.check(f"dead: {edit} still found", self.build("dead", swept, edit)["CACHE"].get("misses") == 0)

        young = swept.files()
        for edit in ("class", "target", "annotation", "body"):
            self.build("grace", swept, edit)
        self.check("grace: no young file removed", young <= swept.files(), str(len(young - swept.files())))

        swept.age(aged)
        before = time.time()
        self.build("refresh", swept, "body")
        times = {f: os.path.getmtime(os.path.join(swept.store(), f)) for f in self.needed("body")}
        self.check("refresh: time set", all(t > before - 5 for t in times.values()), str(sum(t <= before - 5 for t in times.values())))
        self.check("refresh: only the files used", any(os.path.getmtime(os.path.join(swept.store(), f)) < before - HOUR for f in swept.files()))

        for _ in range(4):
            swept.age(aged)
            for edit in ("entry", "entry"):
                self.build("entries", swept, edit)
        swept.age(aged)
        self.found_all("entries: the first entry point", self.build("entries", swept, "body"))
        swept.age(aged)
        # `entry` leaves Main and Lib as they are at the base.
        self.found_all("entries: the other entry point", self.build("entries", swept, "entry"))
        self.check("entries: two manifests", len(os.listdir(os.path.join(swept.store(), swept.stamps()[0], "man"))) == 2)

        first = swept.stamps()
        for config in (1, 2):
            swept.age(aged)
            self.build("stamps", swept, "body", config)
        self.check("stamps: three stay", len(swept.stamps()) == 3 and set(first) < set(swept.stamps()), str(swept.stamps()))
        swept.age(aged)
        self.found_all("stamps: back to the first", self.build("stamps", swept, "body"))
        second_and_third = [s for s in swept.stamps() if s not in first]
        swept.age(aged)
        sweep = self.build("stamps", swept, "body", 3)["SWEEP"]
        left = swept.stamps()
        self.check("stamps: a fourth goes", len(left) == 3 and set(first) < set(left) and len(set(second_and_third) & set(left)) == 1 and sweep.get("stamps") == 1, f"{left} {sweep}")
        for config in range(5):
            self.build("stamps", swept, "body", config)
        self.check("stamps: young ones stay", set(left) < set(swept.stamps()) and len(swept.stamps()) == 5, str(swept.stamps()))
        swept.age(31 * 24)
        self.build("stamps", swept, "class", 4)
        self.check("stamps: unused for a month", len(swept.stamps()) == 1, str(swept.stamps()))

        # From here on the configuration is 0 again, in a store with other stamps and other builds.
        for edit in ("base", "body", "union"):
            self.build("limit", swept, edit)
        one = sum(os.path.getsize(os.path.join(swept.store(), f)) for f in swept.files() if f.split(os.sep, 1)[1] in {g.split(os.sep, 1)[1] for g in self.needed("signature")})
        whole = swept.size()
        max_kb = max(one * 5 // 4, whole * 2 // 3) // 1024
        self.check("limit: the test has something to remove", whole > max_kb * 1024, f"{whole} bytes, limit {max_kb} KB")
        lim = {"cacheGraceMinutes": 60, "cacheMaxKB": max_kb}
        sweep = self.build("limit", swept, "signature", limits=lim)["SWEEP"]
        self.check("limit: holds", swept.size() <= max_kb * 1024 and sweep.get("limited", 0) > 0, f"{swept.size()} bytes, limit {max_kb} KB, {sweep}")
        self.check("limit: what the sweep reports", sweep.get("keptBytes") == swept.size(), f"{sweep}, {swept.size()}")
        self.found_all("limit: the next build", self.build("limit", swept, "signature", limits=lim))
        self.build("limit", swept, "interface", limits={"cacheGraceMinutes": 60, "cacheMaxKB": 1})
        have = {f.split(os.sep, 1)[1] for f in swept.files()}
        want = {f.split(os.sep, 1)[1] for f in self.needed("interface")}
        self.check("limit: smaller than one build", have == want, f"{len(have - want)} too many, {len(want - have)} gone")
        self.found_all("limit: the next build again", self.build("limit", swept, "interface"))

        store = swept.store()
        stamp = max(swept.stamps(), key=lambda s: sum(f.startswith(s) for f in swept.files()))
        some = next(f for f in sorted(swept.files()) if f.startswith(os.path.join(stamp, "frag")))
        strangers = ["notes.txt", "other/file", f"{stamp}/README", f"{stamp}/key/zz.txt", f"{stamp}/key/zz/{'0' * 32}.ecuk", f"{os.path.dirname(some)}/notes.mlirbc", f"{'e' * 32}/mine.txt"]
        for s in strangers:
            os.makedirs(os.path.dirname(os.path.join(store, s)), exist_ok=True)
            write(os.path.join(store, s), b"mine")
        temporary = os.path.join(store, some + ".tmp-123")
        write(temporary, b"half")
        swept.age(31 * 24)
        self.build("strangers", swept, "body")
        for s in strangers:
            self.check("strangers: kept", os.path.exists(os.path.join(store, s)), s)
        self.check("strangers: the temporary file", not os.path.exists(temporary))

        man = os.path.join(store, stamp, "man")
        for kind in ("garbled", "removed", "a file"):
            names = os.listdir(man)
            self.check(f"damage {kind}: a manifest is there", len(names) > 0)
            if kind == "garbled":
                for n in names:
                    data = bytearray(read(os.path.join(man, n)))
                    data[len(data) // 2] ^= 1
                    write(os.path.join(man, n), bytes(data))
            else:
                shutil.move(man, os.path.join(self.out, f"man-{kind.replace(' ', '-')}"))
                if kind == "a file":
                    write(man, b"in the way\n")
            self.found_all(f"damage {kind}", self.build("damage", swept, "body"))
            self.build("damage", swept, "union")
            self.found_all(f"damage {kind}: after another build", self.build("damage", swept, "body"), records=False)
        self.check("damage: the file is still there", os.path.isfile(man))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--build", choices=("optimized", "dev"), default="optimized")
    args = ap.parse_args()
    if os.path.exists(args.out):
        os.rename(args.out, f"{os.path.abspath(args.out)}.old.{time.time_ns()}")
    gate = Gate(args)
    gate.run()
    print(f"store-sweep ({args.build}): " + ("PASS" if gate.failures == 0 else f"FAIL ({gate.failures})"))
    return 1 if gate.failures else 0


if __name__ == "__main__":
    sys.exit(main())
