#!/usr/bin/env python3
"""The gate of incremental builds of small programs (plans/per-module-work-skipping.md, stage 1).

Each case of test/incremental/small, and of test/relations, is a program and an edit. The program is built with the caches
that `incremental` keeps, edited, and built again on those caches. That build must write the bytes of a clean build of the
same source: one in a folder of its own, with no eco-stuff. The modes, which --modes chooses from:

  edit      the edit, on the caches of the program before it. It must change the output, unless the case says otherwise
  reverse   the edited program is built first and the edit taken back, on the caches of the edited program
  chain     the edit, back, and the edit again, each on the caches that the step before left; then the edits under `then`
  comments  comments and blank lines, then the edit on top, then more of them, then the edit taken back, then the comments

A warm build that took nothing from the caches fails too, since it would show nothing.

cases.json has for each case, besides `edit` (a list of file, old text, new text):

  why        what the case is about
  then       more edits, each made on top of the one before; the mode chain makes them
  expect     what the build after the edit does once builds skip work: skip, check1 or check2 (it ends early), or full
  sameOutput the edit does not change the output; so it is too for a case that expects check1 or check2
  fails      the edited program does not compile. Each build of it must fail as a clean build does, with the same message, and
             so must another build after it. The builds that follow must be right again
  debug      build with --debug
  config     settings of the compiler
  knownFail  what goes wrong today. The case does not fail the gate, until it passes in all modes: then the mark must go
  knownFailWith  the same for one value of --facts only: a dict from the value to what goes wrong with it
  parts      the largest number of parts that the prediction may name for the edit and for the edit taken back
  main       the file of the main module under src, when it is not A.elm
  kernelPackage  the package that the program's modules are to belong to (`--kernel-package`), so that they may have kernel functions and effect managers
  givesUp    reasons for which the partial run (--facts partial, --facts skip) may give up on this case, beside too-many. Any other fails the case
  joinsMore  parts that may join in the partial run and not in the prediction from the finished facts. Any other that does fails the case
  rounds     how many rounds the run on parts takes (--facts partial, --facts skip) in each build. With more or fewer the case fails
  noStateFile  the settings of the case turn the state file off (`SpecState.modeFor`): with --state-file, a build that leaves one is wrong
  noCaches   the settings of the case turn off the state file and the fragment cache: a build that takes something from them is wrong
  decodesForNames  each build after an edit has to decode a function body for the names of members (`decodedForNames` of the line STATE)
  smoke      the case is one of the smoke set (--smoke): about 40 cases that between them show every rule, every kind of join and every reason for
             making everything that a case of the corpus reaches. A case that a longer run finds wrong and the smoke set did not joins it

A line `INCREMENTAL-STATS key=value ...` in the log of a build is read as its counters. With --require expect, a case with
`expect` must show in them what it expects, and a build of the mode comments that changes only positions must end at check 1.
The cases of test/relations are all expected to skip.

With --state-file the solver's state file must have the content of a clean build's too. With --facts on, so must the facts for the next build
(names.facts, Compiler/Facts); with --facts predict each warm build also says which parts of the program
the edit changes, and fails when another part changed, and with --facts verify it makes its tables from the facts again too and compares the output.
With --facts partial each warm build first makes the parts that the edit concerns from their own nodes and the facts of the build before, and fails when these
are not the parts that it then makes from the whole program. --facts-most 0 takes away the limit on how much of the program such a run looks at, so that it
comes to its end on a small program too.
With --facts skip each warm build makes only those parts, takes the rest of its output from the fragment cache and leaves the facts of the other parts as
they are. Its output, its facts and what it wrote to the fragment cache must be those of a clean build, and it must say that it left work out: a build that
made everything fails the case, unless the reason is `too-many` or the case names it under `givesUp`.
`parts` in a case is the largest number of parts that may be predicted for its edit, there and back.

Which cases. Without a word, all of test/incremental/small and test/relations. --corpus DIR takes the cases of another folder of the same form in
their place (a larger program that is kept elsewhere, say). CASE names some. --smoke takes the smoke set; --groups takes the cases whose names start with one of the given
words (`--groups form-,r4-`); --slice K/N takes one of N slices of the cases that are not in the smoke set, the same ones for the same K and N whatever
else is in the corpus, so that runs with K = 0, 1, ... cover the corpus between them. The three add up: a case that any of them takes is run once.

Stored references. A clean build of every state of every case is half of the work of a run, and what it leaves is the same as long as the compiler
makes the same output. --write-references FILE makes the run as ever and writes to FILE, for each state of a case that passed, what its clean build
left, in hashes: of the output (or the message of the failure), the facts, the state file where --state-file compares it, and the fragments in the
caches. The state is named by a hash of its sources and of the settings of the case. --references FILE takes these for the clean builds: a warm
build is compared with the reference of its state, and only when there is none, or the two differ, is the clean build made and compared as ever,
which says what differs. A build that agrees with today's clean build and not with the reference fails too: the file is of a compiler that makes
other output. It is made by one named binary, and made again when a change is meant to change the output or the facts; it belongs with that
binary, not in the repository.

What a reference cannot say. The key of a unit and the hash of a slice have the hash of the compiler's executable in them, so the facts of two
compilers differ in those fields whatever the program, and so do the names of the entries of the caches that are found by them. A reference has
the facts without those fields (facts_files.canonical) and, of the caches, the fragments, which are found by the hash of their bytes. With
--references the fields are compared inside the run instead: every build of a state of a case must leave the facts, byte for byte, that the other
builds of that state left, and the caches of the first build of a folder, which is a clean build, must all be in the caches of a build on caches of
the same state. With the modes edit and reverse both states of a case have such a first build. The later edits of a chain and the states with
comments have none, so for those a key or a slice that is wrong the same way in every build is not seen: a run without --references sees it.

usage: check-small-edits.py --eco ECO [--out DIR] [--jobs N] [--modes MODE,...] [--no-with-relations] [--state-file] [--facts off|on|predict|verify|partial|skip] [--facts-most N]
                            [--require none|expect] [--keep] [--corpus DIR] [--smoke] [--groups WORD,...] [--slice K/N] [--references FILE]
                            [--write-references FILE] [CASE ...]

A case of test/relations is named relations/NAME. DIR must be under a build tree or the temp dir. The folder of a case that
fails is kept there. Exit 0 iff no case failed. Local only (CMake target `incremental-small`).
"""

import argparse
import hashlib
import json
import os
import sys
import time
from concurrent.futures import ThreadPoolExecutor

import small_edits_common as common

SMALL = os.path.join(common.ROOT, "test", "incremental", "small")
RELATIONS = os.path.join(common.ROOT, "test", "relations")
MODES = ("edit", "reverse", "chain", "comments")
# The names, in a file of references, of the states that each case that passed made a clean build of.
MADE_BY_CASE = {}


def load_cases(with_relations, corpus=None):
    """name -> (folder, case), of the corpus of the repository, or of the folder `corpus` alone."""
    cases = {}
    for root, prefix in ((corpus, ""),) if corpus else ((SMALL, ""), (RELATIONS, "relations/")):
        if prefix and not with_relations:
            continue
        with open(os.path.join(root, "cases.json"), encoding="utf-8") as f:
            for name, case in json.load(f).items():
                if prefix:
                    case = {**case, "expect": "skip"}
                if case.get("expect", "skip") not in common.LEVELS:
                    sys.exit(f"small-edits: {name} expects {case['expect']}, which is none of {', '.join(common.LEVELS)}")
                cases[prefix + name] = os.path.join(root, name), case
    return cases


def chosen_cases(args, every):
    """The names of the cases to run, in the order of the corpus."""
    picked = set(args.cases)
    if args.smoke:
        picked |= {name for name, (_, case) in every.items() if case.get("smoke")}
    if args.groups:
        words = [w for w in args.groups.split(",") if w]
        picked |= {name for name in every if any(name.startswith(w) for w in words)}
    if args.slice:
        try:
            k, n = (int(x) for x in args.slice.split("/"))
            assert n > 0
        except (ValueError, AssertionError):
            sys.exit("small-edits: --slice takes K/N, as in 3/8")
        # The slice of a case hangs on its name alone, so a new case moves no other.
        picked |= {name for name, (_, case) in every.items()
                   if not case.get("smoke") and int(hashlib.md5(name.encode()).hexdigest(), 16) % n == k % n}
    if not (args.cases or args.smoke or args.groups or args.slice):
        return list(every)
    return [name for name in every if name in picked]


def failing_steps(mode, base, edited):
    """The builds of a mode after its first one, for a program that does not compile once it is edited: (step, sources, whether it
    fails)."""
    if mode == "reverse":
        return [("the same again", edited, True), ("back", base, False)]
    if mode == "comments":
        return [
            ("comments", common.with_comments(base, 1), False),
            ("edit", common.with_comments(edited, 1), True),
            ("more comments", common.with_comments(edited, 3), True),
            ("comments removed", base, False),
        ]
    steps = [("edit", edited, True), ("the same again", edited, True)]
    return steps if mode == "edit" else steps + [("back", base, False), ("edit again", edited, True)]


def steps_of(mode, base, edited, later, level):
    """The builds of a mode after its first one: (step, sources, expected level)."""
    if mode == "edit":
        return [("edit", edited, level)]
    if mode == "reverse":
        return [("back", base, level)]
    if mode == "chain":
        return [("edit", edited, level), ("back", base, level), ("edit again", edited, level)] + [(f"then {i}", files, None) for i, files in enumerate(later, 1)]
    positions = level and "check1"
    return [
        ("comments", common.with_comments(base, 1), positions),
        ("edit", common.with_comments(edited, 1), level),
        ("more comments", common.with_comments(edited, 3), positions),
        ("back", common.with_comments(base, 3), level),
        ("comments removed", base, positions),
    ]


def check(args, name, folder, case):
    """Returns mode -> what is wrong, and the counters of the warm builds."""
    base = common.read_sources(folder)
    try:
        edited = common.apply_edit(base, case["edit"])
        later = []
        for edit in case.get("then", []):
            later.append(common.apply_edit(later[-1] if later else edited, edit))
    except ValueError as e:
        return {mode: [str(e)] for mode in args.modes}, []
    with open(os.path.join(folder, "elm.json"), encoding="utf-8") as f:
        elm_json = f.read()
    site = common.Site(args.eco, os.path.join(args.out, name), elm_json, case.get("config"), case.get("debug", False), args.state_payload, args.require, case.get("main", "A.elm"))
    site.kernel_package = case.get("kernelPackage")
    site.no_state_file = case.get("noStateFile", False)
    site.no_caches = case.get("noCaches", False)
    level, fails = case.get("expect"), case.get("fails", False)
    results, kept = {}, False
    # The mode reverse starts from other caches than the others, so it comes last.
    for mode in sorted(args.modes, key=lambda m: m == "reverse"):
        first = edited if mode == "reverse" else base
        if mode == "reverse" or not kept:
            wrong = site.start(f"{mode}-0", first, fails=fails and mode == "reverse")
            if mode != "reverse" and not wrong:
                site.keep()
                kept = True
        else:
            site.write(site.warm_dir, base)
            site.restore()
            wrong = []
        wrong = [f"first build: {w}" for w in wrong]
        if fails:
            steps = [(step, files, None, failing) for step, files, failing in failing_steps(mode, base, edited)]
        else:
            steps = [(step, files, expect, False) for step, files, expect in steps_of(mode, base, edited, later, level)]
        for i, (step, files, expect, failing) in enumerate([] if wrong else steps, 1):
            # After a failed first build there may be nothing to take.
            found = site.step(f"{mode}-{i}", files, expect, cold=fails and mode == "reverse", fails=failing, parts=case.get("parts") if mode in ("edit", "reverse") else None, gives_up=case.get("givesUp", ()), joins_more=case.get("joinsMore", ()), rounds=case.get("rounds"),
                              decodes_for_names=case.get("decodesForNames", False) and mode != "comments")
            wrong += [f"step {i} ({step}): {w}" for w in found]
            if found:
                break
        # The cases say what an edit does to an optimized build. In dev mode an edit may change less, so it is not checked there.
        if mode == "edit" and not wrong and not fails and common.BUILD_MODE == "optimized":
            same = case.get("sameOutput", False) or level in ("check1", "check2")
            if same != (site.output_hash(base) == site.output_hash(edited)):
                wrong.append("the edit changes the output, and the case says that it does not" if same else "the edit does not change the output, so it shows nothing")
        results[mode] = wrong
    if not any(results.values()):
        # Only a case that passed says what a clean build leaves.
        MADE_BY_CASE[name] = [site.reference_key(json.loads(key)) for key in site.cleans]
        if not args.keep:
            site.remove()
    return results, site.counters


def warm_packages(args, cases):
    """Builds one program for each elm.json, one after the other, so that the packages are compiled before the jobs share them."""
    seen = set()
    for i, (folder, case) in enumerate(cases):
        with open(os.path.join(folder, "elm.json"), encoding="utf-8") as f:
            elm_json = f.read()
        if elm_json not in seen:
            seen.add(elm_json)
            site = common.Site(args.eco, os.path.join(args.out, f"packages{i}"), elm_json, debug=case.get("debug", False))
            site.write(site.warm_dir, common.read_sources(folder))
            site.run(site.warm_dir, "out", caches=False)
            site.remove()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True, help="a native eco")
    ap.add_argument("--out", default=os.path.join(common.ROOT, "build", "test", "incremental-small"))
    ap.add_argument("--jobs", type=int, default=common.default_jobs())
    ap.add_argument("--modes", default=",".join(MODES), help="some of %(default)s")
    ap.add_argument("--with-relations", action=argparse.BooleanOptionalAction, default=True, help="also the cases of test/relations")
    ap.add_argument("--state-file", action="store_true", help="also compare the solver's state file")
    ap.add_argument("--facts", choices=["off", "on", "predict", "verify", "partial", "skip"], help="build with this value of names.facts, and also compare the facts for the next build (not with off, which has none)")
    ap.add_argument("--facts-most", type=int, help="the value of names.factsMost; 0 takes away the limit on how much of the program a prediction or a partial run looks at")
    ap.add_argument("--loop-check", type=int, help="the value of test.loopCheck: 8192, 16384 or 24576 leave a third of the types out of the graph of the monomorphizer, so that the later steps have to ask for them")
    ap.add_argument("--require", choices=["none", "expect"], default="none", help="expect: the counters must show what a case expects")
    ap.add_argument("--keep", action="store_true", help="keep the folders of the cases that pass")
    ap.add_argument("--corpus", metavar="DIR", help="the cases of DIR, a folder with a cases.json and a folder for each case, in place of those of the repository")
    ap.add_argument("--smoke", action="store_true", help="the cases of the smoke set")
    ap.add_argument("--groups", help="the cases whose names start with one of these words, separated by commas")
    ap.add_argument("--slice", metavar="K/N", help="slice K of N of the cases that are not in the smoke set")
    ap.add_argument("--references", metavar="FILE", help="take what the clean builds left from FILE, and make only those that it does not have")
    ap.add_argument("--write-references", metavar="FILE", help="write what the clean builds of the cases that pass left to FILE")
    ap.add_argument("cases", nargs="*")
    ap.add_argument("--build", choices=["optimized", "dev"], default="optimized", help="the build mode of every build")
    ap.add_argument("--stub-check", action="store_true", help="build with test.stubCheck: a stub, the definitions file of the build before and the bodies have to say the same")
    ap.add_argument("--bodies", choices=["default", "on", "off"], default="default", help="the value of names.bodiesOnDemand: whether a warm build leaves function bodies undecoded; by default it goes by --facts. A build that is to have them all and does not fails, and so does a run in which none left any though it may")
    args = ap.parse_args()
    common.BUILD_MODE = args.build
    common.FACTS = args.facts
    common.FACTS_MOST = args.facts_most
    common.LOOP_CHECK = args.loop_check
    common.STUB_CHECK = args.stub_check
    common.BODIES = {"default": None, "on": True, "off": False}[args.bodies]
    args.eco = os.path.abspath(args.eco)
    args.modes = args.modes.split(",")
    if not set(args.modes) <= set(MODES):
        sys.exit(f"small-edits: --modes takes some of {', '.join(MODES)}")
    every = load_cases(args.with_relations, args.corpus and os.path.abspath(args.corpus))
    unknown = [n for n in args.cases if n not in every]
    if unknown:
        sys.exit(f"small-edits: no such case: {', '.join(unknown)}")
    chosen = chosen_cases(args, every)
    if not chosen:
        sys.exit("small-edits: no case is chosen")
    args.state_payload = common.load_state_payload() if args.state_file else None
    if args.references:
        with open(args.references, encoding="utf-8") as f:
            stored = json.load(f)
        if stored.get("form") != common.REFERENCE_FORM:
            sys.exit(f"small-edits: {args.references} is not written in the form of references that this script reads; make it again (--write-references)")
        common.REFERENCES = stored["states"]
        print(f"references: {len(common.REFERENCES)} states from {args.references}, made by {stored.get('made by')}", flush=True)
    binary = None
    if args.write_references:
        with open(args.eco, "rb") as f:
            binary = {"binary": args.eco, "md5": hashlib.md5(f.read()).hexdigest()}
        if os.path.exists(args.write_references):
            with open(args.write_references, encoding="utf-8") as f:
                there = json.load(f)
            if there.get("made by") != binary or there.get("form") != common.REFERENCE_FORM:
                sys.exit(f"small-edits: {args.write_references} has the references of another binary, or in another form; move it away, or name another file")
        common.REFERENCES_MADE = {}
    args.out = common.prepare_out(args.out)
    began = time.time()
    warm_packages(args, [every[n] for n in chosen])
    totals = {mode: {"passed": 0, "failed": 0, "known": 0} for mode in args.modes}
    failed, counters = [], []
    with ThreadPoolExecutor(args.jobs) as pool:
        for name, (results, made) in zip(chosen, pool.map(lambda n: check(args, n, *every[n]), chosen)):
            known = every[name][1].get("knownFail") or (every[name][1].get("knownFailWith") or {}).get(args.facts or "")
            counters += made
            for mode, wrong in results.items():
                totals[mode]["known" if wrong and known else "failed" if wrong else "passed"] += 1
                for w in wrong:
                    print(f"{'KNOWN' if known else 'FAIL'} {name}, {mode}, {w}", flush=True)
            bad = any(results.values())
            if known and not bad and set(args.modes) == set(MODES):
                print(f"FAIL {name}: it passes, so its knownFail must go: {known}", flush=True)
                failed.append(name)
            elif bad and not known:
                failed.append(name)
            elif not bad:
                print(f"OK {name}", flush=True)
    print(common.counters_summary(counters))
    if common.REFERENCES is not None:
        use = common.REFERENCE_USE
        print(f"references: {use['taken']} builds compared with a stored reference and no clean build, {use['missing']} with a clean build for want of one, "
              f"{use['differed']} differed from theirs and were compared with a clean build; of those with a reference, {use['paired']} were compared "
              f"with another build of their state in the run, {use['with a first build']} of them with a first build of a folder or as one")
    if args.write_references:
        states = {}
        if os.path.exists(args.write_references):
            with open(args.write_references, encoding="utf-8") as f:
                states = json.load(f)["states"]
        new = {key: common.REFERENCES_MADE[key] for name in chosen if name not in failed for key in MADE_BY_CASE.get(name, []) if key in common.REFERENCES_MADE}
        states.update(new)
        with open(args.write_references + ".tmp", "w", encoding="utf-8") as f:
            json.dump({"form": common.REFERENCE_FORM, "made by": binary, "states": states}, f, indent=1, sort_keys=True)
        os.replace(args.write_references + ".tmp", args.write_references)
        print(f"references: {len(new)} states of {sum(name not in failed for name in chosen)} cases written to {args.write_references}, which has {len(states)} now")
    for mode in args.modes:
        t = totals[mode]
        print(f"{mode}: {t['passed']} passed, {t['failed']} failed, {t['known']} known failures")
    if args.stub_check:
        counts = common.STUB_COUNTS
        print("stub check: compared what was stored in " + str(counts.get("builds", 0)) + " builds: " + ", ".join(f"{k}={n}" for k, n in counts.items() if k != "builds"))
        if args.state_file and not counts.get("builds"):
            failed = failed + ["(nothing stored was compared)"]
    bodies = common.BODIES_COUNTS
    print(f"function bodies: left in the files in {bodies['left']} builds, all decoded in {bodies['settings']} by the settings and in {bodies['other']} for another reason")
    if common.ASK_FOR_LEFT_BODIES and bodies["wanted"] and not bodies["left"]:
        failed = failed + ["(no build left a function body in its file)"]
    print(f"small-edits: {'FAIL' if failed else 'PASS'}, {len(chosen)} cases, {len(failed)} failed, {time.time() - began:.0f} s" + (f": {', '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
