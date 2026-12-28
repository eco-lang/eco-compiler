#!/usr/bin/env python3
"""One symbol, one code: the same function must be compiled alike in every program that has it.

A symbol names a definition, its types and the functions its function values can be. So two programs that both have the symbol
should have the same function under it. Where they do not, something else in the program reached it (relation R42 of
design_docs/incremental-builds/15-curing-spooky-relations.md): most often a call through a function value that names the lambda it
reaches in one program and not, or by another copy, in the other. This check compiles the programs of PROGRAMS, which share much
library code, and compares the functions with one symbol by the symbols they name, in order: what they call directly, what they
make closures of, and which lambda a closure call reaches.

What it finds and does not fail for:
  - calls of the functions of KNOWN, each with the relation it belongs to;
  - differences in nothing but numbers, such as the program-wide type numbers. They are counted;
  - WHOLE_PROGRAM, which are made from the whole program by design.

usage: check-same-symbol.py --eco ECO --out DIR [--jobs N]

Exit 0 iff no other function differs. Local only (CMake target `same-symbol`), less than a minute.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

# Test programs by directory. Each group has users of the same library functions that differ in what else they do with them.
PROGRAMS = {
    "eco-system": [
        "FileDirectoryTest",
        "FileLinksTest",
        "FileRemoveTest",
        "HashedSetTest",
        "SeqSetTest",
        "HttpServerHostTest",
        "HttpServerLimitsTest",
        "HttpServerHttp2CloseTest",
        "HttpServerHttp2Test",
        "HttpServerWebSocketTest",
        "WebSocketCloseOrderTest",
        "WebSocketDeflateBombTest",
        "WebSocketHandshakeClientTest",
        "WebSocketHttp2ClientTest",
        "WebSocketHttp2StreamedTest",
        "WebSocketStreamedTest",
    ],
    "eco-divergence": ["MarkdownBackslashHardBreakTest", "MarkdownEntityTest"],
    "elm-json": ["DecodeAtTest", "DecodeKeyValuePairsTest", "JsonDecoderSelfRecursiveTest", "RoundTripListTest", "RoundTripNestedTest"],
    "elm-parser": ["ParserAdvancedInContextTest", "ParserChompIfTest", "ParserLoopTest", "ParserOneOfTest", "ParserSequenceTest"],
}

# Functions that a closure call may name in one program and not in another, with the reason.
KNOWN = {
    "WebSocket_Internal_toWebSocket": "a rest of R37: its versions differ only in a type parameter that no value has, so a call "
    "that finds two of them in the program names neither",
}

WHOLE_PROGRAM = {"main", "__eco_register_ports"}


def compile_program(args, directory, name):
    """Compiles one test program to MLIR text; returns (its functions by symbol or None, the end of the log)."""
    cwd = os.path.join(args.out, directory)
    out = os.path.join(args.out, f"{directory}-{name}.mlir")
    cmd = [args.eco, "make", f"src/{name}.elm", "--optimize", "--debug", "--text-mlir", f"--output={out}"]
    for package, d in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")):
        cmd += ["--local-package", f"eco/{package}={ROOT}/{d}"]
    r = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    if r.returncode != 0 or not os.path.exists(out):
        return None, r.stdout.decode("utf-8", "replace").strip()[-600:]
    with open(out, encoding="utf-8") as f:
        return functions(f.read()), ""


def functions(text):
    """The functions of a module in MLIR text that have a body: symbol -> text."""
    found = {}
    for part in re.split(r'\n(?=  "func\.func"\()', text)[1:]:
        name = re.search(r'\bsym_name = "([^"]+)"', part)
        if name and "\n      " in part:
            found[name.group(1)] = part.split("\n  }) {")[0]
    return found


def named(text):
    """The symbols a function names, each with the operation, in order. A closure call that names none is in the list too."""
    rows = []
    for line in text.split("\n"):
        op = re.search(r'"(eco\.\w+(?:\.\w+)*)"', line)
        symbols = [s for s in re.findall(r'@"?([\w$.]+)', line) if not s.startswith("__eco_type_")]
        if op and (symbols or op.group(1) == "eco.papExtend"):
            rows.append((op.group(1), *symbols))
    return tuple(rows)


def without_known(rows):
    """The rows of `named`, with a closure call that names a function of KNOWN as one that names nothing."""
    return tuple(r[:1] if r[0] == "eco.papExtend" and any(s.partition("_$_")[0] in KNOWN for s in r[1:]) else r for r in rows)


def differs(one, other):
    """The first operation that names other symbols, for the message."""
    a, b = named(one), named(other)
    for x, y in zip(a, b):
        if x != y:
            return f"{' '.join(x)}  /  {' '.join(y)}"
    return f"{len(a)} against {len(b)} operations"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = os.path.abspath(args.out)
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    for d in PROGRAMS:
        shutil.copytree(os.path.join(ROOT, "test", d), os.path.join(args.out, d), ignore=shutil.ignore_patterns("eco-stuff", "elm-stuff"))
    # The first program of each directory fills the caches that the others of it read.
    first = [(d, names[0]) for d, names in PROGRAMS.items()]
    rest = [(d, n) for d, names in PROGRAMS.items() for n in names[1:]]
    texts = defaultdict(dict)  # symbol -> text -> the first program with it
    failures = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for some in (first, rest):
            for (d, n), (found, log) in zip(some, pool.map(lambda p: compile_program(args, *p), some)):
                if found is None:
                    failures += 1
                    print(f"FAIL {d}/{n} does not compile: {log}")
                    continue
                for symbol, text in found.items():
                    texts[symbol].setdefault(text, n)
    known, numbers = [], 0
    for symbol, versions in sorted(texts.items()):
        if symbol in WHOLE_PROGRAM or len(versions) == 1:
            continue
        by_calls = {}
        for text, program in versions.items():
            by_calls.setdefault(named(text), (text, program))
        if len(by_calls) == 1:
            numbers += 1
            continue
        if len({without_known(rows) for rows in by_calls}) == 1:
            known.append(symbol)
            continue
        (one, p1), (other, p2) = list(by_calls.values())[:2]
        failures += 1
        print(f"FAIL {symbol} is not the same in {p1} and {p2}: {differs(one, other)}")
    print(f"same-symbol: {'PASS' if failures == 0 else f'FAIL ({failures})'}, {len(texts)} symbols of {len(first) + len(rest)} programs; "
          f"known: {len(known)}; other numbers only: {numbers}")
    if known:
        print(f"  known: {', '.join(known)}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
