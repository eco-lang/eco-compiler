#!/usr/bin/env python3
"""Random programs for the check for polymorphic recursion (MONO_055), judged by a second opinion that knows no rule.

A program is a set of annotated functions that call each other at random types over their own type variables. This script follows
the calls from `main` itself, function by function and type by type, as monomorphization does. If it comes to an end the program
must compile. If it has met more than --limit types, or one of more than 400 nodes, the program must be refused for polymorphic
recursion. The limit is far above what the few variables of a program can reach without growing for ever.

With --rows the type variable of each function stands for the other fields of a record, and calls add fields or hide them.

With --inferred the functions have no annotations. A circle of functions then has one type, which has no end in most programs, and
the compiler must say so or compile: what counts is only that it comes to an end and does not crash.

usage: fuzz-polymorphic-recursion.py --eco ECO [--seed N] [--count N] [--jobs N] [--rows] [--inferred] [--limit N] [--out DIR]

Exit 0 iff no program was judged wrong. It keeps the folder of each one that was.
"""

import argparse
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

ELM_JSON = json.dumps({
    "type": "application", "source-directories": ["src"], "elm-version": "0.19.1",
    "dependencies": {"direct": {"elm/core": "1.0.5", "elm/html": "1.0.1", "elm/json": "1.1.4"},
                     "indirect": {"elm/virtual-dom": "1.0.5"}},
    "test-dependencies": {"direct": {}, "indirect": {}}})
MAIN = "\n\nmain : Html.Html msg\nmain =\n    Html.text (String.fromInt total)\n"

# --- types: ("var", i), ("int",), or (constructor, part, ...) ---------------------------------------------------------------


def random_type(r, n_vars, depth):
    k = r.random()
    if depth == 0 or k < 0.62:
        return ("var", r.randrange(n_vars)) if r.random() < 0.9 else ("int",)
    con = r.choice(["list", "maybe", "pair", "record", "fun"])
    return (con,) + tuple(random_type(r, n_vars, depth - 1) for _ in range(2 if con == "pair" else 1))


def expression(t):
    """An expression of the type, over variables v0, v1, ... of the types of the type variables."""
    parts = [expression(p) for p in t[1:]] if t[0] not in ("var", "int") else []
    return {"var": lambda: f"v{t[1]}", "int": lambda: "n", "list": lambda: f"[ {parts[0]} ]", "maybe": lambda: f"(Just {parts[0]})",
            "pair": lambda: f"( {parts[0]}, {parts[1]} )", "record": lambda: f"{{ v = {parts[0]} }}",
            "fun": lambda: f"(\\_ -> {parts[0]})"}[t[0]]()


def substitute(t, types):
    if t[0] == "var":
        return types[t[1]]
    if t[0] == "fun":
        # The parameter of the lambda has a type that nothing fixes, always the same.
        return ("fun", substitute(t[1], types))
    return (t[0],) + tuple(substitute(p, types) if isinstance(p, tuple) else p for p in t[1:])


def size(t):
    """The nodes of a type, which can share parts: counted up to a bound."""
    n, todo = 0, [t]
    while todo and n <= 500:
        x = todo.pop()
        n += 1
        todo += [p for p in (x[1:] if x[0] != "row" else [f for _, f in x[1]]) if isinstance(p, tuple)]
    return n


def another(r, n_functions, i):
    """A function other than i: Elm lets a function use itself at its own type only."""
    return r.choice([j for j in range(n_functions) if j != i])


def plain_program(r):
    n_functions, n_vars = r.randrange(2, 6), r.randrange(1, 4)
    functions = [[(another(r, n_functions, i), tuple(random_type(r, n_vars, 2) for _ in range(n_vars)))
                  for _ in range(r.choice([0, 1, 1, 1, 2, 2]))] for i in range(n_functions)]
    starts = [(r.randrange(n_functions), tuple(r.choice([("int",), ("list", ("int",))]) for _ in range(n_vars)))
              for _ in range(r.randrange(1, 4))]
    names = "abc"[:n_vars]
    text = ""
    for i, calls in enumerate(functions):
        text += f"\n\nf{i} : Int -> {' -> '.join(names)} -> Int\nf{i} n {' '.join(f'v{v}' for v in range(n_vars))} =\n"
        text += "    if n <= 0 then\n        0\n\n    else\n        " + " + ".join(
            ["1"] + [f"f{j} (n - 1) " + " ".join(expression(t) for t in ts) for j, ts in calls]) + "\n"
    total = " + ".join(f"f{j} 2 " + " ".join("1" if t == ("int",) else "[ 1 ]" for t in ts) for j, ts in starts)
    text += f"\n\ntotal : Int\ntotal =\n    {total}\n"
    return text, starts, lambda i, types: [(j, tuple(substitute(t, types) for t in ts)) for j, ts in functions[i]]


# --- rows: the other fields of a record { r | x : Int }, as ("row", ((name, type), ...)) -------------------------------------


def row_program(r):
    n_functions, fields = r.randrange(2, 5), ["y", "z", "w"]

    def random_field():
        k = r.random()
        if k < 0.45:
            return ("int",)
        if k < 0.75:
            return ("inside", ())
        return ("inside", tuple(sorted(r.sample(fields, r.randrange(1, 3)))))

    # A call gives the next function the record with some fields written out, each an Int or a list of a record that has
    # the other fields too, with some fields of its own that are Ints.
    functions = [[(another(r, n_functions, i), {f: random_field() for f in r.sample(fields, r.choice([0, 1, 1, 2]))})
                  for _ in range(r.choice([1, 1, 2]))] for i in range(n_functions)]
    starts = [(r.randrange(n_functions), tuple(sorted(r.sample(["p", "q"] + fields, r.randrange(0, 3))))) for _ in range(r.randrange(1, 4))]
    text, helpers = "", ""
    for i, calls in enumerate(functions):
        text += f"\n\nf{i} : Int -> Maybe {{ r | x : Int }} -> Int\nf{i} n m =\n    if n <= 0 then\n        0\n\n    else\n        "
        parts = ["1"]
        for k, (j, put) in enumerate(calls):
            written = "".join(
                f", {f} : " + ("Int" if t == ("int",) else "List { r | x : Int" + "".join(f", {g} : Int" for g in t[1]) + " }")
                for f, t in sorted(put.items()))
            helpers += f"\n\nh{i}{k} : Maybe {{ r | x : Int }} -> Maybe {{ r | x : Int{written} }}\nh{i}{k} _ =\n    Nothing\n"
            parts.append(f"f{j} (n - 1) (h{i}{k} m)")
        text += " + ".join(parts) + "\n"
    total = " + ".join(f"f{j} 2 (Just {{ x = 1" + "".join(f", {f} = 1" for f in fs) + " })" for j, fs in starts)
    text += helpers + f"\n\ntotal : Int\ntotal =\n    {total}\n"

    def next_specs(i, types):
        row = dict(types[0][1])
        out = []
        for j, put in functions[i]:
            new = dict(row)
            for f, t in put.items():
                new[f] = t if t == ("int",) else ("list", ("row", tuple(sorted({**row, **{g: ("int",) for g in t[1]}}.items()))))
            out.append((j, (("row", tuple(sorted(new.items()))),)))
        return out

    return text, [(j, (("row", tuple((f, ("int",)) for f in fs)),)) for j, fs in starts], next_specs


def ends(starts, next_specs, limit):
    """Whether following the calls comes to an end, and how many specializations there are."""
    seen, todo = set(starts), list(starts)
    while todo:
        spec = todo.pop(0)
        for new in next_specs(*spec):
            if new not in seen:
                if len(seen) >= limit or any(size(t) > 400 for t in new[1]):
                    return False, len(seen)
                seen.add(new)
                todo.append(new)
    return True, len(seen)


def one(seed, args):
    r = random.Random(f"{args.rows} {seed}")
    text, starts, next_specs = (row_program if args.rows else plain_program)(r)
    finite, count = ends(starts, next_specs, args.limit)
    folder = f"{args.out}/{seed}"
    os.makedirs(folder + "/src")
    if args.inferred:
        text = re.sub(r"\nf\d+ : .*", "", text)
    config = {"incremental": False}
    for name, content in {"elm.json": ELM_JSON, "cfg.json": json.dumps(config),
                          "src/Main.elm": "module Main exposing (main)\n\nimport Html\n" + text + MAIN}.items():
        with open(f"{folder}/{name}", "w", encoding="utf-8") as f:
            f.write(content)
    env = {k: v for k, v in os.environ.items() if k == "ECO_HOME" or not k.startswith("ECO_")}
    try:
        p = subprocess.run([args.eco, "make", "--optimize", "--config", "cfg.json", "--output=o.mlir", "src/Main.elm"], cwd=folder, env=env,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        log = p.stdout.decode("utf8", "replace")
        got = "finite" if p.returncode == 0 else "endless" if "polymorphic recursion cannot be monomorphized" in log else "type error" if re.search("TYPE MISMATCH|INFINITE TYPE", log) else "another error"
    except subprocess.TimeoutExpired:
        got = "timeout"
    want = "finite" if finite else "endless"
    if args.inferred:
        want = got if got in ("finite", "endless", "type error") else "an answer"
    if got == want:
        shutil.rmtree(folder)
    return seed, want, got, count, folder


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=200)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--limit", type=int, default=3000)
    ap.add_argument("--rows", action="store_true")
    ap.add_argument("--inferred", action="store_true")
    ap.add_argument("--out")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = os.path.abspath(args.out) if args.out else tempfile.mkdtemp(prefix="fuzz-polymorphic-recursion-")
    tally, wrong, largest = {}, 0, 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for seed, want, got, count, folder in pool.map(lambda s: one(s, args), range(args.seed, args.seed + args.count)):
            tally[want, got] = tally.get((want, got), 0) + 1
            if want == "finite":
                largest = max(largest, count)
            if want != got:
                wrong += 1
                print(f"WRONG seed {seed}: {want} by following the calls ({count} types), {got} by the compiler: {folder}", flush=True)
    print(", ".join(f"{w} judged {g}: {n}" for (w, g), n in sorted(tally.items())) + f"; most types of a finite program: {largest}; {wrong} wrong")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
