module Compiler.Monomorphize.Solver.LssTailCallArgFlowTest exposing (suite)

{-| Checks that a function passed by a self tail call joins the lambda set of
the loop parameter it is passed into (plans/eco-0.3.0-elm-exp-issue-fixes.md
F1).

Each fixture is a tail-recursive global whose function parameter `cont` is
`identity` on entry, from `testValue`, and is replaced by another function at
each tail call. With lambda-set specialization (LSS) on, the parameter's set in
every specialization of the global must therefore name more than `identity`:
the solver once read the parameter's type from the loop's demand before
translating the body, so a function only a tail call passes was missing from
it, the parameter kept the singleton set of `identity`, and every call through
it was made a direct call of `identity`. The compiler's own type checker
(`Compiler.Type.Solve.solveGo`, whose continuation is such a parameter)
skipped its occurs checks when compiled that way.

The fixtures pass, in the tail call: an annotated `let`-bound composition (a
partial application of `>>`), an annotated `let`-bound lambda, an annotated
`let`-bound `if` choosing between two functions, and the loop's other function
parameter. A test passes when the parameter's annotation in every registry row
of the loop is not a singleton set (`LSet [ _ ]`); an empty registry for the
loop fails as a broken fixture.

E2E: test/elm/src/TailCallFunctionArgLambdaSetTest.elm runs the same shapes
natively.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Expect
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The four fixtures the module docstring lists.
-}
suite : Test
suite =
    Test.describe "LSS: a self tail call's function argument joins the loop parameter's set"
        [ Test.test "an annotated let-bound composition" <|
            \() -> expectNotSingleton "go" [ 1 ] (loop "(\\n -> n + x) >> cont")
        , Test.test "an annotated let-bound lambda" <|
            \() -> expectNotSingleton "go" [ 1 ] (loop "\\n -> cont (n + x)")
        , Test.test "an annotated let-bound if choosing a function" <|
            \() -> expectNotSingleton "go" [ 1 ] (loop "if x > 1 then (\\n -> cont (n + x)) else cont")
        , Test.test "the loop's other function parameter" <|
            \() -> expectNotSingleton "swap" [ 1, 2 ] swapSource
        ]


{-| A loop over a list whose `let` binds `newCont : Int -> Int` to `rhs` and
tail-calls itself with it.
-}
loop : String -> String
loop rhs =
    """module Test exposing (..)

import Basics exposing (..)
import List exposing (..)

identity : a -> a
identity x = x

go : List Int -> (Int -> Int) -> Int -> Int
go xs cont acc =
    case xs of
        [] ->
            cont acc

        x :: rest ->
            let
                newCont : Int -> Int
                newCont =
                    """ ++ rhs ++ """
            in
            go rest newCont acc

testValue : Int
testValue =
    go [ 1, 2, 3 ] identity 0
"""


{-| A loop that swaps its two function parameters at each tail call.
-}
swapSource : String
swapSource =
    """module Test exposing (..)

import Basics exposing (..)

identity : a -> a
identity x = x

swap : Int -> (Int -> Int) -> (Int -> Int) -> Int -> Int
swap n f g acc =
    if n <= 0 then
        f acc

    else
        swap (n - 1) g f (acc + 1)

testValue : Int
testValue =
    swap 1 identity (\\n -> n + 100) 0
"""


{-| Passes when, in every registry row of the global `name`, the parameters at
`indices` have head arrows whose annotations are not singleton sets.
-}
expectNotSingleton : String -> List Int -> String -> Expect.Expectation
expectNotSingleton name indices src =
    case Parse.fromByteString (Parse.Package Pkg.core) src of
        Err _ ->
            Expect.fail "fixture does not parse"

        Ok m ->
            case run m of
                Err e ->
                    Expect.fail ("fixture does not compile: " ++ e)

                Ok graph ->
                    case paramAnnos name indices graph of
                        [] ->
                            Expect.fail ("fixture broken: no specialization of " ++ name ++ " among " ++ registryNames graph)

                        annos ->
                            if List.any isSingleton annos then
                                Expect.fail (name ++ "'s function parameters have a singleton lambda set: " ++ String.join "; " (List.map annoToString annos))

                            else
                                Expect.pass


{-| Compiles a fixture with the solver engine, LSS on and default
specialization limits, to the monomorphized graph.
-}
run : Src.Module -> Result String Mono.MonoGraph
run srcModule =
    let
        defaults =
            Config.defaultLss
    in
    Pipeline.runSolverMonoWithLimits Config.defaultLimits { defaults | enabled = True } srcModule


{-| The head annotations of the parameters at `indices` of every registry row
whose global is named `name` (matched by name alone).
-}
paramAnnos : String -> List Int -> Mono.MonoGraph -> List Mono.LambdaSetAnno
paramAnnos name indices (Mono.MonoGraph g) =
    Array.foldl
        (\entry acc ->
            case entry of
                Just ( Mono.Global _ n, (Mono.MFunction _ _ _) as t ) ->
                    if n == name then
                        let
                            params =
                                flatParams t
                        in
                        List.filterMap (\i -> List.head (List.drop i params) |> Maybe.map Mono.headAnno) indices ++ acc

                    else
                        acc

                _ ->
                    acc
        )
        []
        g.registry.reverseMapping


{-| The parameter types of a function type, its result's own parameters
included (a curried type's arrows, flattened).
-}
flatParams : Mono.MonoType -> List Mono.MonoType
flatParams t =
    case t of
        Mono.MFunction _ params result ->
            List.map Hash.value params ++ flatParams (Hash.value result)

        _ ->
            []


{-| Tells whether an annotation is a set of exactly one member.
-}
isSingleton : Mono.LambdaSetAnno -> Bool
isSingleton anno =
    case anno of
        Mono.LSet [ _ ] ->
            True

        _ ->
            False


{-| An annotation as the failure message shows it.
-}
annoToString : Mono.LambdaSetAnno -> String
annoToString anno =
    case anno of
        Mono.LTop k ->
            "top " ++ String.fromInt k

        Mono.LVar v ->
            "var " ++ String.fromInt v

        Mono.LSet ms ->
            "set [" ++ String.join "," (List.map String.fromInt ms) ++ "]"

        Mono.LPartial ms ->
            "partial [" ++ String.join "," (List.map String.fromInt ms) ++ "]"


{-| Every registry row's global name and type, for a broken fixture's message.
-}
registryNames : Mono.MonoGraph -> String
registryNames (Mono.MonoGraph g) =
    Array.foldl
        (\entry acc ->
            case entry of
                Just ( Mono.Global _ n, t ) ->
                    (n ++ " : " ++ Mono.monoTypeToDebugString t) :: acc

                _ ->
                    acc
        )
        []
        g.registry.reverseMapping
        |> String.join "; "
