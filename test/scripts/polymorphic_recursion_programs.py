"""The corpus of the polymorphic-recursion check: small programs, each with its correct verdict and the reason.

A program is refused if and only if monomorphization needs endlessly many specializations (specs) for it.
`{{x | y}}` in a declaration stands for `x + y`; the script writes the parts in every order. In the same way it changes the
order of the declarations of a module, of the calls in `main` and of the imports.
"""

FINITE, ENDLESS, TYPE_ERROR = "finite", "endless", "type error"
PROGRAMS = []


class Program:
    def __init__(self, name, verdict, why, decls, calls, result, modules):
        self.name, self.verdict, self.why = name, verdict, why
        self.decls, self.calls, self.result, self.modules = decls, calls, result, modules


def add(name, verdict, why, decls, calls, result=None, modules=None):
    """`decls` are the declarations of the main module, `modules` those of the modules it imports, `calls` the Int expressions
    that `main` adds up, and `result` their sum."""
    PROGRAMS.append(Program(name, verdict, why, [d.strip("\n") for d in decls], calls, result,
                            {m: [d.strip("\n") for d in ds] for m, ds in (modules or {}).items()}))


# --- finite: growth that stops -------------------------------------------------------------------------------------------


def chain(k, names):
    """k type variables, each of which gets a list of the one before it; the first gets List Int."""
    vs = [f"a{i}" for i in range(1, k + 1)]
    out = []
    for i, f in enumerate(names):
        to = names[(i + 1) % len(names)]
        args = " ".join(["[ n ]"] + [f"[ {v} ]" for v in vs[:-1]]) if i == 0 else " ".join(vs)
        body = (f"    if n <= 0 then\n        0\n\n    else\n        1 + {to} (n - 1) {args}" if i == 0 else f"    {to} n {args}")
        out.append(f"{f} : Int -> {' -> '.join(vs)} -> Int\n{f} n {' '.join(vs)} =\n{body}")
    return out


for k in range(1, 6):
    for names in (["f", "g"], ["f", "g", "h"]):
        add(f"chain{k}-through{len(names)}", FINITE,
            f"a1 becomes List Int, a2 a list of a1 and so on. No variable gets itself back larger. After {k} turns nothing is new: "
            f"{k + 1} specs of f and {k} of each other function.",
            chain(k, names), ["f 9 " + " ".join(["1"] * k)], 9)

add("two-callers", FINITE,
    "The program of the review: f, g, f, g, f and no more, though the type grows twice. In one order of the calls the specs are met one after the other.",
    ["one : Int -> Int\none n =\n    D.f n n n",
     "two : Int -> Int\ntwo n =\n    {{D.f n n n | D.f n [ n ] [ n ] | D.f n [ n ] [ [ n ] ]}}"],
    ["one 3", "two 3"], 36,
    {"D": ["f : Int -> a -> b -> Int\nf n a b =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ n ] [ a ]",
           "g : Int -> a -> b -> Int\ng n a b =\n    if n <= -5 then\n        1\n\n    else\n        2 + f n a b"]})
add("swap", FINITE, "The two variables change places at each call: f and g at (Int, String) and at (String, Int).",
    ["f : Int -> a -> b -> Int\nf n a b =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) b a",
     "g : Int -> a -> b -> Int\ng n a b =\n    f n a b"], ["f 5 1 \"x\""], 5)
add("rotate", FINITE, "Three variables change places in a circle, so there are three specs of each function.",
    ["f : Int -> a -> b -> c -> Int\nf n a b c =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) b c a",
     "g : Int -> a -> b -> c -> Int\ng n a b c =\n    f n a b c"], ["f 7 1 \"x\" [ 'c' ]"], 7)
add("no-recursion", FINITE, "Types that nest, but size calls nothing of its own.",
    ["size : a -> Int\nsize _ =\n    1"],
    ["size 1", "size [ 1 ]", "size [ [ 1 ] ]", "size [ [ [ 1 ] ] ]", "size [ [ [ [ 1 ] ] ] ]", "size ( 1, 2 )", "size ( ( 1, 2 ), 3 )"], 7)
add("tower", FINITE, "The type grows at each call, but no function comes back to itself.",
    ["f0 : a -> Int\nf0 x =\n    {{f1 [ x ] | f1 [ [ x ] ]}}", "f1 : a -> Int\nf1 x =\n    {{f2 [ x ] | f2 [ [ x ] ]}}",
     "f2 : a -> Int\nf2 x =\n    {{f3 [ x ] | f3 [ [ x ] ]}}", "f3 : a -> Int\nf3 _ =\n    1"], ["f0 1", "f0 [ 1 ]"], 16)
add("one-type", FINITE, "Two functions call each other at their own type.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) x", "g : Int -> a -> Int\ng n x =\n    f n x"],
    ["f 4 1", "f 4 [ 1 ]", "f 4 [ [ 1 ] ]", "f 4 \"s\""], 16)
add("grows-out-of-the-circle", FINITE, "f and g keep their type. The larger types go to size, which does not come back.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        size [ [ x ] ]\n\n    else\n        {{size [ x ] | g (n - 1) x}}",
     "g : Int -> a -> Int\ng n x =\n    f n x", "size : a -> Int\nsize _ =\n    1"], ["f 4 1", "f 4 [ 1 ]"], 10)
add("constant-type", FINITE, "The variable is always replaced by List Int, whatever it was.",
    ["f : Int -> a -> Int\nf n _ =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ n ]", "g : Int -> a -> Int\ng n x =\n    f n x"],
    ["f 4 'c'"], 4)
add("one-variable-from-the-other", FINITE, "b becomes a list of a, and a stays: ( a, b ), then ( a, List a ).",
    ["f : Int -> a -> b -> Int\nf n a _ =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) a [ a ]",
     "g : Int -> a -> b -> Int\ng n a b =\n    f n a b"], ["f 4 1 2"], 4)
add("wraps-and-unwraps", FINITE, "f passes a list to g, whose variable is the element, and g passes the element back.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ x ]",
     "g : Int -> List a -> Int\ng n xs =\n    case xs of\n        x :: _ ->\n            f n x\n\n        [] ->\n            0"], ["f 4 1"], 4)
add("open-variable", FINITE, "g gets a list of nothing, whose variable is not that of f. So f is at Int and at List ?, and no more.",
    ["f : Int -> a -> Int\nf n _ =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) []", "g : Int -> List a -> Int\ng n xs =\n    f n xs"],
    ["f 4 1"], 4)
add("unused-in-main", FINITE, "The functions that grow are used by nothing.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ x ]", "g : Int -> a -> Int\ng n x =\n    f n x",
     "used : Int -> Int\nused n =\n    n + 1"], ["used 1"], 2)
add("unused-in-import", FINITE, "The functions that grow are in an imported module and used by nothing but themselves.",
    ["local : Int\nlocal =\n    1"], ["D.used 1", "local"], 3,
    {"D": ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ x ]", "g : Int -> a -> Int\ng n x =\n    f n x",
           "used : Int -> Int\nused n =\n    n + 1"]})
add("unused-local", FINITE, "The local function that calls g at a larger type is used by nothing. It is left out, so nothing grows.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        never y =\n            g n [ y ]\n    in\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) x",
     "g : Int -> a -> Int\ng n x =\n    f n x"], ["f 4 1"], 4)
NESTED = "type Nested a\n    = Flat a\n    | Nest (Nested (List a))"
add("nested-type-alone", FINITE, "A nested type is no fault. isFlat and flip stay at one type.",
    [NESTED, "isFlat : Nested a -> Int\nisFlat x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest _ ->\n            0",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        isFlat x\n\n    else\n        flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"], ["isFlat (Nest (Nest (Flat [ [ 1 ] ])))", "flip 3 (Nest (Flat [ \"a\" ]))", "flip 3 (Flat 'c')"], 1)
add("unused-local-to-a-circle", FINITE, "The circle of g and h grows. Only a local function that is not used leads there from f, and it is left out.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        unused y =\n            g n y\n    in\n    size [ x ] + n", "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x", "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", "f 1 \"s\"", "f 1 [ 1 ]", "f 1 'c'", "f 1 1.5", "f 1 ( 1, 2 )"], 12)
add("unused-local-to-a-local-circle", FINITE, "As before, with three local functions. The circle of od and oe grows, but only the local function in ev that is not used leads to it.",
    ["use : Int -> Int\nuse k =\n    let\n        ev : Int -> a -> Int\n        ev n x =\n            let\n                unused y =\n                    od n y\n            in\n            size [ x ] + n\n\n        od : Int -> a -> Int\n        od n x =\n            oe n [ x ]\n\n        oe : Int -> a -> Int\n        oe n x =\n            if n <= 0 then\n                ev n x\n\n            else\n                od (n - 1) x\n    in\n    " + " + ".join("ev k " + v for v in ["1", '"s"', "'c'", "1.5", "[ 1 ]", '[ "s" ]', "[ 'c' ]", "[ 1.5 ]", "( 1, 2 )", "( 1, 'c' )", "( 'c', 1 )"]), "size : a -> Int\nsize _ =\n    1"],
    ["use 1"], 22)
add("unused-group-to-a-circle", FINITE, "Only two local functions that call each other and that nothing else uses lead from f to the circle of g and h that grows. The names alone put all three in one circle, but such a group is left out.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        u : Int -> b -> Int\n        u i y =\n            v i y\n\n        v : Int -> b -> Int\n        v i y =\n            if i <= 0 then\n                0\n\n            else\n                u (i - 1) y + g i y\n    in\n    size [ x ] + n", "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x", "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", "f 1 \"s\"", "f 1 [ 1 ]", "f 1 'c'", "f 1 1.5", "f 1 ( 1, 2 )"], 12)
add("unused-group-to-a-local-circle", FINITE, "As before, with three local functions. The circle of od and oe grows, but ev leads to it only from a group of local functions that is not used.",
    ["use : Int -> Int\nuse k =\n    let\n        ev : Int -> a -> Int\n        ev n x =\n            let\n                u : Int -> b -> Int\n                u i y =\n                    v i y\n\n                v : Int -> b -> Int\n                v i y =\n                    if i <= 0 then\n                        0\n\n                    else\n                        u (i - 1) y + od i y\n            in\n            size [ x ] + n\n\n        od : Int -> a -> Int\n        od n x =\n            oe n [ x ]\n\n        oe : Int -> a -> Int\n        oe n x =\n            if n <= 0 then\n                ev n x\n\n            else\n                od (n - 1) x\n    in\n    " + " + ".join("ev k " + v for v in ["1", '"s"', "'c'", "1.5", "[ 1 ]", '[ "s" ]', "[ 'c' ]", "[ 1.5 ]", "( 1, 2 )", "( 1, 'c' )", "( 'c', 1 )"]), "size : a -> Int\nsize _ =\n    1"],
    ["use 1"], 22)
add("silly-type", FINITE, "As elm/compiler issue 1858 with a second function: Silly a b calls Silly Int b, which stays.",
    ["type Silly a b\n    = AsB b\n    | Deeply (Silly a a) (Silly Int b)\n    | NoArg",
     "count : Silly a b -> Int\ncount x =\n    case x of\n        AsB _ ->\n            1\n\n        Deeply l r ->\n            {{count2 l | count2 r}}\n\n        NoArg ->\n            0",
     "count2 : Silly a b -> Int\ncount2 x =\n    count x"],
    ["count (Deeply (AsB ()) (Deeply (AsB 1) (AsB \"b\")))"], 3)
add("local-helper", FINITE, "A local function used at its own results: one copy for each type in the text.",
    ["use : Int -> Int\nuse n =\n    let\n        wrap x =\n            [ x ]\n    in\n    {{List.length (wrap (wrap (wrap n))) | List.length (wrap n)}}"], ["use 1"], 2)
add("local-circle-one-type", FINITE, "Local functions that call each other at their own type, used at two types.",
    ["use : Int -> Int\nuse k =\n    let\n        ev : Int -> a -> Int\n        ev n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + od (n - 1) x\n\n        od : Int -> a -> Int\n        od n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + ev (n - 1) x\n    in\n    {{ev k 1 | od k \"s\" | ev k [ 'c' ]}}"], ["use 3"], 9)


def local_chain(k):
    vs = [f"a{i}" for i in range(1, k + 1)]
    sig, ps = " -> ".join(["Int"] + vs + ["Int"]), " ".join(vs)
    grown = " ".join(["[ n ]"] + [f"[ {v} ]" for v in vs[:-1]])
    return (f"use : Int -> Int\nuse k =\n    let\n        ev : {sig}\n        ev n {ps} =\n            if n <= 0 then\n                0\n\n            else\n"
            f"                1 + od (n - 1) {grown}\n\n        od : {sig}\n        od n {ps} =\n            if n <= 0 then\n                0\n\n            else\n                1 + ev (n - 1) {ps}\n    in\n"
            f"    {{{{ev k {' '.join(['1'] * k)} | od k {' '.join(['1'] * k)}}}}}")


for k in (1, 2, 3, 4):
    add(f"local-chain{k}", FINITE, f"The chain of {k} variables with local functions: it stops after {k} turns.", [local_chain(k)], ["use 12"], 24)
add("value-at-types", FINITE, "f is passed as a value at several types. It calls g at its own type.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) x", "g : Int -> a -> Int\ng n x =\n    f n x"],
    ["List.sum (List.map (f 2) [ 1, 2 ])", "List.sum (List.map (f 2) [ \"a\" ])", "List.sum (List.map (f 2) [ [ 1 ] ])"], 8)
add("open-record", FINITE, "Functions over records with more fields, at two records, which stay.",
    ["f : { r | n : Int } -> Int\nf r =\n    if r.n <= 0 then\n        0\n\n    else\n        1 + g { r | n = r.n - 1 }", "g : { r | n : Int } -> Int\ng r =\n    f r"],
    ["f { n = 3 }", "f { n = 3, x = \"s\" }", "f { n = 3, x = [ 1 ], y = 'c' }"], 9)
add("numbers", FINITE, "A variable of numbers, at Int and at Float.",
    ["f : Int -> number -> number\nf n x =\n    if n <= 0 then\n        x\n\n    else\n        g (n - 1) (x + 1)", "g : Int -> number -> number\ng n x =\n    f n x"],
    ["f 3 1", "round (f 3 1.5)"], 9)
add("number-then-list", FINITE, "f is at numbers and calls h at a list of them; h calls k and back at one type.",
    ["f : Int -> number -> Int\nf n x =\n    h n [ x + 1 ]", "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + k (n - 1) x", "k : Int -> a -> Int\nk n x =\n    h n x"],
    ["f 3 1", "f 3 1.5"], 6)

# --- endless ---------------------------------------------------------------------------------------------------------------


def grows(name, why, typ, expr, extra=()):
    """f hands g its x inside a larger value; g hands it back."""
    add(name, ENDLESS, why, list(extra) + [
        f"f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) {expr}", f"g : Int -> {typ} -> Int\ng n y =\n    f n y"],
        ["f 3 1"])


T = "f is at a, then at {}, then at {} of that, and so on: a comes back to itself larger."
grows("list", T.format("List a", "List"), "a", "[ x ]")
grows("list-in-type", "As list, with the list written in the type of g.", "List a", "[ x ]")
grows("tuple", T.format("( a, a )", "a pair"), "( a, a )", "( x, x )")
grows("triple", T.format("( Int, a, Int )", "a triple"), "a", "( n, x, n )")
grows("record", T.format("{ v : a }", "a record"), "{ v : a }", "{ v = x }")
grows("maybe", T.format("Maybe a", "Maybe"), "Maybe a", "(Just x)")
grows("function", T.format("Int -> a", "a function"), "(Int -> a)", "(\\_ -> x)")
grows("function-argument", T.format("a -> Int", "a function"), "(a -> Int)", "(\\y -> if [ x ] == [ y ] then 1 else 2)")
grows("alias", "The alias stands for a record that holds a.", "Named a", "{ name = \"\", value = x }", ["type alias Named a =\n    { name : String, value : a }"])
grows("wrapper", "A type with one constructor is a type of its own around a.", "Wrapper a", "(Wrapper x)", ["type Wrapper a\n    = Wrapper a"])
grows("phantom", "The argument of Tag is in the type though no value has it, and the type is what a spec is made for.", "a", "(retag (tagOf x))",
      ["type Tag a\n    = Tag", "tagOf : a -> Tag a\ntagOf _ =\n    Tag", "retag : Tag a -> Tag (List a)\nretag _ =\n    Tag"])
add("three", ENDLESS, "One of three edges grows.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) x", "g : Int -> a -> Int\ng n x =\n    h n [ x ]", "h : Int -> a -> Int\nh n x =\n    f n x"], ["f 3 1"])
add("nested-type", ENDLESS, "depth of Nested a needs back at Nested (List a), and that depth at the same.",
    [NESTED, "depth : Nested a -> Int\ndepth x =\n    case x of\n        Flat _ ->\n            0\n\n        Nest inner ->\n            1 + back inner", "back : Nested a -> Int\nback x =\n    depth x"],
    ["depth (Nest (Flat [ 1 ]))"])
add("grows-in-a-swap", ENDLESS, "f a b needs f (List b) a: after two turns a is a list of a list of itself.",
    ["f : Int -> a -> b -> Int\nf n a b =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ b ] a", "g : Int -> a -> b -> Int\ng n a b =\n    f n a b"], ["f 3 1 2"])
add("two-ways", ENDLESS, "f comes back through g at its own type and through h at a larger one.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        {{g (n - 1) x | h (n - 1) x}}", "g : Int -> a -> Int\ng n x =\n    f n x", "h : Int -> a -> Int\nh n x =\n    f n [ x ]"], ["f 3 1"])
add("grows-more-than-it-shrinks", ENDLESS, "f wraps twice and g takes one list off.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ [ x ] ]",
     "g : Int -> List a -> Int\ng n xs =\n    case xs of\n        x :: _ ->\n            f n x\n\n        [] ->\n            0"], ["f 3 1"])
add("accumulator", ENDLESS, "a stays and b becomes ( a, b ) each time.",
    ["f : Int -> a -> b -> Int\nf n a b =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) a ( a, b )", "g : Int -> a -> b -> Int\ng n a b =\n    f n a b"], ["f 3 1 ()"])
add("long-chain-then-circle", ENDLESS, "As chain3, but the last variable comes back in the first.",
    ["f : Int -> a -> b -> c -> Int\nf n a b c =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) c a [ b ]", "g : Int -> a -> b -> c -> Int\ng n a b c =\n    f n a b c"], ["f 3 1 2 3"])


def inside(name, why, body, g="g : Int -> a -> Int\ng n x =\n    f n x"):
    add(name, ENDLESS, why, [f"f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n{body}", g], ["f 3 1"])


inside("in-lambda", "The call that grows is in a lambda.", "        1 + (\\y -> g (n - 1) [ y ]) x")
inside("in-map", "The call that grows is in the function given to List.map.", "        List.sum (List.map (\\y -> g (n - 1) [ y ]) [ x ])")
inside("as-value", "g is passed as a value at List a.", "        List.sum (List.map (g (n - 1)) [ [ x ] ])")
inside("in-pipe", "g is composed with a function that makes a list.", "        1 + (List.singleton >> g (n - 1)) x")
inside("in-let-value", "The call that grows is the value of a let.", "        let\n            r =\n                g (n - 1) [ x ]\n        in\n        1 + r")
inside("in-let-function", "A local function of its own variable y calls g at List y, and is used at a.",
       "        let\n            up y =\n                g (n - 1) [ y ]\n        in\n        1 + up x")
inside("let-function-grows", "The local function keeps its type, but is used at List a.",
       "        let\n            same y =\n                g (n - 1) y\n        in\n        1 + same [ x ]")
inside("let-in-let", "Two local functions, of which the outer one makes the list.",
       "        let\n            up y =\n                let\n                    same z =\n                        g (n - 1) z\n                in\n                same [ y ]\n        in\n        1 + up x")
inside("let-value-grows", "The list is made in a let and used in the call.", "        let\n            xs =\n                [ x ]\n        in\n        1 + g (n - 1) xs")
inside("let-destructured", "The list is taken out of a pair.", "        let\n            ( xs, k ) =\n                ( [ x ], n - 1 )\n        in\n        1 + g k xs")
inside("in-case", "The list is a part of a value that a case takes apart.", "        case Just [ x ] of\n            Just xs ->\n                1 + g (n - 1) xs\n\n            Nothing ->\n                0")
inside("never-runs", "The call that grows never runs, but its spec is made.", "        if n > n + 1 then\n            g n [ x ]\n\n        else\n            f (n - 1) x")
inside("comparable", "Lists of comparable values are comparable.", "        1 + g (n - 1) [ [ x ] ]", )
add("comparable-variable", ENDLESS, "comparable becomes List comparable.",
    ["f : Int -> comparable -> Int\nf n x =\n    if x < x then\n        0\n\n    else if n <= 0 then\n        1\n\n    else\n        1 + g (n - 1) [ x ]", "g : Int -> comparable -> Int\ng n x =\n    f n x"], ["f 3 1"])
add("open-record-grows", ENDLESS, "The other fields of g's record are { y : List a }, and f gets the whole record, which holds them.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) { x = n, y = [ x ] }", "g : Int -> { r | x : Int } -> Int\ng n r =\n    f n r"], ["f 3 1"])
add("open-record-extended", FINITE, "Each turn adds a field y to the other fields, but a record has one field y, so the second turn adds nothing.",
    ["more : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }\nmore _ =\n    Nothing", "f : Int -> Maybe { r | x : Int } -> Int\nf n r =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) (more r)", "g : Int -> Maybe { r | x : Int } -> Int\ng n r =\n    f n r"],
    ["f 6 (Just { x = 3 })", "f 6 (Just { x = 3, z = 'c' })"], 12)
add("open-record-extended-by-two", FINITE, "One way back adds a field y, the other a field z; there are four sets of fields.",
    ["withY : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }\nwithY _ =\n    Nothing", "withZ : Maybe { r | x : Int } -> Maybe { r | x : Int, z : String }\nwithZ _ =\n    Nothing",
     "f : Int -> Maybe { r | x : Int } -> Int\nf n r =\n    if n <= 0 then\n        0\n\n    else\n        1 + {{g (n - 1) (withY r) | g (n - 1) (withZ r)}}", "g : Int -> Maybe { r | x : Int } -> Int\ng n r =\n    f n r"],
    ["f 3 (Just { x = 3 })"], 7)
add("open-record-field-replaced", FINITE, "f makes the field y an Int, whatever it was. g puts a record with its other fields into y, and those never have a y. So y does not grow.",
    ["plain : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }\nplain _ =\n    Nothing", "wrap : Maybe { r | x : Int, y : Int } -> Maybe { r | x : Int, y : List { r | x : Int } }\nwrap _ =\n    Nothing",
     "f : Int -> Maybe { r | x : Int } -> Int\nf n m =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) (plain m)", "g : Int -> Maybe { r | x : Int, y : Int } -> Int\ng n m =\n    f n (wrap m)"],
    ["f 3 (Just { x = 3 })", "f 3 (Just { x = 3, a = 'c' })", "f 3 (Just { x = 3, b = 'c' })", "f 3 (Just { x = 3, c = 'c' })"], 12)
add("open-record-field-kept", ENDLESS, "The same, but g puts in the whole record with its y.",
    ["plain : Maybe { r | x : Int } -> Maybe { r | x : Int, z : Int }\nplain _ =\n    Nothing", "wrap : Maybe { r | x : Int, z : Int } -> Maybe { r | x : Int, y : List { r | x : Int } }\nwrap _ =\n    Nothing",
     "f : Int -> Maybe { r | x : Int } -> Int\nf n m =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) (plain m)", "g : Int -> Maybe { r | x : Int, z : Int } -> Int\ng n m =\n    f n (wrap m)"],
    ["f 3 (Just { x = 3 })"])
add("open-record-in-its-own-field", ENDLESS, "Each turn puts a record with the other fields into the field y.",
    ["more : Maybe { r | x : Int } -> Maybe { r | x : Int, y : List { r | x : Int } }\nmore _ =\n    Nothing", "f : Int -> Maybe { r | x : Int } -> Int\nf n r =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) (more r)", "g : Int -> Maybe { r | x : Int } -> Int\ng n r =\n    f n r"],
    ["f 3 (Just { x = 3 })"])
add("result-type", ENDLESS, "The variable is only in the result: build of Maybe a needs back of Maybe (List a).",
    ["build : Int -> Maybe a\nbuild n =\n    if n <= 0 then\n        Nothing\n\n    else\n        Maybe.andThen List.head (back (n - 1))", "back : Int -> Maybe (List a)\nback n =\n    build n"],
    ["Maybe.withDefault 4 (build 3)"])
add("from-import", ENDLESS, "The circle is in an imported module, and one of two callers starts it.",
    ["one : Int -> Int\none n =\n    {{D.f n n | D.other n}}"], ["one 3", "D.other 1"], None,
    {"D": ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + g (n - 1) [ x ]", "g : Int -> a -> Int\ng n x =\n    f n x", "other : Int -> Int\nother n =\n    n"]})
add("local-circle", ENDLESS, "Local functions that call each other: ev at a, od at ( a, a ), ev at that.",
    ["use : Int -> Int\nuse k =\n    let\n        ev : Int -> a -> Int\n        ev n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + od (n - 1) ( x, x )\n\n        od : Int -> a -> Int\n        od n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + ev (n - 1) x\n    in\n    ev k 1"], ["use 3"])
add("local-circle-in-circle", ENDLESS, "The local functions keep their type, but call g at a larger one, and g calls f.",
    ["f : Int -> a -> Int\nf k a =\n    let\n        ev : Int -> b -> Int\n        ev n x =\n            if n <= 0 then\n                0\n\n            else\n                {{od (n - 1) x | g (n - 1) [ x ]}}\n\n        od : Int -> b -> Int\n        od n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + ev (n - 1) x\n    in\n    ev k a",
     "g : Int -> a -> Int\ng n x =\n    f n x"], ["f 3 1"])
add("two-circles", ENDLESS, "Two circles that grow; the message must always name the same one.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        {{g (n - 1) [ x ] | p (n - 1) x}}", "g : Int -> a -> Int\ng n x =\n    f n x",
     "p : Int -> a -> Int\np n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + q (n - 1) (Just x)", "q : Int -> a -> Int\nq n x =\n    p n x"], ["f 3 1", "p 3 'c'"])

# --- circles whose functions cannot all have one type, which is what the inference of lambda sets gives them --------------

add("one-type-has-no-end", FINITE, "g is used at a list of f's type, and h at the types of both. So no one type fits all three, but h goes back to f at Int only.",
    ["f : Int -> a -> b -> Int\nf n x y =\n    if n <= 0 then\n        0\n\n    else\n        {{1 + g (n - 1) [ x ] [ y ] | h (n - 1) x y}}",
     "g : Int -> a -> b -> Int\ng n x y =\n    if n <= 0 then\n        0\n\n    else\n        1 + h (n - 1) x y",
     "h : Int -> a -> b -> Int\nh n x y =\n    if n <= 0 then\n        0\n\n    else\n        1 + f (n - 1) n n"],
    ["f 6 'c' \"s\"", "g 5 1 'c'", "h 4 [ 1 ] 2"], 30)
add("one-type-has-no-end-local", FINITE, "The same with local functions.",
    ["use : Int -> Int\nuse k =\n    let\n        f : Int -> a -> b -> Int\n        f n x y =\n            if n <= 0 then\n                0\n\n            else\n                {{1 + g (n - 1) [ x ] [ y ] | h (n - 1) x y}}\n\n        g : Int -> a -> b -> Int\n        g n x y =\n            if n <= 0 then\n                0\n\n            else\n                1 + h (n - 1) x y\n\n        h : Int -> a -> b -> Int\n        h n x y =\n            if n <= 0 then\n                0\n\n            else\n                1 + f (n - 1) n n\n    in\n    f k 'c' \"s\" + g k 1 'c' + h k [ 1 ] 2"],
    ["use 6"], 40)
add("one-type-has-no-end-function", FINITE, "The same, with a function over the type among the parameters, which each function calls.",
    ["f : Int -> (a -> Int) -> a -> b -> Int\nf n k x y =\n    if n <= 0 then\n        k x\n\n    else\n        {{1 + g (n - 1) (\\l -> List.length l) [ x ] [ y ] | h (n - 1) k x y}}",
     "g : Int -> (a -> Int) -> a -> b -> Int\ng n k x y =\n    if n <= 0 then\n        k x\n\n    else\n        1 + h (n - 1) k x y",
     "h : Int -> (a -> Int) -> a -> b -> Int\nh n k x y =\n    if n <= 0 then\n        k x\n\n    else\n        1 + f (n - 1) (\\i -> i + 1) n n"],
    ["f 6 (\\_ -> 7) 'c' \"s\"", "g 5 (\\i -> i) 1 'c'", "h 4 List.length [ 1 ] 2"], 55)
add("one-type-has-no-end-twice", FINITE, "The same with three parameters. In the one type for all, a is a list of itself and b a list of lists of itself, and the last parameter makes them equal. To follow the two would never end.",
    ["f : Int -> a -> b -> Int\nf n a b =\n    if n <= 0 then\n        0\n\n    else\n        1 + {{g (n - 1) [ a ] [ [ b ] ] b | h (n - 1) a b a}}",
     "g : Int -> a -> b -> c -> Int\ng n s t u =\n    if n <= 0 then\n        0\n\n    else\n        1 + h (n - 1) s t u",
     "h : Int -> a -> b -> c -> Int\nh n p q r =\n    if n <= 0 then\n        0\n\n    else\n        1 + f (n - 1) n n"],
    ["f 6 'c' \"s\"", "g 5 1 'c' 'd'", "h 4 [ 1 ] 2 3"], 30)
add("one-type-has-no-end-endless", ENDLESS, "f1 leads to f0, but the circle of f0 and f2 grows by itself: f0 gives v1 as both, and f2 puts its v0 in two lists.",
    ["f0 : Int -> a -> b -> Int\nf0 n v0 v1 =\n    if n <= 0 then\n        0\n\n    else\n        1 + f2 (n - 1) v1 v1",
     "f1 : Int -> a -> b -> Int\nf1 n v0 v1 =\n    if n <= 0 then\n        0\n\n    else\n        1 + f0 (n - 1) (\\_ -> v0) [ v0 ] + f0 (n - 1) { v = v0 } v0",
     "f2 : Int -> a -> b -> Int\nf2 n v0 v1 =\n    if n <= 0 then\n        0\n\n    else\n        1 + {{f0 (n - 1) [ [ v0 ] ] v1 | f0 (n - 1) v0 [ v0 ]}}"],
    ["f2 2 [ 1 ] [ 1 ]", "f1 2 1 1", "f0 2 1 1"])

# --- nested data types: a type that holds itself at a larger type is no fault while the functions stay at one type -------

add("nested-type-printed", FINITE, "Values of three depths, compared and printed.",
    ["type Nested a\n    = Flat a\n    | Nest (Nested (List a))",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest _ ->\n            2",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 3 (Flat 'c')", 'flip 2 (Nest (Flat [ "a" ]))', "flip 1 (Nest (Nest (Flat [ [ 1 ] ])))", "(if Nest (Flat [ 1, 2 ]) == Nest (Flat [ 1, 2 ]) then 1 else 0)", "(if Nest (Flat [ 1, 2 ]) == Nest (Flat [ 1, 3 ]) then 1 else 0)", "(if Nest (Nest (Flat [ [ 1 ] ])) == Nest (Nest (Flat [ [ 1 ] ])) then 1 else 0)", "String.length (Debug.toString (Nest (Nest (Flat [ [ 'c' ], [] ]))))", "String.length (Debug.toString (Nest (Flat [ 1.5 ])))"], 59)
add("nested-type-taken-apart", FINITE, "The function takes the type apart to two levels, and so names the third.",
    ["type Nested a\n    = Flat a\n    | Nest (Nested (List a))",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest (Flat l) ->\n            10 + List.length l\n\n        Nest (Nest (Flat l)) ->\n            20 + List.length l\n\n        Nest (Nest (Nest _)) ->\n            30",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest (Flat [ 1, 2 ]))", "flip 1 (Nest (Nest (Flat [ [ 1 ], [ 2 ], [ 3 ] ])))", "flip 1 (Nest (Nest (Nest (Flat [ [ [ 1 ] ] ]))))"], 70)
add("nested-type-in-record", FINITE, "The larger type is in a field of a record.",
    ["type Nested a\n    = Flat a\n    | Nest { inner : Nested (List a), n : Int }",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest r ->\n            r.n",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest { inner = Flat [ 'c' ], n = 5 })", "(if Nest { inner = Flat [ 1 ], n = 5 } == Nest { inner = Flat [ 1 ], n = 5 } then 1 else 0)", "String.length (Debug.toString (Nest { inner = Nest { inner = Flat [ [ 1 ] ], n = 2 }, n = 5 }))"], 67)
add("nested-type-in-tuple", FINITE, "The larger type is in a tuple, and is a pair.",
    ["type Nested a\n    = Flat a\n    | Nest ( Nested ( a, a ), Int )",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest ( _, k ) ->\n            k",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest ( Flat ( 'c', 'd' ), 5 ))", "(if Nest ( Flat ( 1, 2 ), 5 ) == Nest ( Flat ( 1, 2 ), 5 ) then 1 else 0)", "String.length (Debug.toString (Nest ( Nest ( Flat ( ( 1, 2 ), ( 3, 4 ) ), 6 ), 5 )))"], 45)
add("nested-type-through-alias", FINITE, "The larger type is behind an alias with a parameter.",
    ["type alias Inner b =\n    { inner : Nested (List b) }",
     "type Nested a\n    = Flat a\n    | Nest (Inner (Maybe a))",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest _ ->\n            2",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest { inner = Flat [ Just 'c' ] })", "(if Nest { inner = Flat [ Just 1 ] } == Nest { inner = Flat [ Nothing ] } then 1 else 0)", "String.length (Debug.toString (Nest { inner = Flat [ Just 1 ] }))"], 35)
add("nested-type-of-two", FINITE, "Two types that hold each other, and one of the two steps adds a list.",
    ["type Nested a\n    = Flat a\n    | Nest (Other (List a))",
     "type Other a\n    = End\n    | Other a (Nested a)",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest _ ->\n            2",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest End)", "flip 1 (Nest (Other [ 1 ] (Flat [ 2 ])))", "(if Nest (Other [ 1 ] (Flat [ 2 ])) == Nest (Other [ 1 ] (Flat [ 2 ])) then 1 else 0)", "String.length (Debug.toString (Nest (Other [ 1 ] (Nest (Other [ [ 1 ] ] (Flat [ [ 2 ] ]))))))"], 59)
add("nested-type-one-constructor", FINITE, "One constructor with one field, which the compiler leaves out of the value.",
    ["type Nested a\n    = Nest (Maybe (Nested (List a)))",
     "size : Nested a -> Int\nsize (Nest m) =\n    case m of\n        Nothing ->\n            1\n\n        Just _ ->\n            2",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Nest Nothing)", "flip 1 (Nest (Just (Nest Nothing)))", "flip 1 (Nest (Just (Nest (Just (Nest Nothing)))))", "(if Nest (Just (Nest Nothing)) == Nest (Just (Nest Nothing)) then 1 else 0)", "String.length (Debug.toString (Nest (Just (Nest (Just (Nest Nothing))))))"], 49)
add("nested-type-with-function", FINITE, "The larger type is the result of a function in the value.",
    ["type Nested a\n    = Flat a\n    | Nest (() -> Nested (List a))",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat _ ->\n            1\n\n        Nest next ->\n            case next () of\n                Flat _ ->\n                    2\n\n                Nest _ ->\n                    3",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Flat 'c')", "flip 1 (Nest (\\_ -> Flat [ 1 ]))", "flip 1 (Nest (\\_ -> Nest (\\_ -> Flat [ [ 1 ] ])))"], 9)
add("nested-type-in-list", FINITE, "The classic one: a perfectly balanced tree, in a list and beside the variable.",
    ["type Nested a\n    = Flat\n    | Nest a (List (Nested ( a, a )))",
     "size : Nested a -> Int\nsize x =\n    case x of\n        Flat ->\n            1\n\n        Nest _ l ->\n            List.length l",
     "flip : Int -> Nested a -> Int\nflip n x =\n    if n <= 0 then\n        size x\n\n    else\n        1 + flop (n - 1) x",
     "flop : Int -> Nested a -> Int\nflop n x =\n    flip n x"],
    ["flip 1 (Nest 'c' [ Flat, Flat ])", "flip 1 (Nest 1 [ Nest ( 1, 2 ) [ Flat ] ])", "(if Nest 1 [ Nest ( 1, 2 ) [] ] == Nest 1 [ Nest ( 1, 2 ) [] ] then 1 else 0)", "String.length (Debug.toString (Nest 1 [ Nest ( 1, 2 ) [ Nest ( ( 1, 2 ), ( 3, 4 ) ) [] ], Flat ]))"], 54)

# --- local functions that nothing uses -----------------------------------------------------------------------------------

add("unused-local-chain", FINITE, "Three local functions, each used only by one that is not used.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        one y =\n            g n y\n\n        two y =\n            one [ y ]\n\n        three y =\n            two y + one 1\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"], 6)
add("unused-local-loop", FINITE, "A local function that only it itself uses.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        loop i y =\n            if i <= 0 then\n                g n y\n\n            else\n                loop (i - 1) y\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"], 6)
add("unused-local-lambda", FINITE, "The local function is written as a lambda.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        unused =\n            \\y -> g n y\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"], 6)
add("unused-local-in-unused", FINITE, "A local function in a local function that is not used.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        unused y =\n            let\n                inner z =\n                    g n z\n            in\n            inner y\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"], 6)
add("unused-local-in-used", FINITE, "A local function that is not used, in one that is.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        used y =\n            let\n                unused z =\n                    g n z\n            in\n            size y\n    in\n    size [ x ] + used x + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        f n x\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"], 9)
add("unused-local-used-by-value", ENDLESS, "The local function is used by a value that nothing uses. Elm works such a value out all the same, so g is needed.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        fun y =\n            g n y\n\n        value =\n            fun x\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        0\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"])
add("unused-value", ENDLESS, "Nothing uses the value, but Elm works it out all the same, so g is needed.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        value =\n            g n x\n    in\n    size [ x ] + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        0\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"])
add("used-local-to-a-circle", ENDLESS, "The local function is used, so g is needed.",
    ["f : Int -> a -> Int\nf n x =\n    let\n        used y =\n            g n y\n    in\n    size [ x ] + used x + n",
     "g : Int -> a -> Int\ng n x =\n    h n [ x ]",
     "h : Int -> a -> Int\nh n x =\n    if n <= 0 then\n        0\n\n    else\n        g (n - 1) x",
     "size : a -> Int\nsize _ =\n    1"],
    ["f 1 1", 'f 1 "s"', "f 1 [ 1 ]"])

# --- not a question for this check: Elm refuses a definition that uses itself at another type ----------------------------

add("self", TYPE_ERROR, "A definition has one type in its own body, also with an annotation, so the type checker refuses it.",
    ["f : Int -> a -> Int\nf n x =\n    if n <= 0 then\n        0\n\n    else\n        1 + f (n - 1) [ x ]"], ["f 3 1"])
add("self-local", TYPE_ERROR, "The same for a local function.",
    ["use : Int -> Int\nuse k =\n    let\n        f : Int -> a -> Int\n        f n x =\n            if n <= 0 then\n                0\n\n            else\n                1 + f (n - 1) [ x ]\n    in\n    f k 1"], ["use 3"])
