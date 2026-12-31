#!/usr/bin/env python3
"""Random small programs and random chains of edits, each step built on the caches of the step before and compared with a
clean build (plans/per-module-work-skipping.md, stage 1). `check-small-edits.py` does the same for programs with a purpose.

A program has 3 to 7 modules and 6 to 16 functions of nine kinds: numbers, results and parameters that are pairs, functions
as parameters, constants, a custom type, lists, and two generic ones. A function calls only earlier ones. An edit writes the
body of one function anew. In a chain, some steps go back to an earlier state instead. The seed is the program: one seed with
the same options is always the same program and the same edits.

  --steps K    a chain of K edits (default 1)
  --imports    a module imports only what it uses, so an edit may change its imports
  --pointfree  also definitions without parameters: aliases of functions and kernels, << and >>, partial applications
  --multi      an edit changes up to four functions, and which functions the main module calls

Without --from and --to: 200 programs with one edit, 50 for each choice of --imports and --pointfree, and 20 chains of 6 edits
with every option. A failure prints the command that repeats it, and its folder is kept.

usage: fuzz-small-edits.py --eco ECO [--out DIR] [--jobs N] [--from N --to M] [--steps K] [--imports] [--pointfree] [--multi]
                           [--state-file] [--facts off|on|predict|verify|partial|skip] [--facts-most N]

With --facts the facts for the next build (names.facts) are compared too, as check-small-edits.py does. With --facts skip a step
that made everything fails unless it says `too-many`; without --facts the builds have the default of the setting, and what each said is counted.

Exit 0 iff no step failed. Local only (CMake target `incremental-fuzz`).
"""

import argparse
import os
import random
import sys
import time
from collections import namedtuple
from concurrent.futures import ThreadPoolExecutor

import small_edits_common as common

ELM_JSON = """{
    "type": "application",
    "source-directories": [ "src" ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": { "elm/core": "1.0.5", "elm/json": "1.1.4" },
        "indirect": {}
    },
    "test-dependencies": { "direct": {}, "indirect": {} }
}
"""

MAIN = """port module A exposing (main)

{imports}
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ {calls}
    ]


main : Program Int Int ()
main =
    Platform.worker
        {{ init = \\n -> ( n, out (String.join "," (results n)) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }}
"""

T0 = """module T0 exposing (Box(..))


type Box
    = Box Int (List Int)
"""

# The kinds of functions: the type, and how the main module calls one of that kind.
KINDS = {
    "int": ("Int -> Int", "String.fromInt ({f} n)"),
    "pair": ("Int -> Int -> ( Int, Int )", "String.fromInt (Tuple.first ({f} n 3))"),
    "takesPair": ("( Int, Int ) -> Int -> Int", "String.fromInt ({f} ( n, 4 ) n)"),
    "takesFunction": ("(Int -> Int) -> Int -> Int", "String.fromInt ({f} (\\x -> x * n) n)"),
    "constant": ("Int", "String.fromInt {f}"),
    "box": ("Int -> Int -> T0.Box", "(\\(T0.Box a _) -> String.fromInt a) ({f} n 2)"),
    "list": ("List Int -> List Int", "String.fromInt (List.length ({f} [ n ]))"),
    "generic": ("a -> List a -> List a", 'String.concat ({f} "a" [ "b" ])'),
    "comparable": ("List comparable -> Int", "String.fromInt ({f} [ n ])"),
}
# How often each kind is chosen.
WEIGHTS = {"int": 3, "pair": 2, "takesPair": 2, "takesFunction": 2, "constant": 1, "box": 1, "list": 1, "generic": 1, "comparable": 1}

Function = namedtuple("Function", "name kind module")
Options = namedtuple("Options", "steps imports pointfree multi")


class Generator:
    """The program of one seed. `states` gives its sources at the start and after each edit."""

    def __init__(self, seed, options):
        self.rng = random.Random(seed)
        self.options = options
        self.modules = self.rng.randint(3, 7)
        kinds = self.rng.choices(list(WEIGHTS), list(WEIGHTS.values()), k=self.rng.randint(6, 16))
        functions = [Function(f"f{i}", kind, self.rng.randrange(self.modules)) for i, kind in enumerate(kinds)]
        # By module, so that a function that calls only earlier ones never needs an import cycle.
        self.functions = sorted(functions, key=lambda f: f.module)

    # Expressions. `at` is the index of the function whose body is made, `names` the Ints in scope.

    def callee(self, at, kind):
        """The name of an earlier function of this kind, as the module of function `at` writes it, or None."""
        earlier = [f for f in self.functions[:at] if f.kind == kind]
        if not earlier:
            return None
        chosen = self.rng.choice(earlier)
        return chosen.name if chosen.module == self.functions[at].module else f"M{chosen.module}.{chosen.name}"

    def int(self, at, names, depth):
        """An Int expression that can stand as an argument."""
        text = self.bare_int(at, names, depth)
        return text if " " not in text else f"({text})"

    def bare_int(self, at, names, depth):
        rng = self.rng

        def sub(*more):
            return self.int(at, names + list(more), depth - 1)

        if depth <= 0 or rng.random() < 0.1:
            return rng.choice(names + [str(rng.randint(1, 9))])
        for _ in range(20):
            kind = rng.choice(["plus", "repeat", "map", "int", "int", "pair", "pair", "takesPair", "takesPair", "takesFunction", "takesFunction",
                               "constant", "box", "list", "generic", "comparable"])
            if kind == "plus":
                return f"{sub()} {rng.choice('+-*')} {sub()}"
            if kind == "repeat":
                return f'String.length (String.repeat (modBy 5 {sub()}) "{rng.choice("abc")}")'
            if kind == "map":
                w = f"w{depth}"
                return f"List.sum (List.map (\\{w} -> {sub(w)}) (List.range 0 (modBy 4 {sub()})))"
            f = self.callee(at, kind)
            if f is None:
                continue
            if kind == "int":
                return f"{f} {sub()}"
            if kind == "pair":
                return f"(\\( a{depth}, b{depth} ) -> a{depth} * 2 - b{depth}) ({f} {sub()} {sub()})"
            if kind == "takesPair":
                return f"{f} ( {sub()}, {sub()} ) {sub()}"
            if kind == "takesFunction":
                named, z = self.callee(at, "int"), f"z{depth}"
                function = named if named and rng.random() < 0.4 else f"(\\{z} -> {sub(z)})"
                return f"{f} {function} {sub()}"
            if kind == "constant":
                return f
            if kind == "box":
                return f"(\\(T0.Box p{depth} q{depth}) -> p{depth} + List.length q{depth}) ({f} {sub()} {sub()})"
            if kind == "list":
                return f"List.sum ({f} [ {sub()}, {sub()} ])"
            if kind == "generic":
                return rng.choice([f'List.length ({f} "q" [ "r", String.fromInt {sub()} ])', f"List.sum ({f} {sub()} [ 3, 4 ])", f"List.length ({f} ( 1, {sub()} ) [])"])
            return rng.choice([f"{f} [ {sub()}, 2 ]", f'{f} [ "k", String.fromInt {sub()} ]', f"{f} [ 'c' ]"])
        return "1"

    # Definitions, without the annotation.

    def definition(self, at):
        if self.options.pointfree and self.rng.random() < 0.55:
            choices = self.pointfree(at)
            if choices:
                return f"{self.functions[at].name} =\n    {self.rng.choice(choices)}"
        return getattr(self, "define_" + self.functions[at].kind)(at, self.functions[at].name, self.rng.random() < 0.65)

    def define_constant(self, at, name, _):
        rng = self.rng
        return f"{name} =\n    " + (str(rng.randint(1, 5000)) if rng.random() < 0.5 else self.callee(at, "constant") or self.bare_int(at, [], 2))

    def define_int(self, at, name, recursive):
        rng, body = self.rng, self.bare_int(at, ["n"], 2)
        if not recursive:
            return f"{name} n =\n    {body}"
        return f"{name} n =\n    if n <= {rng.randint(0, 3)} then\n        {body}\n\n    else\n        {name} (n - {rng.randint(1, 3)}) + {self.int(at, ['n'], 2)}"

    def define_pair(self, at, name, recursive):
        rng, names = self.rng, ["n", "m"]

        def leaf():
            f, chance = self.callee(at, "pair"), rng.random()
            if f and chance < 0.45:
                return f"{f} {self.int(at, names, 2)} {self.int(at, names, 1)}"
            if chance < 0.6:
                return "List.foldl (\\_ acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))"
            return f"( {self.bare_int(at, names, 2)}, {self.bare_int(at, names, 1)} )"

        last = f"{name} (n - 1) {self.int(at, names, 1)}" if recursive else leaf()
        return f"{name} n m =\n    if n <= {rng.randint(0, 3)} then\n        {leaf()}\n\n    else if modBy 3 m == 1 then\n        {leaf()}\n\n    else\n        {last}"

    def define_takesPair(self, at, name, recursive):
        rng, f = self.rng, self.callee(at, "takesPair")
        whole = rng.choice(["Tuple.first p", "Tuple.second p", "List.length [ p, p ]", f"{f} p (n + 1)" if f else "Tuple.first p"])
        apart = self.int(at, ["n", "a", "b"], 2)
        return (f"{name} p n =\n    if n <= {rng.randint(0, 3)} then\n        {whole}\n\n    else\n        case p of\n            ( a, b ) ->\n                "
                + (f"{name} p (n - 1) + {apart}" if recursive else apart))

    def define_takesFunction(self, at, name, recursive):
        rng = self.rng
        if not recursive:
            return f"{name} f n =\n    f {self.int(at, ['n'], 2)} + {self.int(at, ['n'], 2)}"
        return f"{name} f n =\n    if n <= {rng.randint(0, 2)} then\n        f n\n\n    else\n        {name} f (n - 1) {rng.choice('+-')} f {self.int(at, ['n'], 2)}"

    def define_box(self, at, name, _):
        names, f = ["n", "m"], self.callee(at, "box")
        big = f"{f} m {self.int(at, names, 1)}" if f and self.rng.random() < 0.5 else f"T0.Box {self.int(at, names, 2)} [ m ]"
        return (f"{name} n m =\n    if n > 100 then\n        {name} (n - 7) m\n\n    else if m > 5 then\n        {big}\n\n    else\n        "
                f"T0.Box {self.int(at, names, 1)} [ n, {self.bare_int(at, names, 1)} ]")

    def define_list(self, at, name, _):
        return f"{name} xs =\n    List.map (\\x -> {self.bare_int(at, ['x'], 2)}) (List.reverse xs)"

    def define_generic(self, _, name, __):
        return f"{name} a xs =\n    " + self.rng.choice([
            "a :: xs", "List.reverse (a :: xs)", "List.concatMap (\\x -> [ x, a ]) xs",
            f"case xs of\n        [] ->\n            [ a ]\n\n        y :: ys ->\n            y :: {name} a ys"])

    def define_comparable(self, _, name, __):
        fold = "Dict.foldl (\\_ v acc -> acc * {0} + v) {1} (Dict.fromList (List.indexedMap (\\i x -> ( x, i )) xs))"
        return f"{name} xs =\n    " + self.rng.choice([
            fold.format(3, 0), fold.format(5, 1), "Dict.size (Dict.fromList (List.map (\\x -> ( x, 1 )) xs))", "List.length (List.sort xs)"])

    def pointfree(self, at):
        """Right sides for function `at` that name no parameter, or that return a function."""
        f = {kind: self.callee(at, kind) for kind in KINDS}
        int_, pair, takes_pair, takes_function, list_, generic = (f[k] for k in ("int", "pair", "takesPair", "takesFunction", "list", "generic"))

        def of(name):
            return self.bare_int(at, [name], 1)

        choices = {
            "int": ["abs", "negate", "max 3", f"(\\x -> {of('x')}) << (\\y -> {of('y')})", f"\\q -> {of('q')}",
                    f"List.sum << List.map (\\x -> {of('x')}) << List.range 0", "String.length << String.fromInt"],
            "pair": ["Tuple.pair", "\\x -> Tuple.pair (x + 1)", "\\x y -> ( y, x )"],
            "takesPair": ["\\q -> max (Tuple.first q)"],
            "takesFunction": ["identity", "(<<) negate", "\\g -> g << g", "\\g x -> List.foldl (\\y acc -> g (y + acc)) x [ x, 2 ]"],
            "constant": [],
            "box": ["\\x -> T0.Box x << List.singleton", "\\x y -> T0.Box y [ x ]"],
            "list": ["List.reverse", "List.map negate", "List.filter (\\x -> x > 1) << List.map (\\x -> x * 2)", "List.sort >> List.reverse", "(::) 7"],
            "generic": ["(::)", "\\x -> List.reverse << (::) x"],
            "comparable": ["List.length", "List.sort >> List.length", "List.length << List.reverse"],
        }
        if int_:
            choices["int"] += [int_, f"{int_} << (\\x -> x + 1)", f"negate >> {int_}", f"{int_} >> {int_}", f"let\n        go x =\n            {int_} (x + 1)\n    in\n    go"]
            choices["pair"] += [f"Tuple.pair << {int_}"]
            choices["takesFunction"] += [f"(>>) {int_}", f"(<<) {int_}"]
            choices["list"] += [f"List.map {int_}", f"List.map ({int_} << negate)"]
        if pair:
            choices["int"] += [f"Tuple.first << {pair} 2", f"{pair} 3 >> Tuple.second"]
            choices["pair"] += [pair, f"\\x -> {pair} (x + 1)"]
            choices["takesPair"] += [f"\\q -> {pair} (Tuple.first q) >> Tuple.first"]
        if takes_pair:
            choices["int"] += [f"{takes_pair} ( 1, 2 )"]
            choices["takesPair"] += [takes_pair, f"{takes_pair} << Tuple.mapFirst negate"]
        if takes_function:
            choices["int"] += [f"{takes_function} negate", f"{takes_function} {int_ or 'abs'}", f"{takes_function} (\\z -> z + 1) >> abs"]
            choices["takesFunction"] += [takes_function, f"{takes_function} << (\\g -> g >> abs)"]
        if list_:
            choices["list"] += [list_, f"{list_} >> {list_}"]
        if generic:
            choices["generic"] += [generic, f"\\x -> {generic} x >> List.reverse"]
        return choices[self.functions[at].kind]

    # Programs.

    def sources(self, bodies, called):
        files = {"T0.elm": T0}
        for m in range(self.modules):
            own = [f"{f.name} : {KINDS[f.kind][0]}\n{body}\n" for f, body in zip(self.functions, bodies) if f.module == m]
            text = "\n\n".join(own)
            imports = ["Dict"] + [f"M{j}" for j in range(m)] + ["T0"]
            if self.options.imports:
                imports = [i for i in imports if i + "." in text]
            head = f"module M{m} exposing (..)\n\n" + "".join(f"import {i}\n" for i in imports)
            files[f"M{m}.elm"] = head + "\n\nunused : Int\nunused =\n    0\n" + ("\n\n" + text if own else "")
        calls = "\n    , ".join(KINDS[f.kind][1].replace("{f}", f"M{f.module}.{f.name}") for f in called)
        files["A.elm"] = MAIN.format(imports="\n".join(f"import M{m}" for m in range(self.modules)), calls=calls)
        return files

    def states(self):
        rng, count = self.rng, len(self.functions)
        bodies = [self.definition(i) for i in range(count)]
        # The last functions are always called, since they reach the others.
        called = [f for i, f in enumerate(self.functions) if i >= count - 3 or rng.random() < 0.5]
        states, history = [self.sources(bodies, called)], [bodies]
        for _ in range(self.options.steps):
            if len(history) > 1 and rng.random() < 0.3:
                bodies = rng.choice(history)
            else:
                bodies = list(bodies)
                for i in rng.sample(range(count), min(count, rng.choice([1, 1, 2, 4]) if self.options.multi else 1)):
                    for _ in range(9):
                        body = self.definition(i)
                        if body != bodies[i]:
                            break
                    bodies[i] = body
            history.append(bodies)
            now = ([f for f in called if rng.random() < 0.7] or called) if self.options.multi else called
            states.append(self.sources(bodies, now))
        return states


def flags(options):
    return "".join([f" --steps {options.steps}" if options.steps != 1 else ""] + [f" --{name}" for name in ("imports", "pointfree", "multi") if getattr(options, name)])


def check(args, seed, options):
    """Returns what is wrong with the program of a seed, and the counters of the warm builds, one for each edit compared."""
    states = Generator(seed, options).states()
    folder = os.path.join(args.out, f"{seed}{flags(options).replace(' --', '-').replace(' ', '')}")
    site = common.Site(args.eco, folder, ELM_JSON, state_payload=args.state_payload)
    wrong = [f"first build: {w}" for w in site.start("0", states[0])]
    for i, files in enumerate(states[1:], 1):
        if wrong:
            break
        wrong = [f"step {i}: {w}" for w in site.step(str(i), files)]
    if not wrong:
        site.remove()
    return wrong, site.counters


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True, help="a native eco")
    ap.add_argument("--out", default=os.path.join(common.ROOT, "build", "test", "incremental-fuzz"))
    ap.add_argument("--jobs", type=int, default=common.default_jobs())
    ap.add_argument("--from", dest="first", type=int, help="the first seed")
    ap.add_argument("--to", type=int, help="the seed after the last")
    ap.add_argument("--steps", type=int, default=1)
    ap.add_argument("--imports", action="store_true")
    ap.add_argument("--pointfree", action="store_true")
    ap.add_argument("--multi", action="store_true")
    ap.add_argument("--state-file", action="store_true", help="also compare the solver's state file")
    ap.add_argument("--facts", choices=["off", "on", "predict", "verify", "partial", "skip"], help="build with this value of names.facts, and also compare the facts for the next build (not with off, which has none)")
    ap.add_argument("--facts-most", type=int, help="the value of names.factsMost; 0 takes away the limit on how much of the program a prediction or a partial run looks at")
    ap.add_argument("--build", choices=["optimized", "dev"], default="optimized", help="the build mode of every build")
    args = ap.parse_args()
    common.BUILD_MODE = args.build
    common.FACTS = args.facts
    common.FACTS_MOST = args.facts_most
    if (args.first is None) != (args.to is None):
        sys.exit("fuzz-small-edits: --from and --to go together")
    options = Options(args.steps, args.imports, args.pointfree, args.multi)
    if args.first is not None:
        work = [(seed, options) for seed in range(args.first, args.to)]
    elif options != Options(1, False, False, False):
        sys.exit("fuzz-small-edits: --steps, --imports, --pointfree and --multi need --from and --to")
    else:
        work = [(seed, Options(1, seed % 2 == 1, seed % 4 >= 2, False)) for seed in range(200)]
        work += [(seed, Options(6, True, True, True)) for seed in range(20)]
    args.eco = os.path.abspath(args.eco)
    args.state_payload = common.load_state_payload() if args.state_file else None
    args.out = common.prepare_out(args.out)
    began, failed, counters = time.time(), 0, []
    with ThreadPoolExecutor(args.jobs) as pool:
        for (seed, chosen), (wrong, made) in zip(work, pool.map(lambda w: check(args, *w), work)):
            counters += made
            if wrong:
                failed += 1
                print(f"FAIL seed {seed} (repeat with --from {seed} --to {seed + 1}{flags(chosen)}): " + "; ".join(wrong), flush=True)
    print(common.counters_summary(counters))
    print(f"small-edits fuzz: {'FAIL' if failed else 'PASS'}, {len(work)} programs, {len(counters)} edits compared, {failed} failed, {time.time() - began:.0f} s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
