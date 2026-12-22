module Compiler.IR.Typed.LambdaHoldersTest exposing (suite)

{-| Tests `Compiler.IR.Typed.FreeLocals.lambdaHolders`, the table that names
each source lambda by its holder global, the named `let` definitions around
it and its position among their lambdas, which the
stable spec symbols of NAME\_001 write a lambda member with instead of its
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
    lambdas (`…Test.f#<shape>`) are the same in both modules, although their ids
    differ.
  - "adding a lambda to another let definition keeps the others' names"
    (step N9): `g = let fa = \a -> [ a ]; fb = \b -> [ b, b ] in [ fa, fb ]`
    names them `fa:0` and `fb:0`; adding `fc = \c -> [ c, c, c ]` first keeps
    both and adds `fc:0`.
  - "editing a lambda's body keeps its name": replacing `fb`'s lambda keeps
    every name.
  - "lambdas outside every let definition are numbered in order": `\a -> a`
    twice in `g`'s list gives `:0` and `:1`.

-}

import Compiler.AST.SourceBuilder exposing (callExpr, define, intExpr, lambdaExpr, letExpr, listExpr, makeModuleWithDefs, pVar, varExpr)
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
        , test "adding a lambda to another let definition keeps the others' names" <|
            \_ ->
                case ( Pipeline.runToAssigned (lets [ ( "fa", lamA ), ( "fb", lamB ) ]), Pipeline.runToAssigned (lets [ ( "fc", lamC ), ( "fa", lamA ), ( "fb", lamB ) ]) ) of
                    ( Ok a, Ok b ) ->
                        Expect.all
                            [ \_ -> Expect.equal [ "fa:0", "fb:0" ] (Set.toList (gPaths (holdersOf a)))
                            , \_ -> Expect.equal [ "fa:0", "fb:0", "fc:0" ] (Set.toList (gPaths (holdersOf b)))
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first module failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second module failed: " ++ msg)
        , test "editing a lambda's body keeps its name" <|
            \_ ->
                case ( Pipeline.runToAssigned (lets [ ( "fa", lamA ), ( "fb", lamB ) ]), Pipeline.runToAssigned (lets [ ( "fa", lamA ), ( "fb", lamC ) ]) ) of
                    ( Ok a, Ok b ) ->
                        Expect.equal (gPaths (holdersOf a)) (gPaths (holdersOf b))

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the first module failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the second module failed: " ++ msg)
        , test "lambdas outside every let definition are numbered in order" <|
            \_ ->
                case Pipeline.runToAssigned (siblings [ lambdaExpr [ pVar "a" ] (varExpr "a"), lambdaExpr [ pVar "a" ] (varExpr "a") ]) of
                    Ok a ->
                        Expect.equal [ ":0", ":1" ] (Set.toList (gPaths (holdersOf a)))

                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)
        ]


{-| The paths (`<path>:<k>`) of `g`'s lambdas.
-}
gPaths : Dict.Dict Int String -> Set.Set String
gPaths h =
    Dict.values h
        |> List.filter (String.contains "Test.g#")
        |> List.filterMap (String.split "Test.g#" >> List.drop 1 >> List.head)
        |> Set.fromList


{-| A module whose `g` is `let` the `defs` `in` the list of them.
-}
lets : List ( String, Src.Expr ) -> Src.Module
lets defs =
    makeModuleWithDefs "Test"
        [ ( "g", [], letExpr (List.map (\( n, e ) -> define n [] e) defs) (listExpr (List.map (Tuple.first >> varExpr) defs)) )
        , ( "testValue", [], varExpr "g" )
        ]


{-| A module whose `g` is the list of `lambdas`.
-}
siblings : List Src.Expr -> Src.Module
siblings lambdas =
    makeModuleWithDefs "Test" [ ( "g", [], listExpr lambdas ), ( "testValue", [], varExpr "g" ) ]


lamA : Src.Expr
lamA =
    lambdaExpr [ pVar "a" ] (listExpr [ varExpr "a" ])


lamB : Src.Expr
lamB =
    lambdaExpr [ pVar "b" ] (listExpr [ varExpr "b", varExpr "b" ])


lamC : Src.Expr
lamC =
    lambdaExpr [ pVar "c" ] (listExpr [ varExpr "c", varExpr "c", varExpr "c" ])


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
