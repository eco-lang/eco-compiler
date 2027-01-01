#!/usr/bin/env python3
"""An Int above 2^53 must keep its value when its module comes from the caches of an earlier build.

An Int of 64 bits does not fit in a Float, so a cache that writes one as a Float changes it, and the program built over the cache
is not the one a clean build gives. A program of two modules is built twice in one folder with the caches of `incremental` kept. Before
the second build A.elm is changed in a comment, so that B.elm, which has the numbers, is read from its cache file. That is done
for JavaScript output, which reads the untyped graphs (`.eco`), and for MLIR, which reads the typed ones (`.ecot`). The second
output must be the first, and the JavaScript must have the digits of the source.

usage: check-warm-int-literal.py --eco ECO [--out DIR]     DIR must not exist; a native eco is needed, since the numbers are beyond
what the compiler built as JavaScript can hold
"""

import argparse
import os
import subprocess
import sys
import tempfile

from small_edits_common import fell_back

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
NUMBERS = ["9007199254740993", "-9007199254740993", "9223372036854775807"]
ELM_JSON = """{
    "type": "application",
    "source-directories": [ "src" ],
    "elm-version": "0.19.1",
    "dependencies": { "direct": { "elm/core": "1.0.5" }, "indirect": { "elm/json": "1.1.4" } },
    "test-dependencies": { "direct": {}, "indirect": {} }
}
"""
A = """module A exposing (main)

import B
import Platform


main : Program () String ()
main =
    Platform.worker
        { init = \\_ -> ( String.join " " (List.map String.fromInt B.numbers), Cmd.none )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
"""
B = "module B exposing (numbers)\n\n\nnumbers : List Int\nnumbers =\n    [ " + ", ".join(NUMBERS) + " ]\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True, help="a native eco")
    ap.add_argument("--out", help="the work dir, a new folder")
    args = ap.parse_args()
    if args.out:
        os.makedirs(args.out)
    out = os.path.abspath(args.out or tempfile.mkdtemp(prefix="warm-int-literal-"))
    env = {**os.environ, "ECO_INCREMENTAL": "1"}
    packages = [a for name, folder in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")) for a in ("--local-package", f"eco/{name}={os.path.join(ROOT, folder)}")]
    failed = False
    for kind, wanted in (("js", NUMBERS), ("mlir", [])):
        folder = os.path.join(out, kind)
        os.makedirs(os.path.join(folder, "src"))
        with open(os.path.join(folder, "elm.json"), "w", encoding="utf-8") as f:
            f.write(ELM_JSON)
        with open(os.path.join(folder, "src", "B.elm"), "w", encoding="utf-8") as f:
            f.write(B)
        outputs = []
        for build, text in enumerate((A, A + "\n\n-- a comment\n")):
            with open(os.path.join(folder, "src", "A.elm"), "w", encoding="utf-8") as f:
                f.write(text)
            made = f"o{build}.{kind}"
            run = subprocess.run([os.path.abspath(args.eco), "make", "src/A.elm", "--optimize", "--stats", f"--output={made}", *packages], cwd=folder, env=env, capture_output=True, text=True, timeout=300)
            if run.returncode != 0:
                sys.exit(f"warm-int-literal: {kind}, build {build + 1} failed\n{run.stdout}{run.stderr}")
            if fell_back(run.stdout + run.stderr):
                sys.exit(f"warm-int-literal: {kind}, build {build + 1} did not use the stored state file to the end: {fell_back(run.stdout + run.stderr)}")
            with open(os.path.join(folder, made), "rb") as f:
                outputs.append(f.read())
        wrong = [f"build {i + 1} lacks {n}" for i, o in enumerate(outputs) for n in wanted if n.encode() not in o]
        if outputs[0] != outputs[1]:
            wrong.append("the build over the caches has another output than the clean one")
        print(f"{'FAIL' if wrong else 'OK'} {kind}" + "".join(f"\n  {w}" for w in wrong))
        failed = failed or bool(wrong)
    print(f"warm-int-literal: {'FAIL' if failed else 'PASS'} ({out})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
