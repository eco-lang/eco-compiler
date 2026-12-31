module Compiler.MonoOpt.InlineSimplifySiblingLetsTest exposing (suite)

{-| `Compiler.MonoOpt.InlineSimplify` splits `f = (let n = e in \x -> b)` into `n = e` and `f = \x -> b`, which moves `n` into
the chain of `let`s that `f` stands in. Another definition of that chain can have an `n` of its own. If both keep
the name, one function reads the other's value and the program computes a wrong number.

Each fixture has two functions, `f` and `g`, that each have such an inner `n`, or a function `f` with one and another `n` inside a branch
of a `case`: in the definition before `f`, in the one after it, or in the expression that the chain ends with. The tests
establish that no name is bound twice in one node of the result.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Parse.Module as Parse
import Expect
import Set
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The fixtures of the module docstring.
-}
suite : Test
suite =
    Test.describe "lets side by side that bind one name"
        [ bindsOnce "two functions"
            """
testValue : Int -> Int -> Int
testValue k m =
    let
        f =
            let
                n =
                    k * 2 + m
            in
            \\x -> x * n + n

        g =
            let
                n =
                    k * 3 + m
            in
            \\x -> x * n - n
    in
    f (g m) + f k + g (f k) + g m
"""
        , bindsOnce "a function used under another variable of the name"
            """
testValue : Int -> Int
testValue k =
    let
        f =
            let
                n =
                    k * 2
            in
            \\x -> x + n

        r =
            let
                n =
                    k * 100
            in
            f n + n
    in
    r
"""
        , bindsOnce "another variable in the definition before"
            """
testValue : Int -> Int
testValue k =
    let
        r =
            case k of
                0 ->
                    1

                _ ->
                    let
                        n =
                            k * 100
                    in
                    n * n + n

        f =
            let
                n =
                    k * r
            in
            \\x -> x * n + n + r
    in
    f k + f (k + 1) + r
"""
        , bindsOnce "another variable in the expression at the end"
            """
testValue : Int -> Int
testValue k =
    let
        f =
            let
                n =
                    k * 2
            in
            \\x -> x * n + n
    in
    case k of
        0 ->
            f 1

        _ ->
            let
                n =
                    k * 100
            in
            f n * n + n
"""
        ]


bindsOnce : String -> String -> Test
bindsOnce name source =
    Test.test name <|
        \_ ->
            case Parse.fromByteString (Parse.Package Pkg.core) ("module Test exposing (..)\n\nimport Basics exposing (..)\n\n" ++ source) of
                Err _ ->
                    Expect.fail "the fixture does not parse"

                Ok srcModule ->
                    case Pipeline.runToGlobalOpt srcModule of
                        Err e ->
                            Expect.fail ("the fixture does not compile: " ++ e)

                        Ok { optimizedMonoGraph } ->
                            Expect.equal [] (repeated optimizedMonoGraph)


{-| Returns the names that some node of the graph binds twice with `let`.
-}
repeated : Mono.MonoGraph -> List String
repeated (Mono.MonoGraph g) =
    let
        letNames : Mono.MonoExpr -> List String
        letNames =
            Traverse.foldExpr
                (\e acc ->
                    case e of
                        Mono.MonoLet (Mono.MonoDef name _) _ _ ->
                            name :: acc

                        Mono.MonoLet (Mono.MonoTailDef name _ _) _ _ ->
                            name :: acc

                        _ ->
                            acc
                )
                []

        twice : List String -> List String
        twice names =
            List.foldl
                (\n ( seen, acc ) ->
                    if Set.member n seen then
                        ( seen, n :: acc )

                    else
                        ( Set.insert n seen, acc )
                )
                ( Set.empty, [] )
                names
                |> Tuple.second
    in
    Array.toList g.nodes
        |> List.concatMap
            (\node ->
                case node of
                    Just (Mono.MonoDefine e _) ->
                        twice (letNames e)

                    Just (Mono.MonoTailFunc _ e _) ->
                        twice (letNames e)

                    _ ->
                        []
            )
