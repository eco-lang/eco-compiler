#!/usr/bin/env python3
"""Writes a scale project for eco-test (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 3).

    gen.py DIR --indexed N     one IndexedSuite "scale" of N tests, each `Expect.equal (modBy 7 i) (modBy 7 i)`
    gen.py DIR --plain N       one plain `describe "plain"` of N tests, the tree built at run time by List.map

The source does not grow with N. DIR gets elm.json (elm/core, elm/json; elm-explorations/test 2.2.1 as a test
dependency), src/Scale.elm and tests/ScaleTests.elm. An existing DIR is overwritten file by file.
"""

import argparse
import json
import os
import sys

ELM_JSON = {
    "type": "application",
    "source-directories": ["src"],
    "elm-version": "0.19.1",
    "dependencies": {"direct": {"elm/core": "1.0.5", "elm/json": "1.1.3"}, "indirect": {}},
    "test-dependencies": {
        "direct": {"elm-explorations/test": "2.2.1"},
        "indirect": {
            "elm/bytes": "1.0.8",
            "elm/html": "1.0.0",
            "elm/random": "1.0.0",
            "elm/time": "1.0.0",
            "elm/virtual-dom": "1.0.3",
        },
    },
}

SCALE_SRC = """module Scale exposing (size)

{-| The number of tests of this generated scale project (eco-test/tests/scale/gen.py).
-}


size : Int
size =
    {{N}}
"""

INDEXED = """module ScaleTests exposing (suite)

import Expect
import Scale
import Test
import Test.Indexed exposing (IndexedSuite)


suite : IndexedSuite
suite =
    Test.Indexed.indexed "scale" Scale.size (\\i -> Test.test "t" (\\_ -> Expect.equal (modBy 7 i) (modBy 7 i)))
"""

PLAIN = """module ScaleTests exposing (suite)

import Expect
import Scale
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "plain" (List.map (\\i -> test (String.fromInt i) (\\_ -> Expect.equal (modBy 7 i) (modBy 7 i))) (List.range 0 (Scale.size - 1)))
"""


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dir")
    kind = ap.add_mutually_exclusive_group(required=True)
    kind.add_argument("--indexed", type=int, metavar="N")
    kind.add_argument("--plain", type=int, metavar="N")
    args = ap.parse_args()
    n = args.indexed if args.indexed is not None else args.plain
    if n < 0:
        print("gen.py: N must not be negative", file=sys.stderr)
        return 1
    write(os.path.join(args.dir, "elm.json"), json.dumps(ELM_JSON, indent=4) + "\n")
    write(os.path.join(args.dir, "src", "Scale.elm"), SCALE_SRC.replace("{{N}}", str(n)))
    write(os.path.join(args.dir, "tests", "ScaleTests.elm"), INDEXED if args.indexed is not None else PLAIN)
    return 0


if __name__ == "__main__":
    sys.exit(main())
