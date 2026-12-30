module Compiler.Monomorphize.Solver.LssTailCallArgFlowTest exposing (suite)

{-| Checks that the lambda set of a loop's function parameter allows for the functions that the
loop's own tail calls pass into it. Without these tests such a parameter could keep a set naming
only the function the loop was entered with, and the program would silently compute the wrong
answer.

Under lambda-set specialization (LSS) each arrow of a `MonoType` carries a
`Compiler.IR.Mono.LambdaSetAnno`, which says which functions can be the value there. A _singleton_,
an `LSet` of one member, lets a call through the arrow become a direct call of that member. The
types of a loop's parameters are read from the loop's demand before its body is translated, so a
function that only a tail call passes is not in them by itself.
`Compiler.Monomorphize.Solver.Translate.poisonTailCallChangedParams` therefore makes such a
parameter's sets unknown (`LTop`) first. If a parameter kept the singleton of its entry value, the
calls through it could all go to that function, and the functions passed by the tail calls would
never run. The compiler has such a loop itself: `Compiler.Type.Solve.solveGo` carries its occurs
checks in a continuation parameter, and a compiler built with that fault skips them.

Each fixture is a module with a tail-recursive global that `testValue` calls. It is parsed from
source text and monomorphized by the solver engine with LSS on.

  - In the first three tests the loop is `go`, whose parameter `cont` is `identity` on entry. Its
    tail call passes `newCont`, an annotated `let`-bound value: a composition (a partial
    application of `>>`), a lambda, or an `if` choosing between two functions.
  - In the fourth the loop is `swap`, entered with `identity` and a lambda, whose tail call passes
    each of its two function parameters in the other's place.

A test passes when no annotation read for those parameters, across the loop's specializations in
the registry, is a singleton. It fails as a broken fixture when there is no annotation to read.

`test/elm/src/TailCallFunctionArgLambdaSetTest.elm` runs these four shapes, among others, as a
program and checks what it prints.

Among what is not tested: that the parameter's set is `LTop`, since any annotation but a singleton
passes; that a parameter every tail call passes on unchanged keeps its set; and a loop that is
itself `let`-bound, which that program covers.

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


{-| The four tests the module docstring lists.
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


{-| Builds the source of a module whose loop `go` binds `newCont : Int -> Int` to the expression
`rhs` at each step and passes it to itself as `cont`. `rhs` can use `x`, the current list element,
and `cont`.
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


{-| The source of a module whose loop `swap` exchanges its two function parameters at each tail
call.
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


{-| Compiles the module source `src` and passes when none of the annotations `paramAnnos` reads for
the parameters of `name` at `indices` is a singleton. Fails when it reads none, or when `src` does
not parse or compile.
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


{-| Monomorphizes a fixture with the solver engine, after the pre-monomorphization passes, with LSS
on and the default specialization limits. An `Err` carries the pipeline's message.
-}
run : Src.Module -> Result String Mono.MonoGraph
run srcModule =
    let
        defaults =
            Config.defaultLss
    in
    Pipeline.runSolverMonoWithLimits Config.defaultLimits { defaults | enabled = True } srcModule


{-| Returns the head annotations of the parameters at `indices`, counted from 0, of each
function-typed specialization in the registry whose global is named `name`, whatever its module.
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


{-| Returns the parameter types of a function type followed by those of the function it returns, and
so on, and `[]` for a type that is not a function.
-}
flatParams : Mono.MonoType -> List Mono.MonoType
flatParams t =
    case t of
        Mono.MFunction _ params result ->
            List.map Hash.value params ++ flatParams (Hash.value result)

        _ ->
            []


{-| Tells whether an annotation is an `LSet` of exactly one member. An `LPartial` of one member does
not count, because other functions may reach its arrow too.
-}
isSingleton : Mono.LambdaSetAnno -> Bool
isSingleton anno =
    case anno of
        Mono.LSet [ _ ] ->
            True

        _ ->
            False


{-| Renders an annotation for a failure message: its form, with the provenance code of an `LTop`,
the number of an `LVar`, or the member ids of an `LSet` or `LPartial`.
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


{-| Renders the name and type of each global's specialization in the registry, for the message of a
broken fixture.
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
