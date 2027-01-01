#!/usr/bin/env python3
"""Checks that the compiler refuses a program for polymorphic recursion exactly when its specializations have no end (MONO_055),
in whatever order the parts of the program stand.

The programs are those of polymorphic_recursion_programs.py, each with its correct verdict and the reason for it. Each is
written in several orders: of the definitions, of the operands that hold the calls, of the alternatives marked {{a | b}}, and of
the imports. For each program and all its orders there must be one verdict, the correct one. All refusals of one program must
have one message, and what a program that compiles prints must be right.

With --warm each order is also built on the caches (`incremental`) that the order before it left, and that build must end as the
clean one does, and must not give up the state file (`FELL-BACK`). So the caches have specializations that were met in another order.

usage: check-polymorphic-recursion.py --eco ECO [--orders N] [--warm] [--dev] [--jobs N] [--only TEXT] [--no-run] [--out DIR]

DIR is a new folder for the programs (default: one under the temp dir). Exit 0 iff all is right.
"""

import argparse
import json
import os
import random
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
from polymorphic_recursion_programs import PROGRAMS
from small_edits_common import fell_back

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ELM_JSON = json.dumps({
    "type": "application", "source-directories": ["src"], "elm-version": "0.19.1",
    "dependencies": {"direct": {"elm/core": "1.0.5", "elm/html": "1.0.1", "elm/json": "1.1.4"},
                     "indirect": {"elm/virtual-dom": "1.0.5"}},
    "test-dependencies": {"direct": {}, "indirect": {}}})
CHOICE = re.compile(r"\{\{(.*?)\}\}", re.S)


def render(program, order):
    """The files of the program. Order 0 is that in which it is written."""
    r = random.Random(f"{program.name} {order}")

    def mix(items):
        items = list(items)
        if order:
            r.shuffle(items)
        return items

    def module(name, decls, imports, exposing):
        text = f"module {name} exposing {exposing}\n\n" + "".join(f"import {i}\n" for i in mix(imports))
        for d in mix(decls):
            text += "\n\n" + CHOICE.sub(lambda m: " + ".join(mix(x.strip() for x in m.group(1).split(" | "))), d) + "\n"
        return text

    calls = mix(program.calls)
    form = r.randrange(4) if order and calls else 0
    if form == 0:
        total = " + ".join(calls)
    elif form == 1:
        total = "List.sum [ " + ", ".join(calls) + " ]"
    elif form == 2:
        total = "(\\_ -> " + " + ".join(calls) + ") ()"
    else:
        total = "List.foldl (\\u v -> u + v) (" + calls[0] + ") [ " + ", ".join(calls[1:]) + " ]"
    main = [f"total : Int\ntotal =\n    {total}",
            "main : Html.Html msg\nmain =\n    let\n        _ =\n            Debug.log \"total\" total\n    in\n    Html.text \"done\""]
    files = {"Main.elm": module("Main", program.decls + main, ["Html", *sorted(program.modules)], "(main)")}
    for name, decls in program.modules.items():
        files[name + ".elm"] = module(name, decls, [], "(..)")
    return files


def build(folder, files, args, warm):
    """(verdict, message): the program in `folder` becomes `files` and is built."""
    os.makedirs(folder + "/src", exist_ok=True)
    for name, text in {"elm.json": ELM_JSON, "cfg.json": json.dumps({"incremental": warm}),
                       **{"src/" + n: t for n, t in files.items()}}.items():
        path = f"{folder}/{name}"
        if not os.path.exists(path) or open(path, encoding="utf-8").read() != text:
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
    mode = [] if args.dev else ["--optimize", "--debug"]
    env = {k: v for k, v in os.environ.items() if k == "ECO_HOME" or not k.startswith("ECO_")}
    try:
        p = subprocess.run([args.eco, "make", *mode, "--stats", "--config", "cfg.json", "--output=o.mlir", "src/Main.elm"], cwd=folder, env=env,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        return "timeout", ""
    log = p.stdout.decode("utf8", "replace")
    if fell_back(log):
        return "a build without the stored state file", fell_back(log)
    if p.returncode == 0:
        return "finite", ""
    m = re.search(r"^-- [A-Z].*", log, re.M | re.S)
    # After the message come the statistics of the run and, in a build with debug information, a backtrace.
    message = re.split(r"\n\s*(?:\[[a-z-]+\]|Backtrace )", m.group(0) if m else log[-800:])[0].strip()
    if "polymorphic recursion cannot be monomorphized" in message:
        return "endless", message
    return ("type error" if "TYPE MISMATCH" in message or "INFINITE TYPE" in message else "another error"), message


def output(folder, args):
    p = subprocess.run([args.eco_run, "-O0", "--no-cache", "o.mlir"], cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=args.timeout)
    m = re.search(r"^total: (.*)$", p.stdout.decode("utf8", "replace"), re.M)
    return m.group(1) if m else "no output"


def check(program, args):
    """What is wrong with the program, one line each."""
    wrong, messages = [], set()
    for order in range(args.orders):
        files, folder = render(program, order), f"{args.out}/{program.name}/{order}"
        verdict, message = build(folder, files, args, False)
        if verdict != program.verdict:
            wrong.append(f"order {order}: {verdict}, in {folder}")
        if verdict == "endless":
            messages.add(message)
        if verdict == "finite" and program.result is not None and order < 2 and not args.no_run:
            got = output(folder, args)
            if got != str(program.result):
                wrong.append(f"order {order}: prints {got} and not {program.result}, in {folder}")
        if args.warm:
            again = build(f"{args.out}/{program.name}/warm", files, args, True)
            if again != (verdict, message):
                wrong.append(f"order {order}: the build on the caches of the order before gives {again[0]} or another message")
    if len(messages) > 1:
        wrong.append(f"{len(messages)} messages: " + " / ".join(sorted(m.split("monomorphized: ")[1].split("\n")[0] for m in messages)))
    return wrong


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--eco-run", default=ROOT + "/build/runtime/src/codegen/eco-run")
    ap.add_argument("--orders", type=int, default=10)
    ap.add_argument("--warm", action="store_true")
    ap.add_argument("--dev", action="store_true")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only", default="")
    ap.add_argument("--no-run", action="store_true", help="do not run the programs that compile")
    ap.add_argument("--timeout", type=int, default=120)
    ap.add_argument("--out")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = os.path.abspath(args.out) if args.out else tempfile.mkdtemp(prefix="polymorphic-recursion-")
    programs = [p for p in PROGRAMS if args.only in p.name]
    failed = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for p, wrong in zip(programs, pool.map(lambda p: check(p, args), programs)):
            if wrong:
                failed += 1
                print(f"WRONG  {p.name}: must be {p.verdict}: {p.why}")
                for line in wrong:
                    print("       " + line)
            else:
                print(f"ok     {p.name} ({p.verdict})", flush=True)
    print(f"{len(programs)} programs in {args.orders} orders, {failed} wrong; {args.out}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
