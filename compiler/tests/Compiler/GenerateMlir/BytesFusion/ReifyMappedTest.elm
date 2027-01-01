module Compiler.GenerateMlir.BytesFusion.ReifyMappedTest exposing (suite)

{-| Tests for what `Compiler.GenerateMlir.BytesFusion.Reify` makes of `E.sequence (List.map f items)`, when the function's parameter has
the name of a variable around the call.

Elm does not allow that in a program, but inlining leads to it. If the parameter is taken for the outer variable, every item is encoded
as that one value.

Each fixture is reified twice: with nothing around it, and with its parameter's name bound to an encoder of one byte. The result must
be the same. The fixtures are:

  - a function that returns its parameter, an encoder, which has no width known in advance, so nothing can be made of it;
  - a function that writes its parameter as a byte, of which a loop is made.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BytesFusion.Reify as Reify
import Compiler.GenerateMlir.BytesFusion.Scope as Scope exposing (Scope)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.Parse.Module as Parse
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The two fixtures of the module docstring.
-}
suite : Test
suite =
    Test.describe "a mapped function whose parameter has the name of a variable around it"
        [ sameWithOuter "it returns its parameter" "List E.Encoder" "\\p -> p" False
        , sameWithOuter "it writes its parameter" "List Int" "\\p -> E.unsignedInt8 p" True
        ]


{-| The test for a function `mapped` over items of type `itemsType`. `fused` says whether anything is to be made of it.
-}
sameWithOuter : String -> String -> String -> Bool -> Test
sameWithOuter name itemsType mapped fused =
    Test.test name <|
        \_ ->
            case Parse.fromByteString (Parse.Package Pkg.core) (program itemsType mapped) of
                Err _ ->
                    Expect.fail "the fixture does not parse"

                Ok srcModule ->
                    case Pipeline.runToGlobalOpt srcModule of
                        Err e ->
                            Expect.fail ("the fixture does not compile: " ++ e)

                        Ok { optimizedMonoGraph } ->
                            let
                                (Mono.MonoGraph g) =
                                    optimizedMonoGraph

                                reify : Scope -> Mono.MonoExpr -> Maybe (List Reify.EncoderNode)
                                reify =
                                    Reify.reifyEncoderWith
                                        (Reads.fromAll (Reads.everything 0) "body" Array.empty)
                                        (Reads.fromAll (Reads.everything 0) "global" (Registry.globals g.registry))
                            in
                            case ( callsOf "sequence" g, callsOf "unsignedInt8" g ) of
                                ( [ sequence ], byte :: _ ) ->
                                    Expect.all
                                        [ \plain -> reify (Scope.bindLet "p" byte Scope.empty) sequence |> Expect.equal plain
                                        , \plain -> plain /= Nothing |> Expect.equal fused
                                        ]
                                        (reify Scope.empty sequence)

                                ( sequences, bytes ) ->
                                    Expect.fail ("the fixture has " ++ String.fromInt (List.length sequences) ++ " calls of sequence and " ++ String.fromInt (List.length bytes) ++ " of unsignedInt8")


program : String -> String -> String
program itemsType mapped =
    """module Test exposing (..)

import Basics exposing (..)
import List
import Bytes exposing (Bytes)
import Bytes.Encode as E


other : Int -> E.Encoder
other n =
    E.unsignedInt8 (n * n)


testValue : """ ++ itemsType ++ """ -> ( E.Encoder, E.Encoder )
testValue items =
    ( other 7, E.sequence (List.map (""" ++ mapped ++ """) items) )
"""


{-| Returns the calls of a function of `Bytes.Encode` in the graph.
-}
callsOf : String -> { g | registry : Mono.SpecializationRegistry, nodes : Array.Array (Maybe Mono.MonoNode) } -> List Mono.MonoExpr
callsOf function g =
    let
        isCall : Mono.MonoExpr -> Bool
        isCall expr =
            case expr of
                Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ _ _ ->
                    case Registry.lookupSpecKey specId g.registry of
                        Just ( Mono.Global (ModuleName.Canonical pkg modName) name, _ ) ->
                            pkg == Pkg.bytes && modName == "Bytes.Encode" && name == function

                        _ ->
                            False

                _ ->
                    False

        inExpr : Mono.MonoExpr -> List Mono.MonoExpr
        inExpr =
            MonoTraverse.foldExpr
                (\e acc ->
                    if isCall e then
                        e :: acc

                    else
                        acc
                )
                []
    in
    Array.toList g.nodes
        |> List.concatMap
            (\node ->
                case node of
                    Just (Mono.MonoDefine e _) ->
                        inExpr e

                    Just (Mono.MonoTailFunc _ e _) ->
                        inExpr e

                    _ ->
                        []
            )
