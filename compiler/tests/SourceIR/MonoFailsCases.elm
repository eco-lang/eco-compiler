module SourceIR.MonoFailsCases exposing (expectBeforeMonoSuite, expectRejectedSuite, expectSuite)

{-| Programs that the build's steps after `Compiler.Compile` must reject, each
with the report it must be rejected with: the monomorphization module of the
negative catalogue (`SourceIR.Suite.RejectedSuites`). Without them, the compiler
could crash on such a program, or go on making specializations for a long time, or
report something else, and no test of a valid program would notice.

These programs get through every phase of `Compiler.Compile`; they fail in
the steps of `Compiler.Pipeline.Steps`, which `Builder.Generate` reports as a
`GenerateMonomorphizationError`. `Builder.Reporting.Exit` chooses the title from
the message. The two titles here are `STAGE ARITY LIMIT`, for a closure with too
many parameters and captured variables, and `MONOMORPHIZATION ERROR`, for a
message with no title of its own.

`expectBeforeMonoSuite` gives the programs, less the closure program, to the
checks of the stages before monomorphization (type checking, PostSolve,
pattern-match checking, typed optimization, the pre-mono passes), which they
all pass. `expectRejectedSuite` gives a check each program with its
`SourceIR.Suite.Rejection.Rejection`, the title and a fragment of the
message; `TestLogic.Reporting.ExpectedRejectionTest` checks that these steps,
under the default configuration, and no earlier stage reject each program with
that report. `expectSuite` gives a check only the programs. Every program
defines `testValue`, which the test pipeline's synthetic `main` uses.

The cases, by group:

  - "Polymorphic recursion" (`MONOMORPHIZATION ERROR`): programs whose
    specializations would grow without end, which the solver engine reports as
    polymorphic recursion: a mutually recursive pair over a non-regular type
    (one whose constructor holds the type at a different argument), a function
    calling its partner twice at growing types, growth through a pair, a
    record, a `Maybe` and a function, growth on one edge of three, growth by way of
    two variables that change places, a call at the same type beside one at a
    larger type, a larger type in a branch that never runs, in a lambda and in a
    local function, a type argument without a value, and local functions
    that call each other. Each case checks which function the report names: of
    the functions on the cycle the first by name.
  - "Closure stage limit" (`STAGE ARITY LIMIT`): two closures that each capture
    700 local polymorphic functions, within the limit when canonicalization
    counts them but holding 2,100 captured specializations each after
    monomorphization. The program is generated source of about 3,500 lines and
    is slow to compile.

Among what is not tested: the limits on how many specializations one function
may have and how large their types may be, which need a configuration that no
catalogue run sets (`Compiler.Monomorphize.SpecWatchdogTest` and
`Compiler.Monomorphize.Solver.EngineSpecWatchdogTest` test them); the checks that
run only under `mono.validate`; and, for the closure program, the source
positions in the report and that it lists both closures.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , UnionDef
        , callExpr
        , caseExpr
        , ctorExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pAnything
        , pCtor
        , pVar
        , tLambda
        , tType
        , tVar
        , varExpr
        )
import Compiler.IR.Source as Src
import Expect exposing (Expectation)
import SourceIR.Suite.Rejection
    exposing
        ( RejectedCase
        , Rejection
        , expectRejectedSuiteOf
        , expectSuiteOf
        , fromModule
        , fromSource
        , rejectedWithFragment
        )
import Test exposing (Test)


{-| Creates a group of tests, named "Monomorphization failure tests " followed
by `condStr`, with one test per group of cases (see `groups`). Each test
applies `expectFn` to the program of every case of its group in order, under
`Compiler.BulkCheck.bulkCheck`, so it passes only if every case passes, and a
failure names only the first failing case.
-}
expectSuite : (Src.Module -> Expectation) -> String -> Test
expectSuite expectFn condStr =
    Test.describe ("Monomorphization failure tests " ++ condStr)
        (List.map (\( name, cases ) -> expectSuiteOf (name ++ " " ++ condStr) cases expectFn) groups)


{-| `expectSuite` without the "Closure stage limit" group, for the checks of
the stages before monomorphization, which every program here passes, among them
type checking, PostSolve, pattern-match checking, typed optimization and the
pre-mono passes. The standard catalogue cannot hold these programs, since
monomorphization rejects them, so this suite is what brings polymorphic
recursion at growing types to those stages' checks. The closure program is left
out because it is slow to compile and adds only width.
-}
expectBeforeMonoSuite : (Src.Module -> Expectation) -> String -> Test
expectBeforeMonoSuite expectFn condStr =
    Test.describe ("Monomorphization failure tests " ++ condStr)
        (List.map (\( name, cases ) -> expectSuiteOf (name ++ " " ++ condStr) cases expectFn)
            (List.filter (\( name, _ ) -> name /= "Closure stage limit") groups)
        )


{-| `expectSuite`, giving `expectFn` the `Rejection` each case records as well.
-}
expectRejectedSuite : (Src.Module -> Rejection -> Expectation) -> String -> Test
expectRejectedSuite expectFn condStr =
    Test.describe ("Monomorphization failure tests " ++ condStr)
        (List.map (\( name, cases ) -> expectRejectedSuiteOf (name ++ " " ++ condStr) cases expectFn) groups)


{-| Every case in this module, by group, each group under the name its test
gets.
-}
groups : List ( String, List RejectedCase )
groups =
    [ ( "Polymorphic recursion", polymorphicRecursionCases )
    , ( "Closure stage limit", closureLimitCases )
    ]



-- ============================================================================
-- POLYMORPHIC RECURSION
-- ============================================================================


{-| Programs whose specializations would grow without end, which the solver
engine reports as polymorphic recursion at the default limits.
-}
polymorphicRecursionCases : List RejectedCase
polymorphicRecursionCases =
    [ fromModule "a non-regular type through a mutually recursive pair"
        (rejectedWithFragment "MONOMORPHIZATION ERROR" "polymorphic recursion cannot be monomorphized: Test.depth")
        (\() -> polyRecModule)
    , fromSource "polymorphic recursion through two calls (F7)"
        (rejectedWithFragment "MONOMORPHIZATION ERROR" "polymorphic recursion cannot be monomorphized: Test.branch")
        polyRecTwoCalls
    ]
        ++ List.map
            (\( shape, source ) ->
                fromSource ("growth through " ++ shape)
                    (rejectedWithFragment "MONOMORPHIZATION ERROR" "polymorphic recursion cannot be monomorphized: Test.back")
                    source
            )
            growingShapes
        ++ List.map
            (\( label, named, source ) ->
                fromSource label
                    (rejectedWithFragment "MONOMORPHIZATION ERROR" ("polymorphic recursion cannot be monomorphized: " ++ named))
                    source
            )
            growingCycles


{-| A module `Test` whose demands for specializations never end. As Elm, it
is:

    type Nested a
        = Nil
        | Deeper a (Nested (List a))

    depth : Nested a -> Int
    depth n =
        case n of
            Nil ->
                0

            Deeper _ rest ->
                helper rest

    helper : Nested (List a) -> Int
    helper n =
        depth n

    testValue : Int
    testValue =
        depth (Deeper 1 Nil)

`depth` at `Nested a` demands `helper` at the same `a`, which demands `depth`
at `Nested (List a)`, and so on with one more `List` each time.

-}
polyRecModule : Src.Module
polyRecModule =
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ depthDef, helperDef, testValueDef ]
        [ nestedUnion ]
        []


{-| The declaration of `Nested`, whose `Deeper` constructor holds a `Nested`
of lists of its own parameter.
-}
nestedUnion : UnionDef
nestedUnion =
    { name = "Nested"
    , args = [ "a" ]
    , ctors =
        [ { name = "Nil", args = [] }
        , { name = "Deeper", args = [ tVar "a", tType "Nested" [ tType "List" [ tVar "a" ] ] ] }
        ]
    }


{-| `depth : Nested a -> Int`, which hands the tail of a `Deeper` to `helper`.
-}
depthDef : TypedDef
depthDef =
    { name = "depth"
    , args = [ pVar "n" ]
    , tipe = tLambda (tType "Nested" [ tVar "a" ]) (tType "Int" [])
    , body =
        caseExpr (varExpr "n")
            [ ( pCtor "Nil" [], intExpr 0 )
            , ( pCtor "Deeper" [ pAnything, pVar "rest" ]
              , callExpr (varExpr "helper") [ varExpr "rest" ]
              )
            ]
    }


{-| `helper : Nested (List a) -> Int`, which calls `depth` on its argument.
-}
helperDef : TypedDef
helperDef =
    { name = "helper"
    , args = [ pVar "n" ]
    , tipe = tLambda (tType "Nested" [ tType "List" [ tVar "a" ] ]) (tType "Int" [])
    , body = callExpr (varExpr "depth") [ varExpr "n" ]
    }


{-| `testValue : Int`, which calls `depth` on `Deeper 1 Nil`.
-}
testValueDef : TypedDef
testValueDef =
    { name = "testValue"
    , args = []
    , tipe = tType "Int" []
    , body = callExpr (varExpr "depth") [ callExpr (ctorExpr "Deeper") [ intExpr 1, ctorExpr "Nil" ] ]
    }


{-| A program in which `branch : Int -> a -> Int` calls
`viaList : Int -> List a -> Int` twice in one body, at `[ x ]` and `[ [ x ] ]`,
and `viaList` calls `branch` back.

The lambda-set signature inference
(`Compiler.Monomorphize.Solver.LssInfer.applyCalleeAt`) treats the two functions
as one unit in which each has a single type. Unifying their calls here makes that
type infinite, so an inference that kept it would overflow the stack before
monomorphization could report the recursion.

-}
polyRecTwoCalls : String
polyRecTwoCalls =
    """
branch : Int -> a -> Int
branch n x =
    case n of
        0 ->
            0

        _ ->
            viaList (n - 1) [ x ] + viaList (n - 1) [ [ x ] ]


viaList : Int -> List a -> Int
viaList n xs =
    branch n xs


testValue : Int
testValue =
    branch 3 1
"""


{-| Programs whose polymorphic recursion grows the argument type through a
pair, a record, a `Maybe` and a function, each with the type growing once per
turn of a two-member cycle. Each is paired with the name of its shape.
-}
growingShapes : List ( String, String )
growingShapes =
    let
        program wrapType wrapExpr =
            """
grow : Int -> a -> Int
grow n x =
    case n of
        0 ->
            0

        _ ->
            back (n - 1) (""" ++ wrapExpr ++ """)


back : Int -> """ ++ wrapType ++ """ -> Int
back n y =
    grow n y


testValue : Int
testValue =
    grow 3 1
"""
    in
    [ ( "a pair", program "( a, a )" "( x, x )" )
    , ( "a record", program "{ v : a }" "{ v = x }" )
    , ( "a Maybe", program "Maybe a" "Just x" )
    , ( "a function", program "(Int -> a)" "\\_ -> x" )
    ]


{-| More programs whose types grow without end, each with its label and the
function that the report names.
-}
growingCycles : List ( String, String, String )
growingCycles =
    [ ( "growth on one edge of three"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + g (n - 1) x


g : Int -> a -> Int
g n x =
    h n [ x ]


h : Int -> a -> Int
h n x =
    f n x


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "growth by way of two variables that change places"
      , "Test.f"
      , """
f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ b ] a


g : Int -> a -> b -> Int
g n a b =
    f n a b


testValue : Int
testValue =
    f 3 1 2
"""
      )
    , ( "a call at the same type beside one at a larger type"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        g (n - 1) x + h (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


h : Int -> a -> Int
h n x =
    f n [ x ]


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "a larger type in a branch that never runs"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        if n > n + 1 then
            g n [ x ]

        else
            f (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "a larger type in a lambda"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + (\\y -> g (n - 1) [ y ]) x


g : Int -> a -> Int
g n x =
    f n x


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "a larger type in a local function"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        let
            same y =
                g (n - 1) y
        in
        1 + same [ x ]


g : Int -> a -> Int
g n x =
    f n x


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "a larger type argument without a value"
      , "Test.f"
      , """
type Tag a
    = Tag


tagOf : a -> Tag a
tagOf _ =
    Tag


retag : Tag a -> Tag (List a)
retag _ =
    Tag


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + g (n - 1) (retag (tagOf x))


g : Int -> a -> Int
g n y =
    f n y


testValue : Int
testValue =
    f 3 1
"""
      )
    , ( "two cycles that grow"
      , "Test.f"
      , """
f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        g (n - 1) [ x ] + p (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


p : Int -> a -> Int
p n x =
    if n <= 0 then
        0

    else
        1 + q (n - 1) (Just x)


q : Int -> a -> Int
q n x =
    p n x


testValue : Int
testValue =
    f 3 1 + p 3 'c'
"""
      )
    , ( "local functions that call each other"
      , "the local function ev in Test.use"
      , """
use : Int -> Int
use k =
    let
        ev : Int -> a -> Int
        ev n x =
            if n <= 0 then
                0

            else
                1 + od (n - 1) ( x, x )

        od : Int -> a -> Int
        od n x =
            if n <= 0 then
                0

            else
                1 + ev (n - 1) x
    in
    ev k 1


testValue : Int
testValue =
    use 3
"""
      )
    ]



-- ============================================================================
-- CLOSURE STAGE LIMIT
-- ============================================================================


{-| The one case whose closures become wider than the runtime's stage limit
only after specialization.
-}
closureLimitCases : List RejectedCase
closureLimitCases =
    [ fromSource "a closure over the limit after specialization"
        (rejectedWithFragment "STAGE ARITY LIMIT" "a closure has 2101 parameters and captured variables after specialization; Eco supports at most 2047 (HEAP_078)")
        (closureLimitSource 700)
    ]


{-| A program whose `testValue` binds `count` local identity functions `f1` …
`f(count)`, each generalized, and a lambda that calls every one of them at
`Int`, `String` and `Float`, in one list it sums; a second lambda, `direct`,
does the same. The two differ in where the position in their report comes from
(`Compiler.Monomorphize.ValidateLimits`). The first lambda's body is a `let`,
which carries no source region of its own, so its report takes the region of
the first sub-expression that has one; the second's body is the call itself,
whose region is used directly. Canonicalization counts one capture per local,
which for 700 is within `Compiler.IR.Runtime.HeapLimits.maxStageArity` (2047);
after specialization each local is three captured specializations, so each
closure holds 2,100 captures plus its parameter.
-}
closureLimitSource : Int -> String
closureLimitSource count =
    let
        names =
            List.map (\i -> "f" ++ String.fromInt i) (List.range 1 count)

        defs =
            String.concat (List.map (\n -> "        " ++ n ++ " x =\n            x\n\n") names)

        uses =
            String.join "\n                    , " (List.map (\n -> "use (" ++ n ++ " 1) (" ++ n ++ " \"s\") (" ++ n ++ " 1.5)") names)
    in
    """
use : Int -> String -> Float -> Int
use a _ _ =
    a


testValue : Int
testValue =
    let
"""
        ++ defs
        ++ """        run =
            \\y ->
                let
                    z =
                        y + 1
                in
                List.foldl (+)
                    z
                    [ """
        ++ uses
        ++ """
                    ]

        direct =
            \\y ->
                List.foldl (+)
                    y
                    [ """
        ++ uses
        ++ """
                    ]
    in
    run 0 + direct 0
"""
