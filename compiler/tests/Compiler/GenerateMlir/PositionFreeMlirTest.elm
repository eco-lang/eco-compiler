module Compiler.GenerateMlir.PositionFreeMlirTest exposing (suite)

{-| The hashes by which the compiler recognises a definition or a specialization
from an earlier build (`Compiler.IR.Typed.BodyHash`,
`Compiler.Monomorphize.Solver.MonoKeys`) leave out source positions. That is right only
if a position does not affect the emitted code. If one did, a definition that had only
moved would be taken for unchanged although its code was different. This test looks for
such a position in the MLIR of one program. If emitted code is ever meant to hold a
position, the hashes must take positions in.

It compiles the program with `TestLogic.TestPipeline.runToMlir`, and then again with
comment and blank lines inserted below the module's first line and each indented line
indented four more columns. The definitions therefore move down, and what is on their
indented lines also moves right. The two MLIR texts must be equal and not empty.

The program is meant to use the forms that carry a position through monomorphization.
It has calls of its own functions and of library functions, operators, list and tuple
literals, record update and access, an accessor function, lambdas (one with a capture),
a `case` and a local function.

Among what is not tested: `Debug` functions, ports, and programs of more than one
module.

-}

import Compiler.Elm.Package as Pkg
import Compiler.Parse.Module as Parse
import Expect exposing (Expectation)
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The one test: the program and its moved copy give the same MLIR text.
-}
suite : Test
suite =
    Test.test "moving every definition of a module leaves its MLIR unchanged" <|
        \_ ->
            case ( compile source, compile (shiftPositions source) ) of
                ( Ok a, Ok b ) ->
                    Expect.all
                        [ \_ -> String.isEmpty a |> Expect.equal False
                        , \_ ->
                            if a == b then
                                Expect.pass

                            else
                                Expect.fail ("the MLIR differs after the edit:\n" ++ firstDifference a b)
                        ]
                        ()

                ( Err e, _ ) ->
                    Expect.fail e

                ( _, Err e ) ->
                    Expect.fail e


{-| Returns the MLIR text of the module `text`, parsed as a module of elm/core, or a
message saying whether it failed to parse or to compile.
-}
compile : String -> Result String String
compile text =
    case Parse.fromByteString (Parse.Package Pkg.core) text of
        Err _ ->
            Err "fixture does not parse"

        Ok srcModule ->
            Pipeline.runToMlir srcModule
                |> Result.map .mlirOutput
                |> Result.mapError (\e -> "fixture does not compile: " ++ e)


{-| Returns the first line at which `a` and `b` differ, as it is in each, or `(none)`.
-}
firstDifference : String -> String -> String
firstDifference a b =
    let
        go xs ys =
            case ( xs, ys ) of
                ( x :: xr, y :: yr ) ->
                    if x == y then
                        go xr yr

                    else
                        "- " ++ x ++ "\n+ " ++ y

                ( x :: _, [] ) ->
                    "- " ++ x

                ( [], y :: _ ) ->
                    "+ " ++ y

                ( [], [] ) ->
                    "(none)"
    in
    go (String.lines a) (String.lines b)


{-| Returns `text` with comment and blank lines inserted after its first line and every
indented line indented four more columns.
-}
shiftPositions : String -> String
shiftPositions text =
    case String.lines text of
        header :: rest ->
            String.join "\n"
                (header
                    :: "-- An edit above every definition."
                    :: ""
                    :: "{- It moves them all. -}"
                    :: ""
                    :: List.map
                        (\line ->
                            if String.startsWith " " line then
                                "    " ++ line

                            else
                                line
                        )
                        rest
                )

        [] ->
            text


{-| The program under test, a module with no `Debug` calls and no ports.
-}
source : String
source =
    """module Test exposing (..)

import Basics exposing (..)
import List
import Maybe exposing (Maybe(..))


type alias Point =
    { x : Int, y : Int }


move : Int -> Point -> Point
move d p =
    { p | x = p.x + d }


scale : Int -> List Int -> List Int
scale k xs =
    List.map (\\x -> x * k) xs


pick : Maybe Int -> Int
pick m =
    case m of
        Just n ->
            n

        Nothing ->
            0


pair : Int -> ( Int, Int )
pair n =
    let
        f a =
            a + n
    in
    ( f 1, f 2 )


testValue : Int
testValue =
    let
        p =
            move 3 { x = 1, y = 2 }

        ( a, b ) =
            pair p.x
    in
    List.length (scale a [ 1, 2, b ]) + pick (Just p.y) + List.foldl (+) 0 (List.map .x [ p ]) + List.foldl (\\q acc -> acc + q * 2) 0 [ a, b ]
"""
