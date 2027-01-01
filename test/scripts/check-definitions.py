#!/usr/bin/env python3
"""The gate of the definitions file (MONO_044).

The program test/definitions/program is built with `names.specState`, which keeps the state file and the definitions
file of the last build. Each edit of test/definitions/edits.json is made to it on its own. Starting from the two files
of the program before the edit:

  on        the bundle and both files are those of a build of the edited program from nothing; exactly the modules the
            edit lists were computed anew (`computed`); and, where the edit says how many (`misses`), exactly that many
            records of the state file did not hold because of a fact of their definition
  verify    the same with everything computed: nothing the file gave differs from it, nor any record that holds
  back      the edit undone, from the files of the edited program: as from nothing

Then the definitions file alone is damaged, once for each kind of damage: every module is computed, every record is
taken, and the file is written as it was.

Last, a program of two modules of which the one that is not edited uses Debug. It is built with --debug, edited, and built with --optimize alone. That build
does not decode the other module, and must refuse the program as a build from nothing does, in the same words.

usage: check-definitions.py --eco ECO --out DIR [--build optimized|dev] [--only EDIT,...]

Exit 0 iff every build was as described. Local only (part of the CMake target `state-file`).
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
OFF = {"names": {"specState": "off", "unitCache": "off"}}
ON = {"names": {"specState": "on", "unitCache": "off"}}
VERIFY = {"names": {"specState": "verify", "unitCache": "off"}}
HEADER = 112  # the width of an entry's header (Compiler.GenerateMlir.Store)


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
        self.rng = random.Random(1)
        self.cwd = os.path.join(args.out, "program")
        shutil.copytree(os.path.join(ROOT, "test", "definitions", "program"), self.cwd, ignore=shutil.ignore_patterns("eco-stuff"))

    def check(self, name, ok, what):
        if not ok:
            self.failures += 1
            print(f"FAIL {name}: {what}", flush=True)
        return ok

    def build(self, tag, config):
        """Returns the bundle, or None, and the counts of the STATE line; `computed` is the list of module names."""
        cfg = os.path.join(self.args.out, tag + ".json")
        write(cfg, json.dumps(config).encode())
        out = os.path.join(self.args.out, "out.mlir")
        if os.path.exists(out):
            os.remove(out)
        flags = ["--optimize"] if self.args.build == "optimized" else []
        cmd = [self.args.eco, "make", "src/Main.elm", *flags, "--stats", "--config", cfg, "--kernel-package", "eco/readset", f"--output={out}"]
        for name, d in (("kernel", "eco-kernel"), ("system", "system-kernel")):
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        r = subprocess.run(cmd, cwd=self.cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        log = r.stdout.decode("utf-8", "replace")
        write(os.path.join(self.args.out, tag + ".log"), r.stdout)
        m = re.search(r"^STATE (.*)$", log, re.M)
        counts = {k: int(v) for k, v in (p.split("=") for p in m.group(1).split())} if m else {}
        d = re.search(r"^DEFINITIONS computed (.*)$", log, re.M)
        counts["names"] = d.group(1).split() if d else []
        ok = r.returncode == 0 and os.path.exists(out)
        self.check(tag, ok, "the build failed: " + (log.strip().splitlines() or [""])[-1])
        self.check(tag, not fell_back(log), f"it did not use the stored state file to the end: {fell_back(log)}")
        return (read(out) if ok else None), counts

    def files(self):
        """The paths of the state file and of the definitions file."""
        found = {}
        for d, _, names in os.walk(os.path.join(self.cwd, "eco-stuff")):
            for n in names:
                if n.endswith(".ecuk"):
                    path = os.path.join(d, n)
                    kind = "definitions" if b"definitions " in read(path)[HEADER:HEADER + 16] else "state"
                    assert kind not in found, (path, found)
                    found[kind] = path
        return found

    def contents(self):
        return {k: read(p) for k, p in self.files().items()}

    def restore(self, files):
        for kind, path in self.files().items():
            write(path, files[kind])

    def forget(self):
        for path in self.files().values():
            os.remove(path)

    def source(self, edit):
        """Writes the program after `edit` (None: as it is)."""
        src = os.path.join(ROOT, "test", "definitions", "program", "src")
        texts = {n: read(os.path.join(src, n)).decode() for n in sorted(os.listdir(src)) if n.endswith(".elm")}
        for file, a, b in edit["edit"] if edit else []:
            assert a in texts[file], f"the text of an edit is gone from {file}: {a!r}"
            texts[file] = texts[file].replace(a, b, 1)
        for n, text in texts.items():
            path = os.path.join(self.cwd, "src", n)
            if read(path) != text.encode():
                write(path, text.encode())

    def same(self, name, got, ref, files):
        self.check(name, got == ref, "the bundle is not that of a build from nothing")
        now = self.contents()
        for kind in ("state", "definitions"):
            self.check(name, now.get(kind) == files[kind], f"the {kind} file is not the one written from nothing")

    def run(self):
        base, first = self.build("base", ON)
        files = self.contents()
        self.check("base", set(files) == {"state", "definitions"}, f"expected two files, found {sorted(files)}")
        total = first.get("modules")
        self.check("base", total and first.get("computed") == total, f"every module is computed the first time: {first}")
        again, c = self.build("again", ON)
        self.check("again", c.get("computed") == 0 and c.get("written") == 0 and c.get("taken") == c.get("live"), str(c))
        self.same("again", again, base, files)
        edits = json.loads(read(os.path.join(ROOT, "test", "definitions", "edits.json")))
        for name, edit in edits.items():
            if self.args.only and name not in self.args.only.split(","):
                continue
            before = self.failures
            self.source(edit)
            self.forget()
            ref, _ = self.build(f"{name}-off", OFF)
            cold, _ = self.build(f"{name}-cold", ON)
            self.check(name, cold == ref, "the bundle of a first build with the files is not that of one without")
            want = self.contents()
            self.restore(files)
            on, c = self.build(f"{name}-on", ON)
            self.same(f"{name} on", on, ref, want)
            listed = edit.get("dev", edit["computed"]) if self.args.build == "dev" else edit["computed"]
            if listed == "all":
                self.check(name, c.get("computed") == total, f"every module should be computed: {c}")
            else:
                names = sorted(n.split("/")[-1] for n in c["names"])
                self.check(name, names == sorted(listed), f"computed {names}, not {sorted(listed)}")
            if "misses" in edit:
                self.check(name, c.get("badStatic") == edit["misses"], f"expected {edit['misses']} records that do not hold: {c}")
            self.restore(files)
            verified, v = self.build(f"{name}-verify", VERIFY)
            self.same(f"{name} verify", verified, ref, want)
            self.check(name, v.get("wrong") == 0 and v.get("kept", 0) > 0, str(v))
            self.source(None)
            back, b = self.build(f"{name}-back", ON)
            self.same(f"{name} back", back, base, files)
            if self.failures == before:
                print(f"OK {name}: computed {c.get('computed')} of {total}, {c.get('badStatic')} records do not hold", flush=True)
        for kind in ("cut", "empty", "bit", "longer", "swapped", "removed"):
            before = self.failures
            path, data = self.files()["definitions"], files["definitions"]
            i = self.rng.randrange(len(data))
            damaged = {"cut": data[:i], "empty": b"", "bit": data[:i] + bytes([data[i] ^ 4]) + data[i + 1:], "longer": data + b"\0",
                       "swapped": files["state"], "removed": None}[kind]
            os.remove(path) if damaged is None else write(path, damaged)
            got, c = self.build(f"damage-{kind}", ON)
            self.same(f"damage {kind}", got, base, files)
            self.check(f"damage {kind}", c.get("computed") == total and c.get("taken") == c.get("live"), str(c))
            if self.failures == before:
                print(f"OK damage {kind}", flush=True)

        if self.args.build == "optimized" and not self.args.only:
            self.debug_mark()

    def debug_mark(self):
        before = self.failures

        def build(where, flags):
            cfg = os.path.join(self.args.out, "debug-mark.json")
            write(cfg, json.dumps({"incremental": True, "names": {"facts": "skip", "factsMost": 0}}).encode())
            cmd = [self.args.eco, "make", "src/A.elm", "--optimize", *flags, "--stats", "--config", cfg, "--output=out.mlir",
                   "--local-package", f"eco/kernel={ROOT}/eco-kernel"]
            r = subprocess.run(cmd, cwd=where, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
            log = r.stdout.decode("utf-8", "replace")
            with open(os.path.join(self.args.out, "debug-mark.log"), "a", encoding="utf-8") as f:
                f.write(log)
            at = log.find("-- DEBUG REMNANTS")
            # A native compiler prints the statistics of its garbage collector after the message, and those differ from build to build.
            return r.returncode, log[at:].split("\n[gc-stats]")[0].rstrip() if at >= 0 else ""

        def program(where, number):
            os.makedirs(os.path.join(where, "src"), exist_ok=True)
            write(os.path.join(where, "elm.json"), DEBUG_JSON.encode())
            write(os.path.join(where, "src", "B.elm"), DEBUG_B.encode())
            write(os.path.join(where, "src", "A.elm"), (DEBUG_A % number).encode())

        warm, clean = (os.path.join(self.args.out, n) for n in ("debug-mark", "debug-mark-clean"))
        program(warm, 1)
        self.check("debug mark", build(warm, ["--debug"])[0] == 0, "the program is not built with --debug")
        program(warm, 2)
        code, said = build(warm, [])
        program(clean, 2)
        code0, said0 = build(clean, [])
        self.check("debug mark", code0 != 0 and said0, "a build from nothing does not refuse the program")
        self.check("debug mark", code == code0 and said == said0, f"a build from nothing ends with {code0} and the message, this one with {code}: {said[:200]!r}")
        if self.failures == before:
            print("OK debug mark", flush=True)


DEBUG_JSON = """{
    "type": "application",
    "source-directories": ["src"],
    "elm-version": "0.19.1",
    "dependencies": { "direct": { "elm/core": "1.0.5", "elm/json": "1.1.4" }, "indirect": {} },
    "test-dependencies": { "direct": {}, "indirect": {} }
}
"""
DEBUG_A = """port module A exposing (main)

import B
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker { init = \\n -> ( n, out (B.show (n + %d)) ), update = \\_ m -> ( m, Cmd.none ), subscriptions = \\_ -> Sub.none }
"""
DEBUG_B = """module B exposing (show)


show : Int -> String
show n =
    Debug.toString (n + 1)
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--build", choices=("optimized", "dev"), default="optimized")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = os.path.abspath(args.out)
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    gate = Gate(args)
    gate.run()
    print(f"definitions ({args.build}): " + ("PASS" if gate.failures == 0 else f"FAIL ({gate.failures})"))
    return 1 if gate.failures else 0


if __name__ == "__main__":
    sys.exit(main())
