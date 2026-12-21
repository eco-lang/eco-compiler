module Compiler.IR.Typed.LambdaHoldersTest exposing (suite)

{-| Tests `Compiler.IR.Typed.FreeLocals.lambdaHolders`, the table that names
each source lambda by its holder global and its pre-order ordinal there, which
the stable spec symbols of NAME\_001 write a lambda member with instead of its
run-wide source-lambda id (`Compiler.Monomorphize.Solver.MemberNames`).

The fixtures are two modules given their ids by `TestPipeline.runToAssigned`:

    f = \x -> \y -> [ x, y ]
    testValue = f 1 2

and the same with `a = \z -> z` added. `a` sorts before `f`, so its lambda takes
source-lambda ids before `f`'s, and every id of `f` moves.

What the tests establish:

  - "every lambda has one name, and no two share one": the table has exactly
    the ids of `FreeLocals.lambdaTable`, and its names are distinct.
  - "the same program gives the same table": two runs agree.
  - "adding a function keeps the other lambdas' names": the names of `f`'s
    lambdas (`…Test.f#<k>`) are the same in both modules, although their ids
    differ.

-}

import Compiler.AST.SourceBuilder exposing (callExpr, intExpr, lambdaExpr, listExpr, makeModuleWithDefs, pVar, varExpr)
import Compiler.IR.Source as Src
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.PreMono.EntryPrep as EntryPrep
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


suite : Test
suite =
    describe "Compiler.IR.Typed.FreeLocals.lambdaHolders"
        [ test "every lambda has one name, and no two share one" <|
            \_ ->
                case Pipeline.runToAssigned programA of
                    Ok assigned ->
                        let
                            (TOpt.GlobalGraph nodes _ _ _) =
                                assigned.graph

                            holders =
                                FreeLocals.lambdaHolders nodes
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual 0 (Dict.size holders)
                            , \_ -> Expect.equal (Dict.keys (FreeLocals.lambdaTable nodes)) (Dict.keys holders)
                            , \_ -> Expect.equal (Dict.size holders) (Set.size (Set.fromList (Dict.values holders)))
                            ]
                            ()

                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)
        , test "the same program gives the same table" <|
            \_ ->
                Expect.equal (Result.map holdersOf (Pipeline.runToAssigned programA)) (Result.map holdersOf (Pipeline.runToAssigned programA))
        , test "adding a function keeps the other lambdas' names" <|
            \_ ->
                case ( Pipeline.runToAssigned programA, Pipeline.runToAssigned programB ) of
                    ( Ok a, Ok b ) ->
                        let
                            fNames h =
                                Dict.values h |> List.filter (String.contains "Test.f#") |> List.sort
                        in
                        Expect.all
                            [ \_ -> Expect.notEqual [] (fNames (holdersOf a))
                            , \_ -> Expect.equal (fNames (holdersOf a)) (fNames (holdersOf b))
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first module failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second module failed: " ++ msg)
        ]


holdersOf : EntryPrep.Assigned -> Dict.Dict Int String
holdersOf assigned =
    let
        (TOpt.GlobalGraph nodes _ _ _) =
            assigned.graph
    in
    FreeLocals.lambdaHolders nodes


f : ( String, List Src.Pattern, Src.Expr )
f =
    ( "f", [], lambdaExpr [ pVar "x" ] (lambdaExpr [ pVar "y" ] (listExpr [ varExpr "x", varExpr "y" ])) )


testValue : ( String, List Src.Pattern, Src.Expr )
testValue =
    ( "testValue", [], callExpr (varExpr "f") [ intExpr 1, intExpr 2 ] )


programA : Src.Module
programA =
    makeModuleWithDefs "Test" [ f, testValue ]


programB : Src.Module
programB =
    makeModuleWithDefs "Test" [ ( "a", [], lambdaExpr [ pVar "z" ] (varExpr "z") ), f, testValue ]
