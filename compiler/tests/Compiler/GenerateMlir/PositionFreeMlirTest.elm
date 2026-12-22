module Compiler.GenerateMlir.PositionFreeMlirTest exposing (suite)

{-| No source position reaches the MLIR the compiler emits (step N7 of
plans/incremental-front-end-01-stable-names.md; NAME\_002). The stable
monomorphization keys (`Compiler.IR.Typed.BodyHash`,
`Compiler.Monomorphize.Solver.MonoKeys`) leave positions out because of this;
if a position ever reaches emitted code, this test fails and the keys must
take positions back in.

A program is compiled with `TestPipeline.runToMlir` from its text, and again
from the same text with comment and blank lines inserted below its header and
every indented line indented four more columns, so that every region after the
header moves in row and column. The test requires the two MLIR outputs to be
equal, character for character.

The program uses what carries a region through monomorphization: calls of
globals and kernels, list and tuple literals, record update and access, an
accessor function, lambdas (one capturing), a case and a let-bound function.

-}

import Compiler.Elm.Package as Pkg
import Compiler.Parse.Module as Parse
import Expect exposing (Expectation)
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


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


compile : String -> Result String String
compile text =
    case Parse.fromByteString (Parse.Package Pkg.core) text of
        Err _ ->
            Err "fixture does not parse"

        Ok srcModule ->
            Pipeline.runToMlir srcModule
                |> Result.map .mlirOutput
                |> Result.mapError (\e -> "fixture does not compile: " ++ e)


{-| The first line where `a` and `b` differ, from each.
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


{-| `text` with comment and blank lines inserted after its first line and every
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
