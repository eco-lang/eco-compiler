module Compiler.Monomorphize.Solver.LetNumberCopiesTest exposing (suite)

{-| Tests how many copies the solver engine makes of a `let`-bound value of integer literals, whose
type its uses decide. A copy more than is needed goes unnoticed in most programs, since the results
are the same, but the value is then computed again, with any `Debug.log` in it.

Each function of the fixture builds a pair or a constructor's value and uses it in a `case`:

  - `atFloat` and `builtAtFloat` need it at `Float` only, and `atInt` at `Int` only. There is one copy.
  - `atBoth` needs it at `Int` and at `Float`. There are two.
  - `unused` does not use it. There is one, since the value is still computed.

A copy is counted where a `let` binds a name that starts with `value`.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.Parse.Module as Parse
import Dict exposing (Dict)
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The program with the five functions.
-}
source : String
source =
    """module Test exposing (..)

import Basics exposing (..)


type NumBox number
    = Lone number
    | Pair number number


atFloat : Float -> Float
atFloat x =
    let
        value =
            ( 3, 4 )
    in
    case value of
        ( a, b ) ->
            a * x + b * x


builtAtFloat : Float -> Float
builtAtFloat x =
    let
        value =
            Pair 30 40
    in
    case value of
        Lone n ->
            n * x

        Pair a b ->
            a * x + b * x


atInt : Int -> Int
atInt x =
    let
        value =
            ( 3, 4 )
    in
    case value of
        ( a, b ) ->
            a * x + b * x


atBoth : Int -> Float -> Float
atBoth i x =
    let
        value =
            ( 3, 4 )
    in
    case value of
        ( a, b ) ->
            case value of
                ( c, d ) ->
                    a * x + b * x + toFloat (c * i + d * i)


unused : Int -> Int
unused x =
    let
        value =
            ( 3, 4 )
    in
    x


testValue : ( Float, Float, ( Int, Float, Int ) )
testValue =
    ( atFloat 1.5, builtAtFloat 2.5, ( atInt 2, atBoth 2 1.5, unused 2 ) )
"""


{-| Returns, for each function of the graph that is a closure, how many `let`s in it bind a name that
starts with `value`.
-}
copies : Mono.MonoGraph -> Dict String Int
copies (Mono.MonoGraph g) =
    let
        count sub acc =
            case sub of
                Mono.MonoLet (Mono.MonoDef name _) _ _ ->
                    if String.startsWith "value" name then
                        acc + 1

                    else
                        acc

                _ ->
                    acc
    in
    Array.toList g.nodes
        |> List.indexedMap
            (\specId maybeNode ->
                case ( maybeNode, Array.get specId g.registry.reverseMapping |> Maybe.andThen identity ) of
                    ( Just (Mono.MonoDefine (Mono.MonoClosure _ body _) _), Just ( Mono.Global _ name, _ ) ) ->
                        Just ( name, MonoTraverse.foldExpr count 0 body )

                    _ ->
                        Nothing
            )
        |> List.filterMap identity
        |> Dict.fromList


{-| One test, for the solver engine.
-}
suite : Test
suite =
    Test.test "a let-bound value of integer literals has one copy for each type it is needed at" <|
        \_ ->
            case Parse.fromByteString (Parse.Package Pkg.core) source of
                Err _ ->
                    Expect.fail "fixture does not parse"

                Ok m ->
                    case Pipeline.runToMono m of
                        Err e ->
                            Expect.fail ("fixture does not compile: " ++ e)

                        Ok { monoGraph } ->
                            copies monoGraph
                                |> Expect.equal
                                    (Dict.fromList [ ( "atBoth", 2 ), ( "atFloat", 1 ), ( "atInt", 1 ), ( "builtAtFloat", 1 ), ( "unused", 1 ) ])
