#!/usr/bin/env python3
"""Whether a program that was edited and built on the caches of the build before runs as it should (plans/per-module-work-skipping.md).

With `names.facts` at `skip`, a warm build with the caches of `incremental` makes only the parts of the program that the edit concerns and takes the
rest of its output from the caches. The other checks of that compare files of programs written for them. This one takes 40 of the end-to-end test programs (test/elm/src), makes one
small edit to the body of a function of each that changes what the program prints, and compares files and runs:

  - Builds of the program and of the edited program from nothing, `clean-base` and `clean-edit`: a folder of its own each, `incremental` off.
  - Four builds in one folder, `warm`, each on the caches of the one before: the program, the edited one, the program again (`back`), the edited one
    again (`again`). `names.facts` is `skip` there, set here and not left to the compiler's default, and `names.factsMost` is 0: no limit on how
    much of a program an edit may reach, which would end most runs on programs this small.

A program passes when
  - each of the four warm outputs is, byte for byte, that of the clean build of the same source,
  - each warm build after the first says `FACTS skipped=1`, or `skipped=0 reason=too-many`,
  - no warm build gives up the state file that the one before left (`FELL-BACK`),
  - eco-run gives the same with the warm and the clean output of the edited program, and something else with the program before the edit,
  - stock Elm on Node gives the same for the edited program.

The programs print with Debug.log, so they are built with --optimize --debug. A program with no `Debug.` outside its comments is built without
--debug; on 2026-12-31 test/elm/src has none that has a `main`. The line of a program says how it was built.

The programs are those of PROGRAMS, in groups by what they test. One that cannot be used is replaced by the next of RESERVES, and a line `REPLACED name: why`
says so. Only clean builds decide that: the program does not build or run (a missing package), stock Elm prints something else for it before any edit, or no
rewrite of `rewrites` compiles and changes what is printed. A program that is named on the command line is not replaced: it fails then.

Stock Elm is run through test/scripts/run-elm-e2e.js on a copy of the program, with a package cache of its own: a copy of the packages that
test/elm/elm.json names, from $ELM_HOME or ~/.elm. The script asks for no download, and gives Elm a proxy that does not answer.

usage: check-edited-programs.py --eco ECO --eco-run ECO_RUN --out DIR [--elm ELM] [--jobs N] [PROGRAM ...]

DIR is moved aside if it exists. Everything of a program stays in DIR/<program>: the folders above with their logs, and the outputs of the runs (*.run).
Exit 0 iff 40 programs (or those named) were checked and pass. Local only. ECO_HOME says where eco finds its packages.
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

from small_edits_common import fell_back

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SUITE = os.path.join(ROOT, "test", "elm")
WANTED = 40
MOST_TRIES = 12  # rewrites tried for one program
LOCAL_PACKAGES = (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel"))
WARM_CONFIG = {"names": {"facts": "skip", "factsMost": 0}}

PROGRAMS = {
    "closures": ["ClosureCapture03Test", "CapturedStagedFuncCallTest", "HigherOrderFunctionFactoryTest", "PartialAppChainTest",
                 "TemplateCallbackFunctionValueTest"],
    "records": ["RecordUpdateTest", "RecordNestedAccessTest", "RecordWithFunctionsTest", "InnerFunctionOpenRecordTest", "WideRecord33Test"],
    "custom types": ["CustomTypeMultiFieldTest", "RecursiveTreeTest", "TaggedUnionTest", "EraseWrapperBasicTest", "NullableUserTypeTest"],
    "strings and chars": ["StringLengthFormsTest", "StringScratchInlineTest", "RopeAffixDescentTest", "CharCasePredicateTest"],
    "lists": ["ListMapTemplateLongTest", "ListCursorLookaheadTest", "ListSortByKindPreservationTest"],
    "Dict, Set and Array": ["DictMapStagedCaptureTest", "DictDiffFoldlStringKeysTest", "SetTupleListKeyTest", "CharAstralArrayTest"],
    "case": ["CaseNestedRecordAccessTest", "CaseStringManyBranchTest", "LargeDispatchCaseTest", "KnownCtorCaseTest"],
    "let": ["LetMultiFuncTest", "LetRecClosureTest", "LetValueWithOpenTypeTest"],
    "tail calls": ["TailRecCustomCaseTest", "TailCallWrapperRepresentationTest", "TailRecNestedStringCaseTest"],
    "Json": ["NullableMaybeKernelTest", "JsonEncodeBigStringTest", "PortEncodingDecodeTuple2Test"],
    # No program of test/elm/src works with a Bytes value. This one imports the modules.
    "Bytes": ["FunctionValuesChosenByIfCaseAndTupleTest"],
}
RESERVES = ["ClosureCaptureRecordTest", "ListScratchSegmentsTest", "TailRecDecoderLoopTest",
            "MutualRecursionThreeWayTest", "LocalManyCopiesParameterTest", "PolySpecializeRecursiveTest", "MaybeAndThenTest", "ResultAndThenTest",
            "LocalMutualRecursionTypesTest", "EraseWrapperRecursiveTest", "WideRecordDecoder26Test", "SretCtorTest", "NestedTypeTest", "RecursiveFibonacciTest",
            "CaseDeeplyNestedTest", "FunctionMultiArgTest", "TupleReadInsideLocalLoopTest", "NullableMaybeFlowTest", "TailRecFoldlCaseTest",
            "PolymorphicRecursionFiniteWrapTest", "CombinatorSPalindromeTest", "FloatPowTest", "HigherOrderTest"]


# --- the edit ---------------------------------------------------------------

TOKEN = re.compile(r'(?P<comment>\{-.*?-\}|--[^\n]*)|(?P<string>"""(?:\\.|.)*?"""|"(?:\\.|[^"\\\n])*")|(?P<char>\'(?:\\.[^\']*|[^\'])\')'
                   r'|(?P<int>(?<![\w.])\d+(?![\w.]))', re.S)


def without_comments(text):
    """`text` with spaces in place of its comments. Offsets stay."""
    return TOKEN.sub(lambda m: re.sub(r"[^\n]", " ", m[0]) if m["comment"] else m[0], text)


def bodies(code):
    """The bodies of the top-level values and functions: (name, start, end)."""
    starts = [m.start() for m in re.finditer(r"^\S", code, re.M)] + [len(code)]
    found = []
    for start, end in zip(starts, starts[1:]):
        head = re.match(r"([a-z]\w*)\b(?!\s*:)[^=]*=", code[start:end])
        if head and head[1] not in ("module", "import", "type", "port"):
            found.append((head[1], start + head.end(), end))
    return found


def rewrites(text):
    """The edits to try, in order: (what it does, the edited text). Those of functions other than `main` come first, so that an edit reaches a part of the
    program only, and those that change a number or a text that the function works with come before those that only change what Debug.log is told."""
    code = without_comments(text)
    ranked = []
    for name, start, end in bodies(code):
        in_main = name == "main"

        def add(rank, what, at, to, new):
            ranked.append((rank, at, f"{name}, line {text.count(chr(10), 0, at) + 1}: {what}", text[:at] + new + text[to:]))

        for m in TOKEN.finditer(code, start, end):
            before, after = code[start:m.start()], code[m.end():end]
            if re.match(r"\s*(->|::)", after) or m["comment"] or m["char"]:
                continue
            result = re.search(r"(->|=|\bthen|\belse)\s*$", before) and not re.search(r"[=/<>]=\s*$", before) and re.match(r"[ ]*(\n|$)", after)
            if m["int"]:
                new = str(int(m[0]) + 1)
                if re.search(r"(-|//|\^|[=/<>]=|[<>])\s*$", before):
                    continue  # often what ends a recursion
                if re.search(r"[+*]\s*$", before):
                    add(5 if in_main else 0, f"{m[0]} -> {new}", m.start(), m.end(), new)
                elif result:
                    add(5 if in_main else 1, f"{m[0]} -> ({m[0]} + 1)", m.start(), m.end(), f"({m[0]} + 1)")
                else:
                    add(5 if in_main else 3, f"{m[0]} -> {new}", m.start(), m.end(), new)
            elif m["string"] and not m[0].startswith('"""'):
                new = m[0][:-1] + '!"'
                label = re.search(r"\bDebug\.log\s*$", before)
                add(7 if label else 6 if in_main else 1 if result else 2, f"{m[0]} -> {new}", m.start(), m.end(), new)
        for m in re.compile(r'\bDebug\.log "[^"\n]*" (\([^\n]*\))[ ]*$', re.M).finditer(code, start, end):
            add(4, f"{m[1]} -> ({m[1]} + 1)", m.start(1), m.end(1), f"({m[1]} + 1)")
    return [(what, edited) for _, _, what, edited in sorted(ranked)]


# --- builds and runs --------------------------------------------------------


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def call(cmd, cwd, env, timeout):
    """Runs `cmd`: (exit code or None if it was stopped, stdout, stderr)."""
    try:
        r = subprocess.run(cmd, cwd=cwd, env=dict(os.environ, **env), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        return r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return None, "", f"stopped after {timeout} s"


class Unusable(Exception):
    """The program cannot be used, for a reason that has nothing to do with warm builds."""


class Program:
    def __init__(self, args, name):
        self.args, self.name = args, name
        self.folder = os.path.join(args.out, name)
        self.files = {}  # the other modules of test/elm/src that the program imports
        self.text = self.source(name)
        waiting = [self.text]
        while waiting:
            for module in re.findall(r"^import (\w+)\b(?!\.)", waiting.pop(), re.M):
                if module not in self.files and os.path.exists(os.path.join(SUITE, "src", module + ".elm")):
                    self.files[module] = self.source(module)
                    waiting.append(self.files[module])
        self.debug = any("Debug." in without_comments(t) for t in [self.text, *self.files.values()])
        self.edit, self.said, self.partial = None, {}, {}

    @staticmethod
    def source(name):
        with open(os.path.join(SUITE, "src", name + ".elm"), encoding="utf-8") as f:
            return f.read()

    def sources(self, where, text):
        for module, content in {**self.files, self.name: text}.items():
            path = os.path.join(where, "src", module + ".elm")
            if not os.path.exists(path) or read(path) != content.encode():
                write(path, content)
        if not os.path.exists(os.path.join(where, "elm.json")):
            shutil.copy(os.path.join(SUITE, "elm.json"), where)

    def build(self, folder, text, tag="out", warm=False):
        """Builds `text` in `folder`: (path of the output, or None if the build failed; log). The output is always written to out.mlir, then copied."""
        where = os.path.join(self.folder, folder)
        self.sources(where, text)
        out = os.path.join(where, "out.mlir")
        if os.path.exists(out):
            os.remove(out)
        cmd = [self.args.eco, "make", f"src/{self.name}.elm", "--optimize", *(["--debug"] if self.debug else []), "--stats", "--output=out.mlir"]
        if warm:
            write(os.path.join(where, "config.json"), json.dumps(WARM_CONFIG))
            cmd += ["--config", "config.json"]
        for name, d in LOCAL_PACKAGES:
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        code, stdout, stderr = call(cmd, where, {"ECO_INCREMENTAL": "1" if warm else "0"}, 600)
        log = f"{stdout}\n{stderr}"
        write(os.path.join(where, f"{tag}.log"), log)
        if code != 0 or not os.path.exists(out):
            return None, f"exit code {code}: {failure(log)}"
        if fell_back(log):
            return None, f"it did not use the stored state file to the end: {fell_back(log)}"
        if tag != "out":
            shutil.copy(out, os.path.join(where, f"{tag}.mlir"))
        return os.path.join(where, f"{tag}.mlir"), log

    def run(self, mlir, tag):
        """What eco-run prints for `mlir`, without the statistics of the garbage collector, or None and why if it fails."""
        code, stdout, stderr = call([self.args.eco_run, "--no-cache", mlir], self.folder, {}, 60)
        printed = stdout.split("=== GC Statistics ===")[0].strip("\n"), stderr.split("[gc-stats]")[0].strip("\n")
        printed = "\n".join(part for part in printed if part)
        write(os.path.join(self.folder, f"{tag}.run"), printed + "\n")
        return (printed, "") if code == 0 else (None, f"eco-run: exit code {code}: {printed[-300:]}")

    def stock(self, text, tag):
        """What the program prints when stock Elm compiles it and Node runs it, or None and why if that fails.

        Now and then Elm 0.19.1 stops because a file of its own elm-stuff is locked, by another thread of the same process. That says nothing about
        the program, so it is tried again, in another folder."""
        for attempt in ("", "-second", "-third"):
            printed, why = self.stock_once(text, tag, f"stock-{tag}{attempt}")
            if printed is not None or "(file is locked)" not in why:
                break
        return printed, why

    def stock_once(self, text, tag, folder):
        repo, work = os.path.join(self.folder, folder), os.path.join(self.folder, folder, "build")
        self.sources(os.path.join(repo, "test", "elm"), text)
        os.makedirs(os.path.join(work, "test", "elm-e2e", self.args.elm_version))
        os.symlink(self.args.elm_home, os.path.join(work, "test", "elm-e2e", self.args.elm_version, "elm-home"))
        nowhere = "http://127.0.0.1:9"
        code, stdout, stderr = call(["node", os.path.join(ROOT, "test", "scripts", "run-elm-e2e.js"), "--elm", self.args.elm, "--repo-root", repo, "--build-dir", work,
                                     "--project", "elm", "--compile-jobs", "1", "--jobs", "1", "--record", self.name],
                                    self.folder, {"HTTP_PROXY": nowhere, "HTTPS_PROXY": nowhere, "http_proxy": nowhere, "https_proxy": nowhere}, 300)
        write(os.path.join(repo, "log"), stdout + stderr)
        # The runner ends with 1 too when a program ran well and printed text that is not ASCII, which its CHECK lines may not have.
        if code != 0 and f"FAIL {self.name}: non-ASCII output;" not in stdout:
            return None, f"stock Elm: exit code {code}: {(stdout + stderr)[-3000:]}"
        printed = read(os.path.join(work, "test", "elm-e2e", self.args.elm_version, "elm", "out", self.name + ".log")).decode("utf-8", "replace")
        printed = "\n".join(line for line in printed.split("\n") if not line.startswith("Compiled in DEV mode.")).strip("\n")
        write(os.path.join(self.folder, f"stock-{tag}.run"), printed + "\n")
        return printed, ""

    def prepare(self):
        """Builds the program from nothing and finds its edit."""
        self.base, log = self.build("clean-base", self.text)
        if self.base is None:
            raise Unusable(f"the clean build fails: {log}")
        self.base_printed, why = self.run(self.base, "clean-base")
        if self.base_printed is None:
            raise Unusable(why)
        expected, why = self.stock(self.text, "base")
        if expected is None:
            raise Unusable(why)
        if expected != self.base_printed:
            raise Unusable(f"stock Elm prints something else before any edit: {first_line(self.base_printed, expected, 'eco', 'stock')}")
        for i, (what, edited) in enumerate(rewrites(self.text)[:MOST_TRIES]):
            folder = f"try{i}"
            mlir, _ = self.build(folder, edited)
            if mlir is None:
                continue
            printed, _ = self.run(mlir, folder)
            if printed is None or printed == self.base_printed:
                continue
            for name in (folder, f"{folder}.run"):
                os.rename(os.path.join(self.folder, name), os.path.join(self.folder, name.replace(folder, "clean-edit")))
            self.edit, self.edited, self.edited_printed = what, edited, printed
            self.clean = os.path.join(self.folder, "clean-edit", "out.mlir")
            return
        raise Unusable("no rewrite compiles and changes what is printed")

    def check(self):
        """Makes the warm builds and compares. Returns what is wrong."""
        wrong = []
        for tag, text, clean in (("base", self.text, self.base), ("edit", self.edited, self.clean), ("back", self.text, self.base), ("again", self.edited, self.clean)):
            mlir, log = self.build("warm", text, tag, warm=True)
            if mlir is None:
                return wrong + [f"the warm build `{tag}` fails: {log}"]
            if read(mlir) != read(clean):
                wrong.append(f"{mlir} is not {clean}; {first_byte(read(mlir), read(clean))}")
            if tag != "base":
                self.said[tag] = said(log)
                if self.said[tag] not in ("skipped", "too-many"):
                    wrong.append(f"the warm build `{tag}` did not leave work out: {self.said[tag]}")
                partial = re.search(r"^FACTS (partial=1 .*)", log, re.M)
                self.partial[tag] = dict(re.findall(r"(\w+)=(\S+)", partial[1])) if partial else {}
            if tag == "edit":
                printed, why = self.run(mlir, "warm-edit")
                if printed is None:
                    wrong.append(f"the warm output of the edited program: {why}")
                elif printed != self.edited_printed:
                    wrong.append(f"the edited program runs otherwise from {mlir}: {first_line(printed, self.edited_printed, 'warm', 'clean')}")
                expected, why = self.stock(self.edited, "edit")
                if expected is None:
                    wrong.append(why)
                else:
                    for which, what in (("warm", printed), ("clean", self.edited_printed)):
                        if what is not None and what != expected:
                            wrong.append(f"stock Elm prints something else for the edited program: {first_line(what, expected, which, 'stock')}")
        return wrong

    def about(self):
        """How it was built, what was edited, and what the warm builds said."""
        told = []
        for tag, word in self.said.items():
            fields = self.partial[tag]
            told.append(f"{tag} {word}" + "".join(f" {k}={fields[k]}" for k in ("parts", "of", "rounds") if k in fields))
        return f"[{'--debug' if self.debug else 'no --debug'}; {self.edit}; {', '.join(told)}]"


def said(log):
    """What a warm build said of leaving work out: `skipped`, the reason for which it made everything, or where it ended early."""
    found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", log, re.M)
    if found:
        return "skipped" if found[1] == "1" else found[2] or "no-reason"
    ended = re.search(r"^INCREMENTAL-STATS .*endedAt=(check\d)", log, re.M)
    return f"ended-at-{ended[1]}" if ended else "no-FACTS-line"


def failure(log):
    found = re.search(r"^-- .*", log.split("[gc-stats]")[0], re.M | re.S)
    return (found[0] if found else log.split("[gc-stats]")[0].strip()[-400:])[:400]


def first_byte(warm, clean):
    at = next((i for i, (a, b) in enumerate(zip(warm, clean)) if a != b), min(len(warm), len(clean)))
    return f"first difference at byte {at} (warm {len(warm)} bytes, clean {len(clean)}): warm {warm[max(0, at - 24):at + 24]!r}, clean {clean[max(0, at - 24):at + 24]!r}"


def first_line(one, other, name, other_name):
    a, b = one.split("\n"), other.split("\n")
    at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
    line = lambda lines: repr(lines[at]) if at < len(lines) else "(no more lines)"
    return f"line {at + 1}: {name} {line(a)}, {other_name} {line(b)}"


def package_cache(out, version):
    """A package cache for stock Elm with the packages that test/elm/elm.json names and nothing else."""
    there = os.path.join(os.environ.get("ELM_HOME") or os.path.expanduser("~/.elm"), version, "packages")
    home = os.path.join(out, "elm-home")
    packages = os.path.join(home, version, "packages")
    os.makedirs(packages)
    with open(os.path.join(SUITE, "elm.json"), encoding="utf-8") as f:
        dependencies = json.load(f)["dependencies"]
    try:
        shutil.copy(os.path.join(there, "registry.dat"), packages)
        for package, wanted in {**dependencies["direct"], **dependencies["indirect"]}.items():
            shutil.copytree(os.path.join(there, package, wanted), os.path.join(packages, package, wanted))
    except OSError as e:
        sys.exit(f"edited-programs: stock Elm needs its packages in {there}, and this script downloads nothing: {e}")
    return home


def main():
    ap = argparse.ArgumentParser(description="Edits test programs, builds them warm and clean, and runs them.")
    ap.add_argument("--eco", required=True)
    ap.add_argument("--eco-run", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--elm", default=os.path.join(ROOT, "build", "toolchain", "bin", "elm"), help="the stock Elm compiler")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("programs", nargs="*")
    args = ap.parse_args()
    args.eco, args.eco_run, args.out, args.elm = (os.path.abspath(p) for p in (args.eco, args.eco_run, args.out, args.elm))
    chosen = args.programs or [name for names in PROGRAMS.values() for name in names]
    unknown = [name for name in chosen + RESERVES if not os.path.exists(os.path.join(SUITE, "src", name + ".elm"))]
    if unknown:
        sys.exit(f"edited-programs: no such program in {SUITE}/src: {', '.join(unknown)}")
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    args.elm_version = subprocess.run([args.elm, "--version"], stdout=subprocess.PIPE, check=True).stdout.decode().strip()
    args.elm_home = package_cache(args.out, args.elm_version)

    def one(name):
        """(the program, why it cannot be used or None, what is wrong)"""
        program = Program(args, name)
        try:
            program.prepare()
        except Unusable as e:
            return program, str(e), []
        return program, None, program.check()

    wanted = len(chosen) if args.programs else WANTED
    reserves = [] if args.programs else list(RESERVES)
    checked, bad, tally = 0, 0, {}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        # A round takes as many reserves as the round before had programs that cannot be used, so the choice does not depend on which ends first.
        while chosen:
            unusable = 0
            for program, why, wrong in pool.map(one, chosen):
                if why and not args.programs:
                    unusable += 1
                    print(f"REPLACED {program.name}: {why}", flush=True)
                    continue
                checked += 1
                bad += bool(why or wrong)
                for tag, word in program.said.items():
                    tally.setdefault(tag, {}).setdefault(word, 0)
                    tally[tag][word] += 1
                print(f"FAIL {program.name}: {why or '; '.join(wrong)} {program.about()}" if why or wrong else f"OK {program.name} {program.about()}", flush=True)
            chosen, reserves = reserves[:unusable], reserves[unusable:]
    for tag, words in tally.items():
        print(f"warm builds `{tag}`: " + ", ".join(f"{word} {n}" for word, n in sorted(words.items())))
    if checked < wanted:
        print(f"only {checked} of {wanted} programs could be used")
    passed = bad == 0 and checked >= wanted
    print(f"edited-programs: {'PASS' if passed else 'FAIL'}, {checked} programs" + (f", {bad} failed" if bad else ""))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
