#!/usr/bin/env python3
"""The gate of builds that end early (plans/per-module-work-skipping.md, stage 2).

A build with the caches of `incremental` keeps its output. The next one writes that output and stops when it finds that nothing
has changed: before it loads the program (check 1), or after the solver's work loop (check 2). Here small programs are built,
edited, damaged and built again in the ways that could make a build end early when it must not.

After every build the output is compared with that of a clean build of the same source with the same options: a folder of its
own, `incremental` off. When the clean build fails, the build with the caches must fail with the same message. Most steps say too
where the build must have ended, from its line `INCREMENTAL-STATS` (Builder/Eco/IncrementalStats.elm).

Every build here has `names.facts` at `skip` (design_docs/theory/compiler/stored-facts.md), which this script sets itself and does not leave to
the compiler's default: after the monomorphizer, a build with the caches then makes only the parts of the program that an edit concerns when it
can. So every case here is also a case of that: the output is compared all the same, and the last lines say how many builds left work out and why
the others did not. With --facts-most 0 they do so for nearly every edit; without it most edits of these small programs reach more than half of
the program, and the build makes everything (`too-many`).

usage: check-end-early.py --eco ECO --out DIR [--jobs N] [--facts-most N] [--eco-run ECO_RUN] [--list] [CASE ...]

Exit 0 iff every case was as described. Local only (CMake target `end-early`).
"""

import argparse
import glob
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

from small_edits_common import fell_back

import facts_reasons

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OPTIMIZED = ("--optimize",)
SETS_AT = 5  # where a package's typed artefacts say how many sets of versions they are for (Builder/Deps/Details.elm)
KEPT_OUTPUT = 4  # the kind of the entry (Compiler/GenerateMlir/Store.elm)

ELM_JSON = {
    "type": "application",
    "source-directories": ["src"],
    "elm-version": "0.19.1",
    "dependencies": {"direct": {"elm/core": "1.0.5", "elm/json": "1.1.4"}, "indirect": {}},
    "test-dependencies": {"direct": {}, "indirect": {}},
}

# A program of four modules. A has the entry point; D is used by B and C; C gives B a function to call.
A = """port module A exposing (main)

import B
import C
import Platform


port out : String -> Cmd msg


main : Program () Int ()
main =
    Platform.worker
        { init = \\_ -> ( 0, out (String.join "," [ B.show 1, C.label "x" ]) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
"""
B = """module B exposing (show)

import C
import D exposing (Shape(..))


show : Int -> String
show n =
    String.fromInt (List.sum (List.map (C.scale 3) [ n, D.area (Square n) ]))
"""
C = """module C exposing (label, scale)

import D


scale : Int -> Int -> Int
scale k n =
    k * n + D.area (D.Rect k n)


label : String -> String
label s =
    s ++ ":" ++ String.fromInt (scale 2 5)
"""
D = """module D exposing (Shape(..), area)


type Shape
    = Square Int
    | Rect Int Int


area : Shape -> Int
area shape =
    case shape of
        Square n ->
            n * n

        Rect a b ->
            a * b
"""
PROGRAM = {"A": A, "B": B, "C": C, "D": D}

# A program whose `put` asks a SeqDict for one key three times. The pass that merges the hashes of one value merges them (cse.hashMerge, on by
# default), unless its limit cse.maxPerDef is 0.
HASHES = {
    "A": """port module A exposing (main)

import Other
import Platform
import SeqDict exposing (SeqDict)


port out : String -> Cmd msg


put : String -> Int -> SeqDict String Int -> SeqDict String Int
put k v d =
    if SeqDict.member k d then
        SeqDict.insert k (v + 1) d

    else
        SeqDict.insert k v (SeqDict.remove k d)


main : Program Int Int ()
main =
    Platform.worker
        { init = \\n -> ( 0, out (String.join "," (List.map Tuple.first (SeqDict.toList (put (String.fromInt n) (Other.two n) (put "a" 1 SeqDict.empty))))) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
""",
    "Other": """module Other exposing (two)


two : Int -> Int
two n =
    if n > 100 then
        two (n - 1)

    else
        n * 2
""",
}
SYSTEM_JSON = {
    "type": "application",
    "source-directories": ["src"],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": {"eco/experimental": "1.0.0", "eco/system": "1.0.0", "elm/bytes": "1.0.8", "elm/core": "1.0.5", "elm/html": "1.0.0",
                   "elm/http": "2.0.0", "elm/json": "1.1.3", "elm/time": "1.0.0", "elm/virtual-dom": "1.0.3", "folkertdev/elm-flate": "2.0.6"},
        "indirect": {"elm/file": "1.0.5", "elm/url": "1.0.0", "elm-explorations/linear-algebra": "1.0.3"},
    },
    "test-dependencies": {"direct": {}, "indirect": {}},
}
UNUSED = "\n\nunused : Int -> Int\nunused n =\n    n + 41\n"


def exposing(source, old, new):
    first, rest = source.split("\n", 1)
    assert old in first
    return first.replace(old, new) + "\n" + rest


class Wrong(Exception):
    pass


class Project:
    """A program with its caches, in the folder `name` of the work dir."""

    def __init__(self, args, name, sources=None):
        self.args, self.name, self.n = args, name, 0
        self.cwd = os.path.join(args.out, name, "project")
        self.clean_dir = os.path.join(args.out, name, "clean")
        self.cleans = {}
        os.makedirs(os.path.join(self.cwd, "src"))
        self.elm_json = ELM_JSON
        self.sources = dict(sources or PROGRAM)
        self.write()

    def write(self, cwd=None):
        cwd = cwd or self.cwd
        src = os.path.join(cwd, "src")
        os.makedirs(src, exist_ok=True)
        with open(os.path.join(cwd, "elm.json"), "w", encoding="utf-8") as f:
            json.dump(self.elm_json, f, indent=4)
        for old in os.listdir(src):
            if old.removesuffix(".elm") not in self.sources:
                os.remove(os.path.join(src, old))
        for module, text in self.sources.items():
            path = os.path.join(src, module + ".elm")
            if not os.path.exists(path) or open(path, encoding="utf-8").read() != text:
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)

    def command(self, cwd, flags=OPTIMIZED, config=None, roots=("A",), extra=(), out="out.mlir"):
        """The command line of a build in `cwd`, whose config file it writes."""
        config = dict(config or {})
        config["names"] = {"facts": "skip", **config.get("names", {})}
        if self.args.facts_most is not None:
            config["names"] = {"factsMost": self.args.facts_most, **config["names"]}
        with open(os.path.join(cwd, "config.json"), "w", encoding="utf-8") as f:
            json.dump(config, f)
        cmd = [self.args.eco, "make", *[f"src/{r}.elm" for r in roots], *flags, *extra, "--stats", "--config", "config.json", f"--output={out}"]
        for name, d in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")):
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        return cmd

    def run(self, cwd, tag, incremental, flags, config, roots, extra):
        """Runs eco in `cwd`; returns (output bytes or None, log)."""
        out = os.path.join(cwd, "out.mlir")
        if os.path.exists(out):
            os.remove(out)
        cmd = self.command(cwd, flags, config, roots, extra)
        env = dict(os.environ, ECO_INCREMENTAL="1" if incremental else "0")
        r = subprocess.run(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        log = r.stdout.decode("utf-8", "replace")
        with open(os.path.join(self.args.out, self.name, tag + ".log"), "w", encoding="utf-8") as f:
            f.write(log)
        if r.returncode != 0 or not os.path.exists(out):
            return None, log
        with open(out, "rb") as f:
            return f.read(), log

    def clean(self, flags, config, roots, extra):
        """What a build from nothing without caches gives for the program as it is now."""
        key = json.dumps([self.sources, self.elm_json, flags, config, roots, extra, self.packages()], sort_keys=True)
        if key not in self.cleans:
            n = len(self.cleans)
            cwd = os.path.join(self.clean_dir, str(n), "project")
            self.write(cwd)
            self.cleans[key] = self.run(cwd, f"clean-{n}", False, flags, config, roots, extra)
        return self.cleans[key]

    def packages(self):
        return None

    def build(self, what, ended=None, fallback=None, flags=OPTIMIZED, config=None, roots=("A",), extra=(), fails=False, incremental=True, skipped=None):
        """Builds with the caches and compares with a clean build. `ended` lists where the build may have ended, if it matters. A
        build that must fail may do so with `fails="title"`, when only the title of the message must be that of a clean build.

        `skipped` says what the build must tell of the work after the monomorphizer (`FACTS skipped=`, names.facts): True when it must have made
        only the parts that the edit concerns, False when it must not have, and a word when it must have made everything for that reason."""
        config, roots, flags, extra = config or {}, list(roots), list(flags), list(extra)
        self.write()
        self.n += 1
        tag = f"{self.n:02d}-{re.sub('[^a-z0-9]+', '-', what.lower())[:50]}"
        got, log = self.run(self.cwd, tag, incremental, flags, config, roots, extra)
        if fell_back(log):
            raise Wrong(f"{what}: it did not use the stored state file to the end: {fell_back(log)} ({tag}.log)")
        said = left_out(log)
        SKIPPED.append((f"{self.name} {tag}", said))
        if facts_reasons.unlisted(log):
            raise Wrong(f"{what}: it made everything for a reason that the list does not have: {said} ({tag}.log; stored-facts.md, CGEN_133)")
        if got is None and said == "skipped":
            raise Wrong(f"{what}: it failed after it said that it left work out ({tag}.log)")
        if skipped is True and said != "skipped":
            raise Wrong(f"{what}: it did not leave work out: {said} ({tag}.log)")
        if skipped is False and said == "skipped":
            raise Wrong(f"{what}: it left work out ({tag}.log)")
        if isinstance(skipped, str) and said != skipped:
            raise Wrong(f"{what}: {said}, not {skipped} ({tag}.log)")
        # A verify or shuffle setting must not change the output either, so the clean build goes without.
        want, want_log = self.clean(flags, {k: v for k, v in config.items() if k not in ("names", "test", "endEarly")}, roots, extra)
        if bool(fails) != (want is None):
            raise Wrong(f"{what}: the clean build {'succeeds' if fails else 'fails: ' + message(want_log)[-500:]}")
        if want is None:
            if got is not None:
                raise Wrong(f"{what}: it succeeds, but a clean build fails")
            lines = 1 if fails == "title" else None
            if message(log).splitlines()[:lines] != message(want_log).splitlines()[:lines]:
                raise Wrong(f"{what}: another message than that of a clean build ({tag}.log)")
            return log
        if got is None:
            raise Wrong(f"{what}: it fails: {message(log)[-500:]}")
        if got != want:
            raise Wrong(f"{what}: the output is not that of a clean build ({tag}.log)")
        stats = counters(log)
        if stats is None:
            raise Wrong(f"{what}: no INCREMENTAL-STATS line")
        if ended is not None and stats["endedAt"] not in ended.split("|"):
            raise Wrong(f"{what}: endedAt={stats['endedAt']}, not {ended} ({tag}.log: {stats})")
        if fallback is not None and stats["fallback"] != fallback:
            raise Wrong(f"{what}: fallback={stats['fallback']}, not {fallback}")
        return log

    def files(self):
        """The files under eco-stuff."""
        base = os.path.join(self.cwd, "eco-stuff")
        return sorted(os.path.relpath(os.path.join(d, n), base) for d, _, names in os.walk(base) for n in names)

    def kept(self):
        """The paths of the kept outputs."""
        found = []
        for file in self.files():
            path = os.path.join(self.cwd, "eco-stuff", file)
            if file.endswith(".ecuk"):
                with open(path, "rb") as f:
                    header = f.read(12)
                if int.from_bytes(header[8:12], "little") == KEPT_OUTPUT:
                    found.append(path)
        return found


# What each build with the caches said of the work after the monomorphizer: (case and build, word).
SKIPPED = []


def left_out(log):
    """In one word what a build says of leaving work out: `skipped`, the reason for which it made everything, `no-facts` when it keeps no facts,
    or `silent` (a build that ended early, failed before, or has the setting off)."""
    found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", log, re.M)
    if found:
        return "skipped" if found[1] == "1" else found[2]
    none = re.search(r"^FACTS written=0 reason=(\S+)", log, re.M)
    return f"no-facts:{none[1]}" if none else "silent"


def message(log):
    """The compiler's error message in a log, without the folder of the project."""
    found = re.search(r"^-- .*", log, re.M | re.S)
    text = found.group(0) if found else log
    return re.sub(r"\S*/(project)\b", "PROJECT", re.sub(r"\n\[gc-stats\].*", "", text, flags=re.S)).strip()


def counters(log):
    found = re.search(r"^INCREMENTAL-STATS (.*)$", log, re.M)
    return dict(p.split("=", 1) for p in found.group(1).split()) if found else None


# ====== THE CASES ======

CASES = {}


def case(f):
    CASES[f.__name__.replace("_", "-")] = f
    return f


@case
def no_edit(args, name):
    p = Project(args, name)
    p.build("the first build", "none", "no-kept-output")
    p.build("no edit", "check1", "none")
    p.build("no edit again", "check1", "none")


@case
def comments_and_blank_lines(args, name):
    p = Project(args, name)
    p.build("base")
    for m in "BCD":
        first, rest = p.sources[m].split("\n", 1)
        p.sources[m] = first + "\n\n{-| A comment\nof two lines.\n-}\n\n" + rest
        p.build(f"a comment at the top of {m}", args.moved)
        p.sources[m] = p.sources[m].replace("    case shape of", "    -- a comment\n    case shape of").replace("    k * n", "\n\n    k * n")
        p.build(f"lines in the middle of {m}", args.moved)
        p.sources[m] += "\n\n\n-- the end\n"
        p.build(f"a comment at the end of {m}", args.moved)
    p.build("no edit", "check1")
    p.sources.update(PROGRAM)
    p.build("all taken back", args.moved)


@case
def notes_of_moved_modules(args, name):
    """The note that a module has only moved (Builder/MovedModule.elm), damaged, gone or left from an earlier artefact."""
    p = Project(args, name)
    p.build("base")
    stuff = os.path.join(p.cwd, "eco-stuff")
    p.sources["D"] = D.replace("area : Shape", "-- moved\n\n\narea : Shape")
    p.build("D moved", args.moved)
    notes = [f for f in p.files() if f.endswith(".ecom")]
    if [os.path.basename(f) for f in notes] != ["D.ecom"]:
        raise Wrong(f"not one note, of D: {notes}")
    path = os.path.join(stuff, notes[0])
    with open(path, "rb") as f:
        good = f.read()
    for what, data in {"cut short": good[:-1], "empty": b"", "a bit changed": good[:-40] + bytes([good[-40] ^ 1]) + good[-39:], "a byte longer": good + b"0", "other bytes": bytes(200)}.items():
        with open(path, "wb") as f:
            f.write(data)
        p.build(f"the note {what}", "check2")
        p.build(f"no edit after the note {what}", "check1")
        with open(path, "wb") as f:
            f.write(good)
        p.build(f"the note as it was, after {what}", "check1|check2")
    p.sources["D"] = p.sources["D"].replace("n * n", "n * n + 1")
    p.build("another change of D, whose note is an old one", "none")
    p.sources["D"] = p.sources["D"].replace("-- moved", "-- moved again\n")
    p.build("D moved again", args.moved)
    p.sources["D"] = D
    p.build("all taken back", "none")
    p.sources["D"] = D.replace("n * n", "n\n                * n").replace("a * b", "a * b + 0")
    p.build("moved and changed in one edit", "none")


@case
def annotation_with_its_alias(args, name):
    """A declared type is written with an alias of itself, and then without it again. The module of the function and the module that
    uses it are compiled again, and the definition that names the function has another hash. So its specialization is made again:
    it comes out as it was, and no unit of the output is built. Check 2 does not hold for such a build, since it asks that every
    record of the state file is taken as it is."""
    d = exposing(D, "area", "Side, area, side") + "\n\ntype alias Side =\n    Int\n\n\nside : Side -> Int\nside n =\n    n + 1\n"
    c = C.replace("k * n + D.area", "k * D.side n + D.area")
    p = Project(args, name, {**PROGRAM, "C": c, "D": d})
    p.build("base")
    for what, source in (("the annotation without the alias", d.replace("side : Side -> Int", "side : Int -> Int")), ("the alias again", d)):
        p.sources["D"] = source
        stats = counters(p.build(what, "none", "none"))
        if stats["unitsBuilt"] != "0" or stats["modulesCompiled"] != "2":
            raise Wrong(f"{what}: {stats}")
        p.build(f"no edit after {what}", "check1")


@case
def unused_function(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["D"] = D + UNUSED
    p.build("an unused function added", "check2", "none")
    p.build("no edit", "check1")
    p.sources["D"] = D + UNUSED.replace("41", "42")
    p.build("the unused function changed", "check2")
    p.sources["D"] = exposing(p.sources["D"], "area", "area, unused")
    p.sources["B"] = B.replace("[ n,", "[ D.unused n,")
    p.build("the function used", "none", "none")
    p.build("no edit", "check1")
    p.sources["D"] = D.replace("n * n", "n * n + 1") + UNUSED.replace("42", "43")
    p.sources["B"] = B
    p.build("another change and unused again", "none", "none")
    p.sources = dict(PROGRAM)
    p.build("all taken back", "none", "none")
    p.build("no edit", "check1")


@case
def declarations(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["D"] = exposing(D, "area", "area, Other(..)") + "\n\ntype Other\n    = Other Int\n    | Another Shape\n"
    p.build("an unused type added", "none")
    p.build("no edit", "check1")
    p.sources["D"] = D.replace("    = Square Int\n    | Rect Int Int", "    = Rect Int Int\n    | Square Int")
    p.build("the constructors in another order", "none")
    p.sources["D"] = D.replace("| Rect Int Int", "| Rect Int Int\n    | Dot").replace("            a * b\n", "            a * b\n\n        Dot ->\n            0\n")
    p.build("a constructor added", "none")
    p.sources["D"] = D
    p.build("taken back", "none")
    p.sources["C"] = C.replace("import D\n", "import B0\nimport D\n")
    p.sources["B0"] = "module B0 exposing (zero)\n\n\nzero : Int\nzero =\n    0\n"
    p.build("an import of a new module that is not used", "none")


@case
def a_local_name(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["C"] = C.replace("scale k n =\n    k * n + D.area (D.Rect k n)", "scale j n =\n    j * n + D.area (D.Rect j n)")
    p.build("a parameter renamed")
    p.build("no edit", "check1")


BIG = 2100


def many_captures():
    """A function that captures more values than a closure can hold, which is found only after the monomorphizer has written its state file."""
    lets = "".join(f"        v{i} =\n            n + {i}\n\n" for i in range(BIG))
    return ("\n\nmany : Int -> List Int -> List Int\nmany n =\n    let\n" + lets.rstrip("\n") + "\n    in\n    List.map (\\x -> x"
            + "".join(f"\n        + v{i} * x" for i in range(BIG)) + ")\n")


def bad_port():
    """The modules that change for a port of a custom type that holds a function."""
    a = A.replace("port out : String -> Cmd msg\n", "port out : String -> Cmd msg\n\n\nport box : D.Box -> Cmd msg\n").replace(
        "import C\n", "import C\nimport D\n").replace("out (String.join", "Cmd.batch [ box (D.Box (\\x -> x + 1)), out (String.join").replace('C.label "x" ]) )', 'C.label "x" ]) ] )')
    d = exposing(D, "area", "area, Box(..)") + "\n\ntype Box\n    = Box (Int -> Int)\n"
    return {"A": a, "D": d}


@case
def late_check_fails(args, name):
    """The type of a port is checked again after the state file is written: a custom type can hold a function."""
    p = Project(args, name)
    p.build("base")
    good = dict(p.sources)
    p.sources.update(bad_port())
    log = p.build("a port of a type with a function in it", fails=True)
    if "STATE " not in log:
        raise Wrong("the failing build wrote no state file, so the case shows nothing")
    p.build("the same again", fails=True)
    p.build("the same a third time", fails=True)
    p.sources = dict(good)
    p.build("taken back", "check1")
    p.sources["D"] = D + UNUSED
    # The facts are those of the base, and the state file is that of the failed builds.
    p.build("an unused function, after the failed builds left another state file", skipped="other-state-file")
    p.build("no edit", "check1")


@case
def stage_arity_limit(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["D"] = exposing(D, "area", "area, many") + many_captures()
    p.sources["B"] = B.replace("List.sum (", "List.sum (D.many n <| ")
    p.build("a closure with too many captures", fails=True)
    p.build("the same again", fails=True)
    p.sources = dict(PROGRAM)
    p.build("taken back", "check1")


@case
def debug_policy(args, name):
    p = Project(args, name)
    p.build("base", flags=("--optimize", "--debug"))
    # The program has no use of Debug yet, so it is the same program, and the facts of the build before hold for it.
    p.build("without --debug", flags=OPTIMIZED)
    p.sources["C"] = C.replace("    k * n +", '    Debug.log "k" k * n +')
    p.build("Debug with --debug", "none", flags=("--optimize", "--debug"))
    p.build("no edit", "check1", flags=("--optimize", "--debug"))
    p.build("the same without --debug", fails=True)
    p.build("the same again without --debug", fails=True)
    p.build("with --debug again", "check1", flags=("--optimize", "--debug"))


@case
def debug_positions(args, name):
    """`Debug.todo` and an incomplete pattern in a program whose lines move."""
    p = Project(args, name)
    p.sources["D"] = D.replace("            a * b", '            if a > 1000 then\n                Debug.todo "big"\n\n            else\n                a * b')
    p.sources["C"] = C.replace("    k * n +", '    Debug.log "k" k * n +')
    debug = {"flags": ("--optimize", "--debug")}
    p.build("base", **debug)
    p.build("no edit", "check1", **debug)
    p.sources["D"] = p.sources["D"].replace("area : Shape", "\n\n\n-- moved\n\n\narea : Shape")
    p.build("Debug.todo moved", **debug)
    p.sources["C"] = p.sources["C"].replace("scale : ", "\n\n\n-- moved\n\n\nscale : ")
    p.build("Debug.log moved", **debug)
    p.build("dev mode", flags=())
    p.build("dev mode, no edit", "check1", flags=())
    p.sources["D"] = p.sources["D"].replace("-- moved", "-- moved\n\n")
    p.build("dev mode, Debug.todo moved", flags=())


@case
def text_and_bytecode(args, name):
    p = Project(args, name)
    p.build("bytecode")
    text = {"extra": ("--text-mlir",)}
    p.build("text", "none", "text", skipped=False, **text)
    p.build("text again", "none", "text", skipped=False, **text)
    p.build("bytecode again", "check1")
    p.sources["D"] = D.replace("n * n", "n * n + 1")
    p.build("an edit, as text", "none", "text", skipped=False, **text)
    # The text build wrote a state file and no facts, so those that are there are of another state.
    p.build("the edit, as bytecode", "none", skipped="other-state-file")
    p.build("no edit", "check1")


@case
def entry_modules(args, name):
    p = Project(args, name)
    p.sources["E"] = A.replace("port module A", "port module E").replace("B.show 1", "B.show 2").replace("port out", "port outE").replace("out (S", "outE (S")
    p.build("A alone", "none")
    p.build("E alone", "none", roots=("E",))
    p.build("A alone again", "check1")
    p.build("E alone again", "check1", roots=("E",))
    p.build("A and E", roots=("A", "E"))
    p.build("A and E again", "check1", roots=("A", "E"))
    p.build("E and A", roots=("E", "A"))
    p.build("A alone after both", roots=("A",))
    p.build("E alone after both", roots=("E",))
    p.build("A and D, which has no main", roots=("A", "D"), fails=True)
    p.build("A alone after A and D", roots=("A",))


@case
def main_changes_type(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["A"] = A.replace("Program ()", "Program Int").replace("init = \\_ -> ( 0", "init = \\f -> ( f")
    p.build("main takes an Int", "none")
    p.build("no edit", "check1")
    p.sources["A"] = A.replace("Program ()", "Program String").replace("init = \\_ -> ( 0", "init = \\f -> ( String.length f")
    p.build("main takes a String", "none")
    p.sources["A"] = A
    p.build("taken back", "none")


@case
def modules_come_and_go(args, name):
    p = Project(args, name)
    p.build("base")
    p.sources["D2"] = p.sources.pop("D").replace("module D", "module D2")
    p.sources["B"] = B.replace("import D ", "import D2 as D ")
    p.sources["C"] = C.replace("import D\n", "import D2 as D\n")
    p.build("D renamed", "none")
    p.build("no edit", "check1")
    p.sources = dict(PROGRAM)
    del p.sources["D"]
    # The message suggests names, which it takes from what is known of the project, so of the modules of earlier builds too.
    p.build("D gone but imported", fails="title")
    p.build("the same again", fails="title")
    p.sources = dict(PROGRAM)
    p.build("taken back", "none")
    p.sources["B"] = "module B exposing (show)\n\n\nshow : Int -> String\nshow n =\n    String.fromInt n\n"
    p.sources["C"] = "module C exposing (label)\n\n\nlabel : String -> String\nlabel s =\n    s\n"
    p.build("D no longer imported", "none")
    p.build("no edit", "check1")
    del p.sources["D"]
    p.build("D deleted, which nothing imports", "check1")


class WithPackage(Project):
    """The program with a package of its own, given by --local-package or --kernel-package."""

    def __init__(self, args, name):
        self.package = "0"
        super().__init__(args, name)
        self.elm_json = json.loads(json.dumps(ELM_JSON))
        self.elm_json["dependencies"]["direct"]["eco/endearly"] = "1.0.0"
        self.sources["C"] = C.replace("import D\n", "import D\nimport Extra\n").replace("k * n +", "Extra.more k * n +")
        self.dir = os.path.join(args.out, name, "package")
        self.set("n + 1")

    def set(self, body, more=""):
        os.makedirs(os.path.join(self.dir, "src"), exist_ok=True)
        with open(os.path.join(self.dir, "elm.json"), "w", encoding="utf-8") as f:
            json.dump({"type": "package", "name": "eco/endearly", "summary": "A test", "license": "BSD-3-Clause", "version": "1.0.0", "exposed-modules": ["Extra"],
                       "elm-version": "0.19.0 <= v < 0.20.0", "dependencies": {"elm/core": "1.0.0 <= v < 2.0.0"}, "test-dependencies": {}}, f)
        with open(os.path.join(self.dir, "src", "Extra.elm"), "w", encoding="utf-8") as f:
            f.write(f"module Extra exposing (more)\n\n{{-| Extra\n\n@docs more\n\n-}}\n\n\n{{-| More.\n-}}\nmore : Int -> Int\nmore n =\n    {body}\n{more}")
        self.package = body + more

    def packages(self):
        return self.package


class WithJsonPackage(WithPackage):
    """The program with a package that depends on elm/json, whose version the program chooses. `text` is the package's module."""

    def __init__(self, args, name, folder, text, json_version="1.1.4"):
        self.text = text
        super().__init__(args, os.path.join(name, folder))
        self.elm_json["dependencies"]["direct"]["elm/json"] = json_version
        self.extra = ("--local-package", f"eco/endearly={self.dir}")

    def set(self, _body, more=""):
        super().set("n", more)
        path = os.path.join(self.dir, "elm.json")
        with open(path, encoding="utf-8") as f:
            outline = json.load(f)
        outline["dependencies"]["elm/json"] = "1.0.0 <= v < 2.0.0"
        with open(path, "w", encoding="utf-8") as f:
            json.dump(outline, f)
        with open(os.path.join(self.dir, "src", "Extra.elm"), "w", encoding="utf-8") as f:
            f.write(self.text)
        self.package = self.text

    def change(self, text):
        self.text = text
        self.set("")

    def artefacts(self):
        """The paths of the package's typed artefacts in the package cache, of this text of it."""
        home = os.environ.get("ECO_HOME") or os.path.expanduser("~/.eco")
        found = []
        for path in glob.glob(os.path.join(home, "*", "packages", "eco", "endearly", "*", "typed-artifacts.dat")):
            with open(os.path.join(os.path.dirname(path), "src", "Extra.elm"), encoding="utf-8") as f:
                if f.read() == self.text:
                    found.append(path)
        return found


def json_package(body, comment="More.", also="", exposes=""):
    """The text of a package's module."""
    return (f"module Extra exposing (more{exposes})\n\n{{-| Extra\n\n@docs more{exposes}\n\n-}}\n\nimport Json.Encode\n\n\n{also}"
            f"{{-| {comment}\n-}}\nmore : Int -> Int\nmore n =\n    {body} + String.length (Json.Encode.encode 0 (Json.Encode.int n))\n")


def sets_of_versions(path):
    """How many sets of versions of its dependencies a package's typed artefacts are for."""
    with open(path, "rb") as f:
        return int.from_bytes(f.read(SETS_AT + 4)[SETS_AT:], "big")


def remade_for_another(args, name, text):
    """A program that has been built, whose package was then compiled again for a program with another version of elm/json."""
    p = WithJsonPackage(args, name, "one", text)
    # An earlier run of this script may have left the artefacts with both versions in them.
    for path in p.artefacts():
        os.remove(path)
    p.build("base", "none", extra=p.extra)
    p.build("no edit", "check1", extra=p.extra)
    path, = p.artefacts()
    before = sets_of_versions(path)
    q = WithJsonPackage(args, name, "other", text, "1.1.3")
    q.build("the other program", "none", extra=q.extra)
    if (before, sets_of_versions(path)) != (1, 2):
        raise Wrong(f"the artefacts are for {before} and then {sets_of_versions(path)} sets of versions, not for 1 and then 2")
    return p


@case
def package_remade_for_another_program(args, name):
    p = remade_for_another(args, name, json_package("n + 1", "For a build without an edit."))
    p.build("no edit after the package was made again", "check1", extra=p.extra)


@case
def package_remade_and_an_edit(args, name):
    p = remade_for_another(args, name, json_package("n + 1", "For a build with an edit."))
    p.sources["C"] = p.sources["C"].replace("scale 2 5", "scale 2 6")
    log = p.build("an edit after the package was made again", "none", extra=p.extra)
    computed = re.findall(r"^DEFINITIONS computed (.*)$", log, re.M)
    if [w.split("/")[-1] for line in computed for w in line.split()] != ["C"]:
        raise Wrong(f"the definitions of other modules than C were computed again: {computed or 'more than the line names'}")


def program_of(path):
    """What a package's typed artefacts hold for generating code, which is what they are hashed by: all but the list and the interfaces."""
    with open(path, "rb") as f:
        data = f.read()
    return data[SETS_AT + int.from_bytes(data[1:SETS_AT], "big"):]


@case
def package_interface_alone_changes(args, name):
    """An edit of a package that changes what its modules are compiled against, and nothing of what code is generated from: the package's hash is what
    it was, and the edit must be seen all the same, since the project's modules are compiled again."""
    alias = "{{-| A size.\n-}}\ntype alias Size =\n    {}\n\n\n".format
    first = json_package("n + 1", also=alias("Int"), exposes=", Size")
    p = WithJsonPackage(args, name, "one", first)
    p.sources["C"] = p.sources["C"].replace("import Extra\n", "import Extra exposing (Size)\n").replace("scale 2 5", "scale 2 5 ++ show size").rstrip("\n") \
        + "\n\n\nsize : Size\nsize =\n    7\n\n\nshow : a -> String\nshow _ =\n    \"\"\n"
    p.sources["C"] = p.sources["C"].replace("String.fromInt (scale 2 5 ++ show size)", "String.fromInt (scale 2 5) ++ show size")
    p.build("base", "none", extra=p.extra)
    p.build("no edit", "check1", extra=p.extra)
    path, = p.artefacts()
    steps = [("another type behind an alias", json_package("n + 1", also=alias("Float"), exposes=", Size"), "none", False),
             ("the alias is not exposed any more", json_package("n + 1", also=alias("Float")), None, True),
             ("and is again, with a comment that is new", json_package("n + 1", "Even more.", also=alias("Float"), exposes=", Size"), None, False),
             ("as at first", first, None, False)]
    for what, text, ended, fails in steps:
        p.change(text)
        p.build(what, ended, extra=p.extra, fails=fails)
        now, = p.artefacts()
        if now == path or program_of(now) != program_of(path):
            raise Wrong(f"{what}: this edit was to leave what code is generated from as it is, so the case shows nothing")
        path = now
        if not fails:
            p.build("no edit", "check1", extra=p.extra)


@case
def local_package(args, name):
    p = WithPackage(args, name)
    extra = ("--local-package", f"eco/endearly={p.dir}")
    p.build("base", "none", extra=extra)
    p.build("no edit", "check1", extra=extra)
    p.set("n + 2")
    p.build("the package edited", "none", extra=extra)
    p.build("no edit", "check1", extra=extra)
    p.set("n + 2", UNUSED)
    p.build("an unused function in the package", "check2", extra=extra)
    p.build("no edit", "check1", extra=extra)
    p.set("n + 1")
    p.build("taken back", "none", extra=extra)


@case
def damaged_entry(args, name):
    p = Project(args, name)
    p.build("base")
    path, = p.kept()
    with open(path, "rb") as f:
        good = f.read()

    def flip(at):
        return good[:at] + bytes([good[at] ^ 1]) + good[at + 1:]

    kinds = {
        "cut short by one byte": good[:-1], "cut short in the header": good[:50], "cut in half": good[:len(good) // 2], "empty": b"", "a byte longer": good + b"\0",
        "a bit of the version": flip(4), "a bit of the kind": flip(8), "a bit of the inputs": flip(120), "a bit of the state": flip(120 + 64),
        "a bit of the output": flip(len(good) - 100), "the last bit": flip(len(good) - 1), "not an entry": b"hello " * 100,
    }
    for kind, data in kinds.items():
        with open(path, "wb") as f:
            f.write(data)
        p.build(f"{kind}", "none", "damaged-kept-output")
        p.build(f"healed after {kind}", "check1")
    os.remove(path)
    p.build("removed", "none", "no-kept-output")
    p.build("healed after removed", "check1")
    os.remove(path)
    os.mkdir(path)
    p.build("a folder in its place", "none")
    os.rmdir(path)
    p.build("and gone", "none")
    p.build("healed at last", "check1")


@case
def killed_build(args, name):
    """A build that was killed has written some of its files. Each file that a build writes is taken back, and each is the only one kept."""
    p = Project(args, name)
    p.build("base")
    stuff = os.path.join(p.cwd, "eco-stuff")
    before, after = os.path.join(args.out, name, "before"), os.path.join(args.out, name, "after")
    shutil.copytree(stuff, before)

    def tree(base):
        out = {}
        for d, _, names in os.walk(base):
            for n in names:
                with open(os.path.join(d, n), "rb") as f:
                    out[os.path.relpath(os.path.join(d, n), base)] = f.read()
        return out

    edits = {"a change": ("D", D.replace("n * n", "n * n + 7"), "none"), "an unused function": ("D", D + UNUSED, "check2")}
    for what, (module, text, ended) in edits.items():
        p.sources = {**PROGRAM, module: text}
        shutil.rmtree(stuff)
        shutil.copytree(before, stuff)
        p.build(what, ended)
        if os.path.exists(after):
            shutil.rmtree(after)
        shutil.copytree(stuff, after)
        old, new = tree(before), tree(after)
        changed = sorted(f for f in new if old.get(f) != new[f])
        if not any(f.endswith(".ecuk") for f in changed):
            raise Wrong(f"{what}: the build changed no entry of the store")

        def state(start, file, take):
            """The folder `start` with `file` as it is in the tree `take`. A build that is killed can leave any artefact of a module without
            the entry of d.dat that describes it, and another build at the same time the other way round (BUILD_006)."""
            shutil.rmtree(stuff)
            shutil.copytree(start, stuff)
            path = os.path.join(stuff, file)
            if file in take:
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as out:
                    out.write(take[file])
            elif os.path.exists(path):
                os.remove(path)

        for f in changed:
            state(after, f, old)
            p.build(f"{what}: all but {f}")
            state(before, f, new)
            p.build(f"{what}: only {f}")
            # The build that was killed was of the edited source, and the next one is of the source before.
            p.sources = dict(PROGRAM)
            state(before, f, new)
            p.build(f"{what}: only {f}, then taken back")
            state(after, f, old)
            p.build(f"{what}: all but {f}, then taken back")
            p.sources = {**PROGRAM, module: text}


@case
def sweep_between(args, name):
    """A store that keeps nothing it need not: no grace period, and a sweep in every build."""
    p = Project(args, name)
    limits = {"names": {"cacheGraceMinutes": 0}}
    p.sources["E"] = A.replace("port module A", "port module E").replace("B.show 1", "B.show 2").replace("port out", "port outE").replace("out (S", "outE (S")
    p.build("A", config=limits)
    p.build("E", config=limits, roots=("E",))
    p.build("A again", "check1", config=limits)
    for i in range(3):
        p.sources["D"] = D.replace("n * n", f"n * n + {i}")
        p.build(f"edit {i}", "none", config=limits)
        p.build(f"edit {i} again", "check1", config=limits)
    p.sources["D"] += UNUSED
    p.build("an unused function", "check2", config=limits)
    p.build("no edit", "check1", config=limits)
    p.build("E, swept in between by A", config=limits, roots=("E",))
    p.build("E again", "check1", config=limits, roots=("E",))


@case
def early_end_counts_as_use(args, name):
    """An early end sweeps nothing, but the entry and the manifest get the time of now, so the project is not idle."""
    p = Project(args, name)
    p.build("base")
    entries = [os.path.join(p.cwd, "eco-stuff", f) for f in p.files() if f.endswith(".ecum")] + p.kept()
    if len(entries) != 2:
        raise Wrong(f"not one manifest and one kept output: {entries}")
    for ended in ("check1", "check2"):
        old = time.time() - 40 * 86400
        for path in entries:
            os.utime(path, (old, old))
        if ended == "check2":
            p.sources["D"] = D + UNUSED
        p.build(f"an early end at {ended}", ended)
        for path in entries:
            if os.path.getmtime(path) < time.time() - 86400:
                raise Wrong(f"{ended}: {path} still has its old time")


@case
def verify_and_shuffle(args, name):
    p = Project(args, name)
    p.build("base")
    log = p.build("both caches in verify", "none", config={"names": {"unitCache": "verify", "specState": "verify"}})
    if not re.search(r"^STATE .*\bkept=[1-9]", log, re.M):
        raise Wrong("the state file was not verified")
    if not re.search(r"^CACHE hits=[1-9]", log, re.M):
        raise Wrong("the unit cache was not looked at")
    p.build("only the state file in verify", "none", "state-file-mode", config={"names": {"specState": "verify"}})
    p.build("only the unit cache in verify", "none", "unit-cache-mode", config={"names": {"unitCache": "verify"}})
    for seed in (1, 2):
        log = p.build(f"shuffled {seed}", "none", "shuffle", config={"test": {"shuffle": seed, "shuffleSolver": True}})
        if not re.search(r"^NAMES ", log, re.M):  # written after code generation
            raise Wrong("the shuffled build generated no code")
    p.build("another test setting", "none", "test-setting", config={"test": {"itemTimes": True}})
    p.build("a normal build", "check1")


@case
def reports(args, name):
    """A build that is asked for a report must make it."""
    p = Project(args, name)
    p.build("base")
    dump = os.path.join(args.out, name, "units.dump")
    p.build("a dump of the units", "none", "report", config={"names": {"unitsDump": dump}})
    if not os.path.exists(dump):
        raise Wrong("the dump was not written")
    p.build("mono.validate", "none", "report", config={"mono": {"validate": True}})
    p.build("a normal build", "check1")


@case
def one_cache_off(args, name):
    p = Project(args, name)
    for i, (unit, state) in enumerate((("on", "off"), ("off", "on"), ("off", "off"))):
        names = {"names": {"unitCache": unit, "specState": state}}
        p.build(f"unit cache {unit}, state file {state}", "none", config=names)
        p.build(f"unit cache {unit}, state file {state}, again", "none", config=names)
        if p.kept():
            raise Wrong("an output was kept")
    p.build("both on")
    p.build("both on, again", "check1")
    p.build("the unit cache off", "none", config={"names": {"unitCache": "off"}})
    p.sources["D"] = D + UNUSED
    p.build("an edit with the unit cache off", "none", config={"names": {"unitCache": "off"}})
    p.build("both on after that")
    p.build("--no-cache", "none", extra=("--no-cache",))


@case
def the_setting_off(args, name):
    p = Project(args, name)
    off = {"endEarly": False}
    p.build("base", "none", "end-early-off", config=off)
    p.build("no edit", "none", "end-early-off", config=off)
    if p.kept():
        raise Wrong("an output was kept")
    p.build("on")
    p.build("on, no edit", "check1")
    p.build("off again", "none", "end-early-off", config=off)


@case
def incremental_off(args, name):
    p = Project(args, name)
    p.build("base", "none", "incremental-off", incremental=False)
    p.build("no edit", "none", "incremental-off", incremental=False)
    if [f for f in p.files() if f.endswith((".ecuk", ".ecot", ".ecum", ".mlirbc"))]:
        raise Wrong(f"a build that keeps no caches wrote some: {p.files()}")
    p.build("on", "none", incremental=True)
    p.build("on, no edit", "check1", incremental=True)
    files = p.files()
    p.build("off again", "none", "incremental-off", incremental=False)
    if p.files() != files:
        raise Wrong("a build with incremental off changed the set of files")
    p.sources["D"] = D.replace("n * n", "n * n + 1")
    p.build("an edit with it off", "none", "incremental-off", incremental=False)
    p.build("the edit with it on", "none", incremental=True)


@case
def settings_change(args, name):
    p = Project(args, name)
    p.build("base")
    p.build("another inline threshold", "none", config={"inline": {"hofThreshold": 101}})
    p.build("the first again", "check1")
    p.build("a limit of the specs", "none", "settings", config={"mono": {"limits": {"specBreadth": 4000}}})
    p.build("the first once more", "none", "settings")
    # A limit that a pass reads in two modes, of which the one that is on by default is not the one that the limit is named after
    # (cse.maxPerDef, read by the hash-only mode of cse.hashMerge too): alone, and together with an edit. No limit on how much of the program
    # an edit may reach, so that the build with the edit would leave work out if it took the facts of the other setting for its own.
    limit, free = {"cse": {"maxPerDef": 0}, "names": {"factsMost": 0}}, {"names": {"factsMost": 0}}
    for edit in (False, True):
        q = Project(args, os.path.join(name, "limit-and-edit" if edit else "limit"), HASHES)
        q.elm_json = SYSTEM_JSON
        if q.clean(list(OPTIMIZED), {}, ["A"], [])[0] == q.clean(list(OPTIMIZED), {"cse": {"maxPerDef": 0}}, ["A"], [])[0]:
            raise Wrong("the limit of merged hashes changes nothing in this program, so the case shows nothing")
        q.build("base", config=free)
        if edit:
            q.sources["Other"] = HASHES["Other"].replace("n * 2", "n * 3")
        q.build("another limit of merged hashes" + (" and an edit" if edit else ""), "none", config=limit, skipped=False)
        q.build("the same again", "check1", config=limit)
        q.build("the first limit again", "none" if edit else "check1", config=free)
    # With the inliner before the monomorphizer the monomorphizer keeps no state file and the build keeps no output. So every build makes everything
    # and says why, with an edit and without one.
    first = {"inline": {"preMono": True}, "names": {"factsMost": 0}}
    r = Project(args, os.path.join(name, "inliner-first"))
    r.build("base", config=first, skipped="no-state-file")
    r.sources["D"] = D.replace("n * n", "n * n + 1")
    r.build("an edit", "none", config=first, skipped="no-state-file")
    r.build("no edit", "none", config=first, skipped="no-state-file")


@case
def facts_not_written(args, name):
    """The folder of the store that holds the facts takes no new folder while a build with an edit runs, so the files of the new parts cannot be
    written. The build says so (`write-failed`) and its output is right. The index stays the one of the build before, while the state file is the
    new one; so the next build, with the folder as it was, finds the index to be of another state file and makes everything, and the build
    after that leaves work out again."""
    if os.geteuid() == 0:
        return  # root writes where it likes
    free = {"names": {"factsMost": 0}}
    p = Project(args, name)
    p.build("base", config=free)
    keys = [d for d, _, _ in os.walk(os.path.join(p.cwd, "eco-stuff")) if os.path.basename(d) == "key"]
    if not keys:
        raise Wrong("no folder of the store to take the right to write from")
    p.sources["D"] = D.replace("n * n", "n * n + 1")
    for d in keys:
        os.chmod(d, 0o555)
    try:
        log = p.build("an edit while the facts cannot be written", "none", config=free)
    finally:
        for d in keys:
            os.chmod(d, 0o755)
    if not re.search(r"^FACTS written=0 reason=write-failed", log, re.M):
        raise Wrong("the build did not say that it could not write the facts, so the case shows nothing")
    p.sources["C"] = C.replace("    k * n +", "    k * n + 2 +")
    p.build("another edit, the folder as it was", "none", config=free, skipped="other-state-file")
    p.sources["D"] = D.replace("n * n", "n * n + 2")
    p.build("a third edit", "none", config=free, skipped=True)


@case
def files_gone(args, name):
    """A cache of another kind that is missing or damaged."""
    p = Project(args, name)
    p.build("base")
    stuff = os.path.join(p.cwd, "eco-stuff")
    for file in p.files():
        path = os.path.join(stuff, file)
        if file.endswith(".mlirbc") or not os.path.exists(path):
            continue
        with open(path, "rb") as f:
            good = f.read()
        os.remove(path)
        p.build(f"{file} removed", fails=False)
        with open(path, "wb") as f:
            f.write(good)
        p.build(f"{file} as it was")


def other_target(p, what, target, flags=OPTIMIZED):
    """Builds with the caches into `target`, which is no ordinary file, and returns the counters."""
    p.write()
    try:
        r = subprocess.run(p.command(p.cwd, flags, out=target), cwd=p.cwd, env=dict(os.environ, ECO_INCREMENTAL="1"), stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    except subprocess.TimeoutExpired:
        raise Wrong(f"{what}: the build does not end") from None
    log = r.stdout.decode("utf-8", "replace")
    if r.returncode != 0:
        raise Wrong(f"{what}: it fails: {message(log)[-500:]}")
    return counters(log)


@case
def target_that_keeps_nothing(args, name):
    """The kept output is what was generated, not what the target holds: /dev/null gives nothing back."""
    if not os.path.exists("/dev/null"):
        return
    for mode, flags in (("optimized", OPTIMIZED), ("dev", ())):
        p = Project(args, os.path.join(name, mode))
        os.symlink("/dev/null", os.path.join(p.cwd, "null.mlir"))
        other_target(p, "a link to /dev/null", "null.mlir", flags)
        p.build("a real target after it", "check1", flags=flags)
        ended = other_target(p, "a link to /dev/null again", "null.mlir", flags)["endedAt"]
        if ended != "check1":
            raise Wrong(f"a link to /dev/null again: endedAt={ended}, not check1")
        p.build("a real target again", "check1", flags=flags)


@case
def target_is_a_pipe(args, name):
    """A build writes a pipe once and never reads it, whether it generates its output or takes the kept one."""
    if not hasattr(os, "mkfifo"):
        return
    for mode, flags in (("optimized", OPTIMIZED), ("dev", ())):
        p = Project(args, os.path.join(name, mode))
        want, _ = p.clean(list(flags), {}, ["A"], [])
        pipe, got = os.path.join(p.cwd, "pipe.mlir"), os.path.join(args.out, name, mode, "got")
        os.mkfifo(pipe)
        for what, ended in (("the first build", "none"), ("no edit", "check1")):
            with open(got, "wb") as f:
                reader = subprocess.Popen(["cat", pipe], stdout=f)
            try:
                stats = other_target(p, f"{mode}, {what}, into a pipe", "pipe.mlir", flags)
                reader.wait(timeout=30)
            finally:
                reader.kill()
                reader.wait()
            if stats["endedAt"] != ended:
                raise Wrong(f"{mode}, {what}, into a pipe: endedAt={stats['endedAt']}, not {ended}")
            with open(got, "rb") as f:
                if f.read() != want:
                    raise Wrong(f"{mode}, {what}: the pipe got another output than that of a clean build")
        p.build("a file after the pipe", "check1", flags=flags)


@case
def run_and_make(args, name):
    """`eco run --optimize` and `eco make --optimize` in turn in one folder. They share the caches, the facts and the kept output, so each goes on
    from what the other left. What `eco run` hands to eco-run must be the output of a clean build too."""
    p = Project(args, name)
    seen, spy = os.path.join(args.out, name, "seen.mlir"), os.path.join(args.out, name, "spy.sh")
    # In place of eco-run: keeps the program that it is given.
    with open(spy, "w", encoding="utf-8") as f:
        f.write(f'#!/bin/sh\nfor a in "$@"; do case "$a" in *.mlir) cp "$a" "{seen}";; esac; done\nexit 0\n')
    os.chmod(spy, 0o755)

    def run(what, skipped=None):
        p.write()
        p.n += 1
        if os.path.exists(seen):
            os.remove(seen)
        cmd = [a for a in p.command(p.cwd) if not a.startswith("--output=")]
        cmd[1] = "run"
        r = subprocess.run(cmd, cwd=p.cwd, env=dict(os.environ, ECO_INCREMENTAL="1", ECO_RUN=spy), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=600)
        log = r.stdout.decode("utf-8", "replace")
        with open(os.path.join(args.out, name, f"{p.n:02d}-run.log"), "w", encoding="utf-8") as f:
            f.write(log)
        # An eco that cannot start eco-run says where it left the program.
        left = re.search(r"The compiled program is kept at\s+(\S+\.mlir)", log)
        path = seen if os.path.exists(seen) else (left[1] if left else None)
        if not path or not os.path.exists(path):
            raise Wrong(f"{what}: eco run compiled no program: {message(log)[-500:]}")
        want, _ = p.clean(list(OPTIMIZED), {}, ["A"], [])
        with open(path, "rb") as f:
            if f.read() != want:
                raise Wrong(f"{what}: eco run made another program than a clean build ({p.n:02d}-run.log)")
        said = left_out(log)
        SKIPPED.append((f"{name} {p.n:02d}-run-{what}", said))
        if facts_reasons.unlisted(log):
            raise Wrong(f"{what}: it made everything for a reason that the list does not have: {said} ({p.n:02d}-run.log)")
        if skipped is False and said == "skipped":
            raise Wrong(f"{what}: it left work out ({p.n:02d}-run.log)")

    run("first")
    p.build("make after run", "check1")
    p.sources["D"] = D.replace("n * n", "n * n + 5")
    run("an edit")
    p.build("make of the edit after its run", "check1")
    p.sources["C"] = C.replace("    k * n +", "    k * n + 2 +")
    p.build("make of another edit")
    run("the other edit after its make")
    p.sources = dict(PROGRAM)
    run("both taken back")
    p.build("make after that", "check1")
    p.sources["D"] = D + UNUSED
    p.build("an unused function, make")
    run("an unused function, run")


@case
def two_builds_at_once(args, name):
    """Another build writes the target while this one has written it and not yet kept its output. This one is stopped as soon as the
    file is whole. Whether that was in time is seen from the kept output, which must not be there yet; if it is, or the build has
    ended, the case tries again."""
    if not hasattr(signal, "SIGSTOP"):
        return
    changed = {**PROGRAM, "D": D.replace("n * n", "n * n + 1")}
    for mode, flags in (("optimized", OPTIMIZED), ("dev", ())):
        for attempt in range(40):
            p = Project(args, os.path.join(name, f"{mode}-{attempt}"))
            size, out = len(p.clean(list(flags), {}, ["A"], [])[0]), os.path.join(p.cwd, "out.mlir")
            first = subprocess.Popen(p.command(p.cwd, flags), cwd=p.cwd, env=dict(os.environ, ECO_INCREMENTAL="1"), stdin=subprocess.DEVNULL,
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                while first.poll() is None:
                    if os.path.exists(out) and os.path.getsize(out) == size:
                        first.send_signal(signal.SIGSTOP)
                        os.waitpid(first.pid, os.WUNTRACED)
                        break
                in_time = first.returncode is None and not p.kept()
                if in_time:
                    p.sources = dict(changed)
                    p.build("the other build", "none", flags=flags)
            finally:
                if first.returncode is None:
                    first.send_signal(signal.SIGCONT)
                    first.wait()
            if in_time:
                p.sources = dict(PROGRAM)
                p.build("the source of the build that was stopped", flags=flags)
                p.build("no edit", "check1", flags=flags)
                p.sources = dict(changed)
                # Which of the two builds wrote its facts last is a matter of timing. When it was the other build, the store has the facts and the
                # state file of this very source, and this build may leave everything out: that its output is the one of a clean build is what counts.
                p.build("the source of the other build", flags=flags)
                break
        else:
            raise Wrong(f"{mode}: no build of {attempt + 1} could be stopped in time")


@case
def dev_no_edit(args, name):
    p = Project(args, name)
    p.build("base", "none", "no-kept-output", flags=())
    p.build("no edit", "check1", "none", flags=())


@case
def dev_comment(args, name):
    p = Project(args, name)
    p.build("base", flags=())
    p.sources["D"] = D.replace("area : Shape", "-- a comment\n\n\narea : Shape")
    p.build("a comment", args.moved, "none", flags=())
    p.build("no edit", "check1", flags=())


@case
def dev_unused_function(args, name):
    p = Project(args, name)
    p.build("base", flags=())
    p.sources["D"] = D + UNUSED
    p.build("an unused function added", "check2", "none", flags=())
    p.build("no edit", "check1", flags=())
    p.sources["D"] = D.replace("n * n", "n * n + 1") + UNUSED
    p.build("a used function changed", "none", "none", flags=())


@case
def dev_failed_build(args, name):
    """A failed build in between: a type error, and a port of a type with a function in it, which is found after the state file is written."""
    p = Project(args, name)
    p.build("base", flags=())
    p.sources["D"] = D.replace("n * n", 'n * "n"')
    p.build("a type error", flags=(), fails=True)
    p.sources["D"] = D
    p.build("taken back", "check1", flags=())
    p.sources.update(bad_port())
    if "STATE " not in p.build("a port of a type with a function in it", flags=(), fails=True):
        raise Wrong("the failing build wrote no state file, so the case shows nothing")
    p.build("the same again", flags=(), fails=True)
    p.sources = {**PROGRAM, "D": D + UNUSED}
    p.build("an unused function, after the failed builds left another state file", flags=())
    p.build("no edit", "check1", flags=())
    p.sources = dict(PROGRAM)
    p.build("all taken back", "check2", flags=())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--moved", default="check1", help="where a build must end after an edit that only moves lines")
    ap.add_argument("--facts-most", type=int, help="the value of names.factsMost in every build; 0 takes away the limit past which a build makes everything "
                    "(names.facts), so that the builds of these small programs leave work out where they can")
    ap.add_argument("--eco-run", help="an eco-run, for the case run-and-make when ECO can start it; not needed for an ECO that cannot")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("cases", nargs="*")
    args = ap.parse_args()
    if args.list:
        print("\n".join(CASES))
        return 0
    args.eco, args.out = os.path.abspath(args.eco), os.path.abspath(args.out)
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    chosen = args.cases or list(CASES)
    unknown = [c for c in chosen if c not in CASES]
    if unknown:
        sys.exit(f"end-early: no such case: {', '.join(unknown)}")

    def run(name):
        os.makedirs(os.path.join(args.out, name))
        try:
            CASES[name](args, name)
        except Wrong as e:
            return str(e)
        except Exception as e:  # a fault of the case itself must not hide the others
            return f"{type(e).__name__}: {e}"
        return None

    failures = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for name, wrong in zip(chosen, pool.map(run, chosen)):
            failures += wrong is not None
            print(f"FAIL {name}: {wrong}" if wrong else f"OK {name}", flush=True)
    tally = {}
    for _, said in SKIPPED:
        tally[said] = tally.get(said, 0) + 1
    print(f"left out: {len(SKIPPED)} builds with the caches, {dict(sorted(tally.items()))}", flush=True)
    for name, said in sorted(SKIPPED):
        if said not in ("skipped", "silent"):
            print(f"    made everything: {name}: {said}", flush=True)
    print("end-early: " + ("PASS" if failures == 0 else f"FAIL ({failures})") + f", {len(chosen)} cases", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
