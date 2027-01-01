#!/usr/bin/env python3
"""Warm builds under each setting of the compiler, one at a time at a value that is not the default.

The programs of test/incremental/small are built with the default settings. A way of building less that is right with
them can be wrong with another: with `inline.etaExpand` off, a warm build that left function bodies in the files of the
modules stopped, and no case had that setting.

The settings are read from the decoders of compiler/src/Compiler/Config.elm, and their defaults from the records there,
so a new setting is part of the sweep without a word here. A Bool gets its other value, and an Int 1 (2 if its default
is 1). One of another kind needs a line in VALUES, and the script ends with an error for one that has none. LEFT_OUT
has the settings that are not swept, each with the reason.

For each setting and each program of PROGRAMS there is a case as in test/incremental/small, which
check-small-edits.py runs in the modes `edit` and `reverse` with `--state-file`: each warm build is compared with a clean
build under the same settings, in its output and in its state file. At the end stands what the builds did under each
setting: whether they left function bodies in the files (`BODIES`) and whether they made only parts (`FACTS`). One under
which no build did either is not shown to be right by this; it shows that the setting turns both off.

What it does not do: two settings together, and a limit under its switch (`cse.minCost` has no effect while
`cse.enabled` is off).

usage: check-settings.py --eco ECO --out DIR [--jobs N] [--facts skip|partial] [--bodies default|on|off] [--programs NAME,...] [--list] [SETTING ...]

--list prints the settings with their values and builds nothing.
"""

import argparse
import importlib.util
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CONFIG = os.path.join(ROOT, "compiler", "src", "Compiler", "Config.elm")
SMALL = os.path.join(ROOT, "test", "incremental", "small")

# One where a definition of a package is asked about, one where several modules are decoded, one where a module is decoded for a name.
PROGRAMS = ["hashed-seed-gone", "hole1", "inner-lambda-new"]

LEFT_OUT = {
    "incremental": "the script of the small programs sets it for each build",
    "names.facts": "what the sweep runs under (--facts)",
    "names.factsMost": "the script of the small programs sets it",
    "names.bodiesOnDemand": "--bodies sets it",
    "test.inject": "it plants a fault, which the build is to be wrong with",
}

# Settings under which a warm build may make everything though the facts are not turned off: the reason that it gives, and why that is right.
MAKES_EVERYTHING = {
    "inline.preMono": ("no-state-file", "the inliner copies bodies between definitions, so Steps.preMono gives no facts of the expansion (`etaFacts`), and without them no part is made or stored"),
}

# Settings that turn the state file off at the value swept (`SpecState.modeFor`). A build that leaves one all the same is wrong.
NO_STATE_FILE = {"mono.engine", "mono.lss.maxSpecsPerGlobal", "mono.lss.report", "names.stable", "names.monoKeys", "names.dump",
                 "test.staleCheck", "test.pruneDead", "test.freshVars", "test.permutePicks", "test.itemTimes", "test.loopCheck", "test.loopSample", "test.loopDump"}
NO_STATE_FILE_AT = {("names.specState", "off")}
# Of these, the ones that turn the fragment cache off too (`Slices.unitCacheMode`).
NO_CACHES = {"names.stable", "names.dump"}

VALUES = {
    "constThunks": [0, 1],
    "stringTemplates": [True, False],
    "inline.whitelist": [["X"]],
    "inline.blacklist": [["X"]],
    "inline.etaOnly": [["X"]],
    "borrow.reify": ["rc"],
    "mono.engine": ["subst"],
    "native.parallelOpt": ["none"],
    # A limit that the programs do not come to.
    "mono.limits.specTypeNodes": [200000],
    "mono.limits.specBreadth": [25000],
    "names.monoKeysDump": ["dump.txt"],
    "names.dump": ["dump.txt"],
    "names.unitsDump": ["dump.txt"],
    "names.slicesDump": ["dump.txt"],
    "names.cacheMaxKB": [1],
    "names.cacheGraceMinutes": [1],
    "names.unitCache": ["off", "verify"],
    "names.specState": ["off", "verify"],
    "test.loopDump": ["dump.txt"],
    "repr.census": ["dump.txt"],
}


def stop(why):
    sys.exit(f"settings: {why}")


def record(source, name):
    """The record that the top-level value `name` is, as nested dicts. A value that is no record is its text."""
    m = re.search(rf"^{name} =\n(.*?)(?=^\S)", source, re.M | re.S)
    if not m:
        stop(f"Config.elm has no record {name}")
    toks = re.findall(r'"[^"]*"|[{}\[\],=]|[^\s{}\[\],="]+', m.group(1))

    def value(i):
        if toks[i] == "{":
            out, i = {}, i + 1
            while toks[i] != "}":
                key = toks[i]
                if toks[i + 1] != "=":
                    stop(f"{name} is not written as a plain record at {key}")
                out[key], i = value(i + 2)
                i += toks[i] == ","
            return out, i + 1
        words, depth = [], 0
        while i < len(toks) and (depth or toks[i] not in (",", "}")):
            depth += {"[": 1, "{": 1, "]": -1, "}": -1}.get(toks[i], 0)
            words.append(toks[i])
            i += 1
        text = " ".join(words)
        return (record(source, text) if re.fullmatch(r"default[A-Z]\w*", text) else text), i

    return value(0)[0]


def decoder(source, name):
    m = re.search(rf"^{name} [a-z]+ =\n(.*?)(?=^\S|\Z)", source, re.M | re.S)
    if not m:
        stop(f"Config.elm has no decoder {name}")
    return m.group(1)


def settings(source):
    """Every key that the decoders read: [(path in the JSON, kind, default)]. The default is text, or None when the decoder does not name it."""
    found = []
    defaults = record(source, "default")

    def default_of(path):
        at = defaults
        for part in path:
            at = at.get(part) if isinstance(at, dict) else None
        return at if isinstance(at, str) else None

    def go(name, json_path, path):
        # Either a key, or the decoder of a record whose keys stand in the object of this one.
        form = re.compile(r'D\.optionalField\s+"(\w+)"\s+(\((\w+Decoder) base\.(\w+)\)|\([^()]*(?:\([^()]*\)[^()]*)*\)|[\w.]+)\s+(Nothing|base(?:\.\w+)+)|D\.apply\s+\((\w+Decoder) base\.(\w+)\)')
        text = decoder(source, name)
        for m in form.finditer(text):
            key, kind, sub, sub_field, other, flat, flat_field = m.groups()
            if flat:
                go(flat, json_path, path + [flat_field])
            elif sub:
                go(sub, json_path + [key], path + [sub_field])
            else:
                default = default_of(path + other.split(".")[1:]) if other != "Nothing" else None
                found.append((".".join(json_path + [key]), kind, default))
        keys = len(re.findall(r"\boptionalField\b", text))
        read = sum(1 for m in form.finditer(text) if m.group(1))
        if keys != read:
            stop(f"{name} has {keys} keys, and this script reads {read} of them")

    go("decoderWith", [], [])
    return found


def values_of(path, kind, default):
    if path in VALUES:
        return VALUES[path]
    if kind == "D.bool" and default in ("True", "False"):
        return [default == "False"]
    if kind == "D.int" and default is not None and re.fullmatch(r"-?\d+", default):
        return [2 if int(default) == 1 else 1]
    return stop(f"no value is known for the setting {path} ({kind}, default {default}): give it a line in VALUES, or one in LEFT_OUT with the reason")


def nested(path, value):
    for part in reversed(path.split(".")):
        value = {part: value}
    return value


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco")
    ap.add_argument("--out")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--facts", default="skip")
    ap.add_argument("--bodies", default="default")
    ap.add_argument("--programs", default=",".join(PROGRAMS))
    ap.add_argument("--list", action="store_true")
    ap.add_argument("settings", nargs="*")
    args = ap.parse_args()
    with open(CONFIG, encoding="utf-8") as f:
        every = settings(f.read())
    paths = [path for path, _, _ in every]
    for path in [*VALUES, *LEFT_OUT, *NO_STATE_FILE, *NO_CACHES, *(path for path, _ in NO_STATE_FILE_AT), *MAKES_EVERYTHING, *args.settings]:
        if path not in paths:
            stop(f"there is no setting {path}")
    swept = [(path, value) for path, kind, default in every if path not in LEFT_OUT and (not args.settings or path in args.settings) for value in values_of(path, kind, default)]
    if args.list:
        for path, value in swept:
            print(f"{path} = {json.dumps(value)}")
        for path, why in LEFT_OUT.items():
            print(f"left out: {path}: {why}")
        print(f"settings: {len(paths)}, swept {len({p for p, _ in swept})} at {len(swept)} values, left out {len(LEFT_OUT)}")
        return 0
    if not (args.eco and args.out):
        ap.error("--eco and --out are needed")

    spec = importlib.util.spec_from_file_location("check_small_edits", os.path.join(HERE, "check-small-edits.py"))
    small = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(small)
    common = small.common
    with open(os.path.join(SMALL, "cases.json"), encoding="utf-8") as f:
        written = json.load(f)
    out = os.path.abspath(args.out)
    corpus = os.path.join(out, "corpus")
    os.makedirs(corpus)
    cases, setting_of = {}, {}
    for path, value in swept:
        for program in args.programs.split(","):
            name = f"{path}-{re.sub(r'[^A-Za-z0-9]+', '', json.dumps(value))}-{program}"
            # What the case says of the edit holds for the default settings only.
            cases[name] = {"why": f"`{program}` with {path} = {json.dumps(value)}", "edit": written[program]["edit"], "config": nested(path, value)}
            if "main" in written[program]:
                cases[name]["main"] = written[program]["main"]
            if path in MAKES_EVERYTHING:
                cases[name]["givesUp"] = [MAKES_EVERYTHING[path][0]]
            if path in NO_STATE_FILE or (path, json.dumps(value)) in [(p, json.dumps(v)) for p, v in NO_STATE_FILE_AT]:
                cases[name]["noStateFile"] = True
            if path in NO_CACHES:
                cases[name]["noCaches"] = True
            setting_of[name] = f"{path} = {json.dumps(value)}"
            os.symlink(os.path.join(SMALL, program), os.path.join(corpus, name))
    with open(os.path.join(corpus, "cases.json"), "w", encoding="utf-8") as f:
        json.dump(cases, f, indent=1)

    did = {}
    remove = common.Site.remove

    def note_and_remove(site):
        """Takes what the warm builds say of themselves before the folder of a case that passed goes."""
        setting = setting_of.get(os.path.basename(os.path.dirname(site.warm_dir)))
        # The folder that fills the caches of the packages is no case.
        for log in sorted(os.listdir(site.warm_dir)) if setting else []:
            if log.endswith(".log") and not log.endswith("-0.log"):
                with open(os.path.join(site.warm_dir, log), encoding="utf-8") as f:
                    text = f.read()
                all_read = re.search(r"BODIES all reason=(.*)", text)
                off = re.search(r"^FACTS (?:partial|written)=0 reason=(\S+)", text, re.M)
                for what in (f"every body read ({all_read.group(1)})" if all_read else "bodies left" if re.search(r"BODIES modules=", text) else "no BODIES line",
                             f"whole program ({off.group(1)})" if off else "parts"):
                    did.setdefault(setting, {}).setdefault(what, 0)
                    did[setting][what] += 1
        remove(site)

    common.Site.remove = note_and_remove
    # Many of the settings turn that off, and the script of the small programs does not know which.
    common.ASK_FOR_LEFT_BODIES = False
    sys.argv = ["check-small-edits.py", "--eco", args.eco, "--jobs", str(args.jobs), "--out", os.path.join(out, "cases"), "--corpus", corpus, "--facts", args.facts, "--facts-most", "0", "--bodies", args.bodies, "--modes", "edit,reverse", "--state-file"]
    rc = small.main()
    for path, value in swept:
        key = f"{path} = {json.dumps(value)}"
        print(f"  {key}: " + (", ".join(f"{what} {n}" for what, n in sorted(did[key].items())) if key in did else "no case passed"))
    print(f"settings: {'FAIL' if rc else 'PASS'}, {len({p for p, _ in swept})} settings at {len(swept)} values, {len(cases)} cases; left out: {', '.join(LEFT_OUT)}")
    return rc


if __name__ == "__main__":
    sys.exit(main())
