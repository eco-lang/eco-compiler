#!/usr/bin/env python3
"""Every configuration field code generation reads is covered by Config.hash.

The MLIR fragment cache keys every unit on a stamp that includes `Config.hash`
(plans/incremental-front-end-04-mlir-fragment-cache.md, "The reuse check:
slices", step C3). A setting that code generation reads but the hash does not
cover would let a fragment generated under one value be reused under another.

The check: every `ecoConfig.<path>` and `config.<path>` read under
compiler/src/Compiler/GenerateMlir must be covered by a `cfg.<path>` in the
body of `Config.hash`, either the same path or a prefix of it (a whole record
given to a token function, as `cfg.repr` is). The paths in NOT_OUTPUT change
nothing that is emitted and are exempt, each with its reason.

A second check is about a token that `Config.hash` writes only under another
setting, as it writes `cseMin=` only when `cse.enabled` is on. Such a token is
right only if no pass reads the setting while that switch is off: a limit that
is read in two modes and has its token under one of them changes the output of
the other mode without a change of the hash (`cse.maxPerDef` was read by the
hash-only mode too, whose switch is `cse.hashMerge`). So for every setting of
that kind, every place under compiler/src that reads it out of the
configuration must be in a branch of an `if` on the switch, or in a function
that is only used in such branches. A read that is right for another reason is
listed in READ_WITHOUT_THE_SWITCH with that reason.

What the second check does not do. It reads the source as text: it knows the
`if`s around a read and around the uses of the function that the read is in,
and nothing of values, so a switch that reaches a pass under another name, a
`case` on a mode, or a copy of the configuration with a field changed are
outside it. A setting whose token is written under no switch is not looked at,
and neither is one that has no token (the first check covers those under
GenerateMlir only). It is a lint for one kind of mistake, not a proof that the
hash covers the output: that needs builds (two settings, one hash, two
outputs), which no script here makes for every setting.

usage: check-config-hash-coverage.py <repo root>
"""

import os
import re
import sys

# Paths read under GenerateMlir that change no emitted byte.
NOT_OUTPUT = {
    "endEarly": "whether a build with nothing changed writes the kept output (Compiler.Pipeline.KeptOutput), which is the one it would make",
    "incremental": "whether the fragment cache is used at all (Slices.unitCacheMode); a unit from it is the unit code generation makes",
    "names": "passed whole to typeDescsOn and bundleOn, whose fields have tokens",
    "hashedCensus": "counts for --stats only",
    "names.dump": "a report file (names dump)",
    "names.unitsDump": "a report file (unit dump)",
    "names.slicesDump": "a report file (slice dump)",
    "names.unitCache": "the fragment cache itself: a unit from it is the unit code generation makes (check-unit-cache.py)",
    "names.specState": "the solver's state file: a node from it is the node the solver makes (check-state-file.py)",
    "names.bodiesOnDemand": "whether a build decodes the function bodies of every module or of those that an edit concerns; the output is the same (check-small-edits.py --bodies)",
    "names.facts": "what is written beside the state file for a later build; nothing reads it to make output",
    "test": "taken whole by Slices.stamp to leave the two shuffle settings out of Config.hash (the output must not depend on them); any other read needs its field's own entry",
    "test.inject": "faults on purpose; the fragment cache is off with it",
    "test.permutePicks": "a probe whose every value must give the same bytes (the order-shuffle gate checks it)",
    "test.itemTimes": "times the solver's work items; the output is that of a run without it",
    "test.loopCheck": "checks of the solver's loop; the output is that of a run without them (check-loop.sh compares it)",
    "test.loopSample": "how many specs those checks take",
    "test.loopDump": "where those checks write their rows",
}

# Covered paths that are too broad to cover their fields by prefix: `cfg.names`
# is only passed to typeDescsOn and bundleOn.
NOT_A_PREFIX = {"names"}


# Reads of a setting that are not under the switch of its token, and why each is right: "setting": {"File.elm function": reason}.
READ_WITHOUT_THE_SWITCH = {
    "cse.minCost": {
        "Compiler/Pipeline/Steps.elm cse": "the census under cse.report is a report; and the hash-only mode gets the value in its record but does not "
                                           "read it (Compiler.MonoOpt.Cse: only the General mode compares a cost with minCost)",
    },
    "cafMemo.hoist.minNodes": {
        "Compiler/Pipeline/Steps.elm dedupe": "the census under cafMemo.census is a report",
        "Builder/Generate.elm globalOptReportStep": "the census of the report step",
    },
    "cafMemo.hoist.maxHoists": {
        "Compiler/Pipeline/Steps.elm hoistWith": "the text of the crash of a pass that ran, so under the switch; the two reads that set the pass up are in "
                                                 "branches on the switch",
    },
    "cafMemo.scalars": {
        "Compiler/GenerateMlir/Functions.elm cafMemoQualifies": "the right operand of `&&` after cafMemo.enabled, which this check does not follow",
    },
}

TOKEN = re.compile(r"""[A-Za-z_][A-Za-z0-9_']*(?:\.[A-Za-z_][A-Za-z0-9_']*)*|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|&&|\|\||/=|==|<=|>=|[()<>]|\S""")
STRING = re.compile(r'"(?:[^"\\]|\\.)*"')
COMPARE = {"==", "/=", "<", ">", "<=", ">="}


def tokens(text):
    """(line, column, text) of every token of Elm source, comments left out."""
    out, depth = [], 0
    for n, line in enumerate(text.split("\n"), 1):
        code, i = "", 0
        while i < len(line):
            if depth:
                j = line.find("-}", i)
                if j < 0:
                    break
                depth -= 1
                code += " " * (j + 2 - i)
                i = j + 2
                continue
            m = re.compile(r'"|\{-|--').search(line, i)
            if not m:
                code += line[i:]
                break
            code += line[i:m.start()]
            if m.group(0) == '"':
                if line.startswith('"""', m.start()):
                    break  # a multi-line string: nothing of the rest of the line is code
                found = STRING.match(line, m.start())
                end = found.end() if found else len(line)
                code += line[m.start():end]
                i = end
            elif m.group(0) == "--":
                break
            else:
                depth += 1
                code += "  "
                i = m.start() + 2
        out.extend((n, m.start(), m.group(0)) for m in TOKEN.finditer(code))
    return out


def scan(toks):
    """Yields ((line, column, text), frames) for every token that is no keyword of an `if`. `frames` has, for each `if` around the token, the branch
    ("then" or "else") and the tokens of its condition; for a token of a condition, that `if` comes last with the branch "cond".

    elm-format puts `else` in the column of its `if`, or of the `else` that an `else if` follows, and what belongs to a branch further right."""
    frames, last_line, prev = [], 0, None
    for line, col, text in toks:
        if line != last_line:
            while frames and (col < frames[-1]["col"] or (col == frames[-1]["col"] and text != "else")):
                frames.pop()
            last_line = line
        if text == "if":
            frames.append({"col": frames[-1]["col"] if prev == "else" and frames else col, "state": "cond", "cond": []})
        elif text == "then":
            for f in reversed(frames):
                if f["state"] == "cond":
                    f["state"] = "then"
                    break
        elif text == "else":
            while frames and frames[-1]["state"] != "then":
                frames.pop()
            if frames:
                frames[-1]["state"] = "else"
        else:
            open_conditions = [f for f in frames if f["state"] == "cond"]
            if open_conditions:
                open_conditions[-1]["cond"].append(text)
            around = [(f["state"], f["cond"]) for f in frames if f["state"] != "cond"]
            if open_conditions:
                around.append(("cond", open_conditions[-1]["cond"]))
            yield (line, col, text), around
        prev = text


def formula(cond, setting):
    """The condition `cond` (tokens) as a formula over settings: ("or", a, b), ("and", a, b), ("not", a), ("is", path), ("true",) for a test of
    the setting that the token is about (`cfg.x /= default.x`), and ("other",) for what is not understood. `setting` maps a token to the path of
    the setting that it reads, or None."""
    pos = 0

    def peek():
        return cond[pos] if pos < len(cond) else None

    def either():
        nonlocal pos
        left = both()
        while peek() == "||":
            pos += 1
            left = ("or", left, both())
        return left

    def both():
        nonlocal pos
        left = compared()
        while peek() == "&&":
            pos += 1
            left = ("and", left, compared())
        return left

    def compared():
        nonlocal pos
        start = pos
        left = applied()
        if peek() in COMPARE:
            pos += 1
            applied()
            return ("test", [setting(t) for t in cond[start:pos] if setting(t)])
        return left

    def applied():
        nonlocal pos
        if peek() == "not":
            pos += 1
            return ("not", applied())
        parts = []
        while peek() is not None and peek() not in COMPARE and peek() not in ("&&", "||", ")"):
            if peek() == "(":
                pos += 1
                parts.append(either())
                if peek() == ")":
                    pos += 1
            else:
                parts.append(("is", setting(peek())) if setting(peek()) else ("other",))
                pos += 1
        return parts[0] if len(parts) == 1 else ("other",)

    result = either()
    return result if pos == len(cond) else ("other",)


def holds(f, values, about, unknown):
    """Whether the formula holds when the settings have `values`. A test that names the setting `about` counts as true (the token of a setting may
    be left out at its default), and what is not understood counts as `unknown` where it makes the formula true, so with `unknown` False the result
    is true in no more cases than the condition, and with True in no fewer."""
    kind = f[0]
    if kind == "or":
        return holds(f[1], values, about, unknown) or holds(f[2], values, about, unknown)
    if kind == "and":
        return holds(f[1], values, about, unknown) and holds(f[2], values, about, unknown)
    if kind == "not":
        return not holds(f[1], values, about, not unknown)
    if kind == "is":
        return True if f[1] == about else values.get(f[1], unknown)
    if kind == "test":
        return True if about in f[1] else unknown
    return unknown


def switches(f, about, found=None):
    found = set() if found is None else found
    if f[0] in ("or", "and"):
        switches(f[1], about, found)
        switches(f[2], about, found)
    elif f[0] == "not":
        switches(f[1], about, found)
    elif f[0] == "is" and f[1] != about:
        found.add(f[1])
    return found


def around(frames, setting):
    """The frames of `scan` as formulas: [(branch, formula)]."""
    return [(branch, formula(cond, setting)) for branch, cond in frames]


def all_hold(frames, values, about, unknown):
    """Whether a place with these `if`s around it is reached. A token of a condition is reached when the `if` is; if it is the condition of the
    token itself, what else the condition asks counts too."""
    for branch, f in frames:
        if branch == "then" and not holds(f, values, about, unknown):
            return False
        if branch == "else" and holds(f, values, about, not unknown):
            return False
        if branch == "cond" and about is not None and not holds(f, values, about, unknown):
            return False
    return True


def cases(names):
    names = sorted(names)
    for bits in range(1 << len(names)):
        yield {name: bool(bits >> i & 1) for i, name in enumerate(names)}


def record_types(config_src):
    """The records of the configuration: path of the record ("" for the whole) -> (name of its type, its fields)."""
    aliases = {}
    for m in re.finditer(r"^type alias (\w+) =\n((?:    .*\n|\n)+)", config_src, re.M):
        aliases[m.group(1)] = dict(re.findall(r"^    [{,] (\w+) : ([A-Za-z.]+)", m.group(2), re.M))
    found = {}

    def walk(path, name):
        found[path] = (name, aliases[name])
        for field, kind in aliases[name].items():
            if kind in aliases:
                walk(f"{path}.{field}".lstrip("."), kind)

    walk("", "EcoConfig")
    return found


def top_levels(toks):
    """The names of the top-level definitions with the lines that each begins at, in order."""
    starts = []
    for line, col, text in toks:
        if col == 0 and re.fullmatch(r"[a-z]\w*", text) and text not in ("module", "import", "type", "port", "infix", "effect"):
            if not starts or starts[-1][1] != text:
                starts.append((line, text))
    return starts


def under_a_switch(root, src, config_src):
    """The second check of the module's doc. Returns the lines of what is wrong."""
    records = record_types(config_src)
    paths = {f"{rec}.{field}".lstrip(".") for rec, (_, fields) in records.items() for field in fields}

    # --- the tokens of Config.hash: under which settings each setting is named -------------------------------------------------
    body = hash_body(config_src)
    body_toks = tokens(body)
    alias = {}
    for i in range(len(body_toks) - 2):
        (_, _, name), (_, _, eq), (_, _, value) = body_toks[i:i + 3]
        if eq == "=" and value.startswith("cfg.") and value[4:] in records and re.fullmatch(r"[a-z]\w*", name):
            alias[name] = value[4:]

    def in_hash(text):
        head, _, rest = text.partition(".")
        if head == "cfg" and rest in paths:
            return rest
        if head in alias and f"{alias[head]}.{rest}" in paths:
            return f"{alias[head]}.{rest}"
        return None

    named = {}
    for (_, _, text), frames in scan(body_toks):
        path = in_hash(text)
        if path:
            named.setdefault(path, []).append(around(frames, in_hash))
    token_under = {}
    for path, places in named.items():
        if path in records:
            continue  # a whole record, given to a function
        others = set()
        for frames in places:
            for _, f in frames:
                switches(f, path, others)
        if any(not any(all_hold(frames, values, path, False) for frames in places) for values in cases(others)):
            token_under[path] = (places, others)

    # --- the reads of those settings in the passes ----------------------------------------------------------------------------
    files = {}
    for dirpath, _, names in os.walk(src):
        for name in sorted(names):
            path = os.path.join(dirpath, name)
            if name.endswith(".elm") and os.path.relpath(path, src) != os.path.join("Compiler", "Config.elm"):
                with open(path, encoding="utf-8") as f:
                    files[os.path.relpath(path, src)] = f.read()
    scanned = {}

    def look(file):
        """The tokens of `file` with their frames, the function that each is in, and how a token reads a setting."""
        if file not in scanned:
            text = files[file]
            toks = tokens(text)
            local = {}
            for i in range(len(toks) - 2):
                (_, _, name), (_, _, eq), (_, _, value) = toks[i:i + 3]
                if eq == "=" and re.fullmatch(r"[a-z]\w*", name):
                    for rec in records:
                        if rec and (value == rec or value.endswith("." + rec)):
                            local[name] = rec
            words = {t.rsplit(".", 1)[-1] for _, _, t in toks}
            types = {rec for rec, (kind, _) in records.items() if rec and kind in words}

            def setting(text):
                parts = text.split(".")
                if len(parts) < 2 or not parts[-1][:1].islower():
                    return None
                # the whole path, or its end from the record on: ecoConfig.cse.maxPerDef, cafMemo.hoist.minNodes
                for k in range(len(parts), 1, -1):
                    tail = ".".join(parts[-k:])
                    hits = [p for p in paths if p == tail or p.endswith("." + tail)]
                    if len(hits) == 1:
                        return hits[0]
                # a name that this file gives to a record of the configuration
                if parts[0] in local and f"{local[parts[0]]}.{'.'.join(parts[1:])}" in paths:
                    return f"{local[parts[0]]}.{'.'.join(parts[1:])}"
                # a field of a record whose type this file names: cfg.kernelCostInline in a file with Config.InlineConfig
                if len(parts) == 2:
                    hits = [f"{rec}.{parts[1]}" for rec in types if parts[1] in records[rec][1]]
                    if len(hits) == 1:
                        return hits[0]
                return None

            starts = top_levels(toks)

            def function_at(line):
                name = None
                for start, text in starts:
                    if start > line:
                        break
                    name = text
                return name

            module = re.search(r"^(?:port |effect )?module ([\w.]+)", text, re.M)
            scanned[file] = ([(tok, around(frames, setting)) for tok, frames in scan(toks)], function_at, setting, module.group(1) if module else "")
        return scanned[file]

    def names_of(module, file):
        """How `file` writes a use of `name` of `module`: the prefixes, and whether the bare name can be one."""
        text = files[file]
        prefixes, bare = set(), False
        for m in re.finditer(rf"^import {re.escape(module)}(?: as (\w+))?(?: exposing \((.*)\))?$", text, re.M):
            prefixes.add(m.group(1) or module)
            bare = m.group(2) is not None
        return prefixes, bare

    def reached_only_under(file, line, frames, path, places, others, depth):
        """None when the place is only reached while the token of `path` is written, or else where that is not seen."""
        for values in cases(others):
            if all_hold(frames, values, None, True) and not any(all_hold(token, values, path, False) for token in places):
                break
        else:
            return None
        toks, function_at, _, module = look(file)
        function = function_at(line)
        here = f"{file} {function}"
        if depth == 0 or function is None:
            return here
        uses = []
        for other in files:
            if other == file:
                prefixes, bare = set(), True
            else:
                if module not in files[other]:
                    continue
                prefixes, bare = names_of(module, other)
                if not prefixes:
                    continue
            other_toks, other_function_at, _, _ = look(other)
            for (at, col, text), around_it in other_toks:
                if (bare and text == function and (other != file or (col != 0 and other_function_at(at) != function))) or any(text == f"{p}.{function}" for p in prefixes):
                    uses.append((other, at, around_it))
        if not uses:
            return here
        for other, at, around_it in uses:
            if reached_only_under(other, at, around_it, path, places, others, depth - 1) is not None:
                return here
        return None

    wrong, seen = [], set()
    for file in sorted(files):
        if not any(path.rsplit(".", 1)[-1] in files[file] for path in token_under):
            continue
        toks, function_at, setting, _ = look(file)
        for (line, _, text), frames in toks:
            path = setting(text)
            if path not in token_under:
                continue
            places, others = token_under[path]
            where = reached_only_under(file, line, frames, path, places, others, 3)
            if where is None:
                continue
            where = f"{file} {function_at(line)}"
            seen.add((path, where))
            if where not in READ_WITHOUT_THE_SWITCH.get(path, {}):
                wrong.append(f"  {path} is read at {os.path.relpath(os.path.join(src, file), root)}:{line} ({function_at(line)}), and Config.hash writes its token only "
                             f"under {' / '.join(sorted(others))}")
    for path, listed in READ_WITHOUT_THE_SWITCH.items():
        for where in listed:
            if (path, where) not in seen:
                wrong.append(f"  READ_WITHOUT_THE_SWITCH lists {path} in {where}, where no read without the switch is found any more")
    return wrong, token_under


def hash_body(config_src):
    start = config_src.index("\nhash : EcoConfig -> String")
    rest = config_src[start + 1:]
    m = re.search(r"\n[a-z][A-Za-z0-9_]* :", rest[10:])
    return rest[: 10 + m.start()] if m else rest


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else "."
    src = os.path.join(root, "compiler", "src")
    with open(os.path.join(src, "Compiler", "Config.elm"), encoding="utf-8") as f:
        config_src = f.read()
    body = hash_body(config_src)
    covered = {p.lstrip(".") for p in re.findall(r"\bcfg((?:\.[a-zA-Z]+)+)", body)}

    reads = {}
    gen = os.path.join(src, "Compiler", "GenerateMlir")
    for dirpath, _, files in os.walk(gen):
        for name in sorted(files):
            if not name.endswith(".elm"):
                continue
            path = os.path.join(dirpath, name)
            with open(path, encoding="utf-8") as f:
                for lineno, line in enumerate(f, 1):
                    code = line.split("--", 1)[0]
                    for m in re.finditer(r"\b(?:ecoConfig|config)((?:\.[a-zA-Z]+)+)", code):
                        p = m.group(1).lstrip(".")
                        reads.setdefault(p, f"{os.path.relpath(path, root)}:{lineno}")

    def is_covered(p):
        if p in covered or p in NOT_OUTPUT:
            return True
        parts = p.split(".")
        for i in range(1, len(parts)):
            prefix = ".".join(parts[:i])
            if prefix in covered and prefix not in NOT_A_PREFIX:
                return True
        return False

    missing = sorted(p for p in reads if not is_covered(p))
    if missing:
        print("check-config-hash-coverage: configuration read by code generation without a Config.hash token:")
        for p in missing:
            print(f"  {p}  (first read at {reads[p]})")
        print("Add a token to Config.hash, or, if it changes no emitted byte, list it in NOT_OUTPUT with the reason.")
        return 1
    wrong, token_under = under_a_switch(root, src, config_src)
    if wrong:
        print("check-config-hash-coverage: a setting is read where the switch of its token in Config.hash may be off:")
        print("\n".join(wrong))
        print("Write the token under every switch with which the setting is read, or, if the read is right for another reason, list it in "
              "READ_WITHOUT_THE_SWITCH with that reason.")
        return 1
    print(f"check-config-hash-coverage: OK ({len(reads)} paths read under GenerateMlir; {len(token_under)} settings with a token under a switch: "
          f"{', '.join(sorted(token_under))})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
