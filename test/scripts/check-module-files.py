#!/usr/bin/env python3
"""The files that a build keeps of each module (.eci, .ecot, .eco), when they are not those that d.dat describes (invariant BUILD_006).

Two builds of one folder can run at the same time, and neither waits for the other. So a build can find, beside an entry of d.dat, a
module file that another build made from another source, or none, or half a set of them after a kill. The name of the file does
not tell. Here such states are made by hand, so nothing depends on timing: a small program is built in two versions, and one
file of the one is put among the caches of the other.

  stale     each file of a module, one at a time and all of a module together, is that of the other version, or is removed, emptied,
            cut short, changed by one bit, or garbage.
  replaced  d.dat is that of one version and all the module files are those of the other, both ways.
  exposed   the interface of the root is that of the other version when --exposed-types asks for it.
  package   the same for a package that is built with no file named.
  details   d.dat is of another format, cut short or empty.
  handoff   the MLIR that a native build writes for the lowering (build/eco-<name>-<pid>.mlir) is gone after a build that fails, in the
            compile or in the lowering. One that a killed build left two days ago is removed, and one of now is not.

After that the program is built with no edit, with an edit of a module that imports the changed one, and with an edit of a module that
does not, with the kept output and state (mlir-cache) and without. Every output must be that of a clean build of the same source,
and so must the output of the next build and of the one after the next edit. No build may fail or say that a file is corrupt. A
build that read a wrong file leaves the module files of a clean build.

All of it is done for MLIR in optimized mode and in development mode, and for JavaScript plain, with --optimize and with --debug.

usage: check-module-files.py --eco ECO --out DIR [--jobs N] [--modes MODE,...]
       DIR is under a build tree or the temp dir. ECO is the native eco, or the JavaScript one (compiler/bin/index.js).

Exit 0 iff all is as described. Local only (CMake target `module-files`).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

import small_edits_common as common

APP = {
    "type": "application",
    "source-directories": ["src"],
    "elm-version": "0.19.1",
    "dependencies": {"direct": {"elm/core": "1.0.5", "elm/json": "1.1.4"}, "indirect": {}},
    "test-dependencies": {"direct": {}, "indirect": {}},
}

PACKAGE = {
    "type": "package",
    "name": "some/package",
    "summary": "A package",
    "license": "BSD-3-Clause",
    "version": "1.0.0",
    "exposed-modules": ["B", "D"],
    "elm-version": "0.19.0 <= v < 0.20.0",
    "dependencies": {"elm/core": "1.0.0 <= v < 2.0.0"},
    "test-dependencies": {},
}

A = """port module A exposing (kind, main)

import B
import C
import Platform


port out : String -> Cmd msg


kind : {kind}
kind =
    {value}


main : Program () Int ()
main =
    Platform.worker
        {{ init = \\_ -> ( 0, out (String.join "," [ B.show 3, C.label "x" ]) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }}
"""

B = """module B exposing (show)

import D


show : Int -> String
show n =
    D.name (D.pick n) ++ D.name D.{last} ++ "{text}"
"""

C = """module C exposing (label)


label : String -> String
label s =
    s ++ "{text}"
"""

# The two versions of D differ in the order of the constructors, which is in its interface and decides the code of a module that
# matches on them or makes one, and in the text of `name`, which is in its artifact only.
D = """module D exposing (Shape(..), name, pick)


type Shape
    = {constructors}


pick : Int -> Shape
pick n =
    if n > 2 then
        Flat

    else
        Round


name : Shape -> String
name shape =
    case shape of
        Flat ->
            "flat{text}"

        Round ->
            "round{text}"

        Tall ->
            "tall{text}"
"""


def program(old=False, b="b", c="c"):
    return {
        "A.elm": A.format(kind="String" if old else "Int", value='"1"' if old else "1"),
        "B.elm": B.format(last="Tall", text=b),
        "C.elm": C.format(text=c),
        "D.elm": D.format(constructors="Tall | Round | Flat" if old else "Flat | Tall | Round", text=" (old)" if old else ""),
    }


# What the source is when the program is built on the damaged caches, and after the next edit.
EDITS = {
    "no edit": ({}, {"b": "b2"}),
    "an importer edited": ({"b": "b2"}, {"b": "b2", "c": "c2"}),
    "another module edited": ({"c": "c2"}, {"b": "b2", "c": "c2"}),
}

# mode: (the name of the output, the flags, the extension of the artifact)
MODES = {
    "mlir": ("out.mlir", ["--optimize"], ".ecot"),
    "mlir-dev": ("out.mlir", [], ".ecot"),
    "js": ("out.js", [], ".eco"),
    "js-optimize": ("out.js", ["--optimize"], ".eco"),
    "js-debug": ("out.js", ["--debug"], ".eco"),
}


def flip(data):
    at = len(data) // 2
    return data[:at] + bytes([data[at] ^ 4]) + data[at + 1:]


DAMAGES = {
    "removed": None,
    "emptied": lambda d: b"",
    "cut by one byte": lambda d: d[:-1],
    "cut in half": lambda d: d[:len(d) // 2],
    "a changed bit": flip,
    "garbage": lambda d: b"garbage",
}


def read(path):
    with open(path, "rb") as f:
        return f.read()


class Project:
    """A folder in which a program is built, always the same one, so that nothing depends on its name."""

    def __init__(self, args, mode, name, elm_json=APP):
        self.args, self.mode = args, mode
        self.folder = os.path.join(args.out, mode, name)
        self.elm_json = elm_json
        self.stuff = os.path.join(self.folder, "eco-stuff")
        self.count = 0
        os.makedirs(os.path.join(self.folder, "src"))
        with open(os.path.join(self.folder, "elm.json"), "w", encoding="utf-8") as f:
            json.dump(elm_json, f)

    def build(self, files, paths=("src/A.elm",), more=(), native=None):
        """Returns the output, or None when the build failed, and the log. With `native`, a native build with this output, only the log."""
        for name, text in files.items():
            with open(os.path.join(self.folder, "src", name), "w", encoding="utf-8") as f:
                f.write(text)
        target, flags, _ = MODES[self.mode]
        target = native or target
        out = os.path.join(self.folder, target)
        if os.path.isfile(out):
            os.remove(out)
        eco = ["node", self.args.eco] if self.args.eco.endswith(".js") else [self.args.eco]
        cmd = [*eco, "make", *paths, *more]
        if paths:
            cmd += [*flags, f"--output={target}"]
        if self.mode.startswith("mlir"):
            cmd += ["--stats"]
        for name, d in common.LOCAL_PACKAGES:
            cmd += ["--local-package", f"eco/{name}={common.ROOT}/{d}"]
        r = subprocess.run(cmd, cwd=self.folder, env=dict(os.environ, ECO_INCREMENTAL="1"), stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        log = r.stdout.decode("utf-8", "replace")
        self.count += 1
        with open(os.path.join(self.folder, f"log{self.count}"), "w", encoding="utf-8") as f:
            f.write(log)
        if common.fell_back(log) and not native:
            return None, log + "\nit did not use the stored state file to the end: " + common.fell_back(log)
        if native:
            return log
        if not paths:
            return (b"built" if r.returncode == 0 else None), log
        return (read(out) if r.returncode == 0 and os.path.exists(out) else None), log

    def forget(self):
        if os.path.exists(self.stuff):
            shutil.rmtree(self.stuff)

    def keep(self):
        """The caches, as {path: bytes}."""
        return {os.path.relpath(os.path.join(d, n), self.stuff): read(os.path.join(d, n)) for d, _, names in os.walk(self.stuff) for n in names}

    def put(self, caches):
        self.forget()
        for path, data in caches.items():
            path = os.path.join(self.stuff, path)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(data)


def module_files(caches):
    return {p: d for p, d in caches.items() if p.endswith((".eci", ".ecot", ".eco"))}


def details_of(caches):
    path, = [p for p in caches if os.path.basename(p) == "d.dat"]
    return path


class Check:
    """The checks of one mode."""

    def __init__(self, args, mode):
        self.args, self.mode = args, mode
        self.checks, self.failures = 0, []
        self.extension = MODES[mode][2]
        self.cleans = {}
        self.clean_project = Project(args, mode, "clean")
        self.project = Project(args, mode, "warm")
        self.old = self.clean(program(old=True))[1]
        self.new = self.clean(program())[1]

    def clean(self, files):
        """The output and the caches of a clean build of `files`."""
        key = json.dumps(files, sort_keys=True)
        if key not in self.cleans:
            self.clean_project.forget()
            data, log = self.clean_project.build(files)
            if data is None:
                raise SystemExit(f"module-files: {self.mode}: a clean build fails:\n{log[-2000:]}")
            self.cleans[key] = data, self.clean_project.keep()
        return self.cleans[key]

    def check(self, what, ok, detail=""):
        self.checks += 1
        if not ok:
            self.failures.append(f"{self.mode}: {what}")
            print(f"FAIL {self.mode}: {what} {detail}".rstrip(), flush=True)

    def build(self, what, files):
        data, log = self.project.build(files)
        self.check(f"{what}: output", data == self.clean(files)[0], "the build failed: " + log[-300:] if data is None else "")
        self.check(f"{what}: nothing is said of the caches", "orrupt" not in log and "CORRUPT" not in log)

    def after(self, what, caches, edits=tuple(EDITS)):
        """Builds on `caches` after each of `edits`, and twice more."""
        for edit in edits:
            now, then = EDITS[edit]
            for kept in (True, False) if self.mode.startswith("mlir") else (True,):
                name = f"{what}, {edit}{'' if kept else ', no mlir-cache'}"
                self.project.put({p: d for p, d in caches.items() if kept or "mlir-cache" not in p.split(os.sep)})
                self.build(name, program(**now))
                self.build(f"{name}: the next build", program(**now))
                self.build(f"{name}: after the next edit", program(**then))
                self.check(f"{name}: the module files", self.artifacts(self.project.keep()) == self.artifacts(self.clean(program(**then))[1]))

    def artifacts(self, caches):
        """The files that every build reads when it makes its output anew."""
        return {p: d for p, d in caches.items() if p.endswith(self.extension)}

    def stale(self):
        differ = sorted(p for p, d in module_files(self.new).items() if self.old[p] != d)
        self.check("the versions differ in these files", {os.path.basename(p) for p in differ} == {"A.eci", "D.eci", *(m + self.extension for m in "ABD")}, str(differ))
        for path in differ:
            self.after(f"{os.path.basename(path)} of the other version", {**self.new, path: self.old[path]})
        self.after("the files of D of the other version", {**self.new, **{p: self.old[p] for p in differ if os.path.basename(p).startswith("D.")}})
        for path in (p for p in differ if os.path.basename(p).startswith("D.")):
            for how, change in DAMAGES.items():
                caches = dict(self.new)
                if change is None:
                    del caches[path]
                else:
                    caches[path] = change(caches[path])
                self.after(f"{os.path.basename(path)} {how}", caches, ["an importer edited"])

    def replaced(self):
        details = details_of(self.new)
        self.after("all the module files of the other version", {**self.new, **module_files(self.old)})
        # As a build of this source leaves them that is killed before it writes d.dat.
        self.after("the module files ahead of d.dat", {**self.new, details: self.old[details]})

    def exposed(self):
        """The types of the root, which a build reads from its .eci file."""
        file = os.path.join(self.project.folder, "types.json")

        def types():
            data, log = self.project.build(program(), more=["--exposed-types=types.json"])
            self.check("exposed: output", data == self.clean(program())[0], log[-300:] if data is None else "")
            return read(file) if data is not None else None

        self.project.put(self.new)
        right = types()
        path = next(p for p in self.new if os.path.basename(p) == "A.eci")
        for how, caches in (("of the other version", {**self.new, path: self.old[path]}), ("removed", {p: d for p, d in self.new.items() if p != path})):
            self.project.put(caches)
            self.check(f"exposed: A.eci {how}", types() == right)

    def details(self):
        path = details_of(self.new)
        good = self.new[path]
        # The first byte is the version of the format of d.dat, the second that of typed graphs.
        for how, data in (("of the format before", bytes([good[0] - 1]) + good[1:]), ("of the next format", bytes([good[0] + 1]) + good[1:]),
                          ("cut in half", good[:len(good) // 2]), ("empty", b"")):
            self.project.put({**self.new, **module_files(self.old), path: data})
            for step in ("", ": the next build"):
                out, log = self.project.build(program())
                self.check(f"d.dat {how}{step}: output", out == self.clean(program())[0], log[-300:] if out is None else "")
            self.check(f"d.dat {how}: the module files", self.artifacts(self.project.keep()) == self.artifacts(self.new))

    def handoff(self):
        folder = os.path.join(self.project.stuff, os.path.dirname(details_of(self.new)), "build")

        def left():
            return sorted(os.listdir(folder)) if os.path.isdir(folder) else []

        def fails(what, files, report):
            # The output is a folder that is there already, so no linker can write it.
            log = self.project.build(files, native="taken")
            self.check(f"handoff: {what}: it fails", report in log, log[-300:])

        os.makedirs(os.path.join(self.project.folder, "taken"))
        self.project.put(self.new)
        fails("a type error", {**program(), "C.elm": C.format(text="c").replace("s ++", "1 ++")}, "TYPE MISMATCH")
        self.check("handoff: a type error leaves nothing", left() == [], str(left()))
        fails("the lowering", program(), "NATIVE LOWERING ERROR")
        self.check("handoff: a failed lowering leaves nothing", os.path.isdir(folder) and left() == [], str(left()))
        for name, age in (("eco-x-1.mlir", 48), ("eco-x-2.mlir", 0), ("eco-x.mlir", 48)):
            path = os.path.join(folder, name)
            with open(path, "wb"):
                pass
            os.utime(path, (time.time() - age * 3600,) * 2)
        fails("the lowering again", program(), "NATIVE LOWERING ERROR")
        self.check("handoff: only the old temporary file is swept", left() == ["eco-x-2.mlir", "eco-x.mlir"], str(left()))

    def package(self):
        """A package built with no file named writes no output, and fails when B is compiled against an old D."""
        def sources(old=False, b="b"):
            files = {name: text for name, text in program(old=old, b=b).items() if name in ("B.elm", "D.elm")}
            if old:
                files["D.elm"] = files["D.elm"].replace("Tall | ", "").replace("\n\n        Tall ->\n            \"tall (old)\"", "")
                files["B.elm"] = files["B.elm"].replace("D.Tall", "D.Flat")
            return files

        project = Project(self.args, self.mode, "package", PACKAGE)
        caches = {}
        for old in (True, False):
            project.forget()
            data, log = project.build(sources(old), paths=())
            self.check("package: a clean build", data is not None, log[-300:])
            caches[old] = project.keep()
        path = next(p for p in caches[False] if os.path.basename(p) == "D.eci")
        self.check("package: the interfaces differ", caches[True][path] != caches[False][path])
        for how, data in (("of the other version", caches[True][path]), ("garbage", b"garbage")):
            project.put({**caches[False], path: data})
            for b in ("b2", "b3"):
                data, log = project.build(sources(b=b), paths=())
                self.check(f"package: D.eci {how}, B edited to {b}", data is not None and "orrupt" not in log, log[-300:])

    def run(self):
        parts = [self.stale, self.replaced, self.exposed, self.details]
        if self.mode == "js":
            parts.append(self.package)
        if self.mode.startswith("mlir") and not self.args.eco.endswith(".js"):
            parts.append(self.handoff)
        for part in parts:
            part()
        print(f"{self.mode}: {self.checks} checks, {len(self.failures)} failed", flush=True)
        return self.checks, len(self.failures)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=len(MODES))
    ap.add_argument("--modes", default=",".join(MODES))
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    modes = args.modes.split(",")
    unknown = [m for m in modes if m not in MODES]
    if unknown:
        ap.error(f"no such mode: {', '.join(unknown)}")
    args.out = common.prepare_out(args.out)
    # The first build of all puts the packages into the ECO_HOME, for both kinds of output.
    for mode in dict.fromkeys(m if m in ("mlir", "js") else "mlir" if m.startswith("mlir") else "js" for m in modes):
        data, log = Project(args, mode, "packages").build(program())
        if data is None:
            raise SystemExit(f"module-files: the program does not compile:\n{log[-2000:]}")
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda mode: Check(args, mode).run(), modes))
    checks, failed = (sum(r[i] for r in results) for i in (0, 1))
    print(f"module-files: {'PASS' if failed == 0 else 'FAIL'}, {checks} checks, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
