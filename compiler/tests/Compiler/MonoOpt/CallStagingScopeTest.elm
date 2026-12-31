module Compiler.MonoOpt.CallStagingScopeTest exposing (suite)

{-| `Compiler.MonoOpt.CallStaging` keeps what it knows of the locals in scope by their names: that a local function takes two arguments, say.
The inliner keeps the names of a lambda's parameters, so a function that is inlined can bring a parameter with the name of a local
function that is in scope there. A call of the parameter must not be stamped with what is known of the local function; if it is, the
program makes a partial application where it should make a call.

In the fixture the parameter `f` is called with one argument, and the local function `f` around it takes two. The test
establishes that no call of a one-argument function by the name `f` counts on two arguments.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Parse.Module as Parse
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The fixture of the module docstring.
-}
suite : Test
suite =
    Test.describe "a parameter named like a local function around it"
        [ countsOwnArguments "lambda parameter"
            """
applyAll : (List Int -> List Int) -> List (Int -> Int) -> List Int
applyAll g functions =
    g (List.map (\\f -> f 1) functions)


testValue : Int -> List Int -> List Int
testValue v items =
    let
        f a b =
            a * v + b
    in
    if v > 9 then
        f v v :: testValue (v - 5) items

    else
        f 3 4 :: f 5 6 :: applyAll (\\list -> v :: list) [ \\p -> p + v, \\p -> p - v ]
"""
        ]


countsOwnArguments : String -> String -> Test
countsOwnArguments name source =
    Test.test name <|
        \_ ->
            case Parse.fromByteString (Parse.Package Pkg.core) ("module Test exposing (..)\n\nimport Basics exposing (..)\nimport List exposing ((::))\n\n" ++ source) of
                Err _ ->
                    Expect.fail "the fixture does not parse"

                Ok srcModule ->
                    case Pipeline.runToGlobalOpt srcModule of
                        Err e ->
                            Expect.fail ("the fixture does not compile: " ++ e)

                        Ok { optimizedMonoGraph } ->
                            case callsOfF optimizedMonoGraph of
                                [] ->
                                    Expect.fail "the fixture has no call of a one-argument f any more"

                                calls ->
                                    Expect.equal [] (List.filter (\remaining -> remaining > 1) calls)


{-| Returns, for each call of a local `f` that takes one argument, how many arguments the call counts on.
-}
callsOfF : Mono.MonoGraph -> List Int
callsOfF (Mono.MonoGraph g) =
    let
        calls : Mono.MonoExpr -> List Int
        calls =
            Traverse.foldExpr
                (\e acc ->
                    case e of
                        Mono.MonoCall _ (Mono.MonoVarLocal "f" t) _ _ info ->
                            if List.length (Tuple.first (Mono.decomposeFunctionType t)) == 1 then
                                info.initialRemaining :: acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
    in
    Array.toList g.nodes
        |> List.concatMap
            (\node ->
                case node of
                    Just (Mono.MonoDefine e _) ->
                        calls e

                    Just (Mono.MonoTailFunc _ e _) ->
                        calls e

                    _ ->
                        []
            )
