module Compiler.IR.Typed.LambdaHoldersTest exposing (suite)

{-| Tests `Compiler.IR.Typed.FreeLocals.lambdaHolders`, which names each source
lambda by where it is in the program. Source-lambda ids are counted across the
whole program, so an edit in one place can change them elsewhere. If two lambdas
shared a name, or a name moved with an unrelated edit, the symbols the compiler
builds from these names could clash or change.

A name is `<author>/<project>/<Module>.<holder>#<path>:<place><k>`: the global that
holds the lambda, the `let` definitions around it, which argument of which function
it is, if it is one, and its position among the lambdas with that path and place. The fixtures are small modules named `Test`, given their
ids by `TestPipeline.runToAssigned`. The first is

    f = \x -> \y -> [ x, y ]
    testValue = f 1 2

and the second adds `a = \z -> z`. `a` sorts before `f`, so its lambda takes a
source-lambda id before `f`'s do, and the ids of `f`'s lambdas move. In
the others, `g` holds the lambdas.

What the tests establish:

  - In the first module the table is not empty, has exactly the ids of
    `FreeLocals.lambdaTable`, and has no name twice.
  - Two runs on the first module agree.
  - The names of `f`'s lambdas are the same in the first two modules.
  - `g = let fa = \a -> [ a ]; fb = \b -> [ b, b ] in [ fa, fb ]` has the lambdas
    `fa:0` and `fb:0`. Adding `fc = \c -> [ c, c, c ]` first keeps both and adds
    `fc:0`.
  - Replacing the lambda of `fb` by the one of `fc` keeps the names.
  - In `g = [ \a -> a, \a -> a ]` the lambdas are `:0` and `:1`.
  - In `g = [ h (\a -> \b -> b) (\a -> a), \a -> a ]` the arguments of `h` are
    `:Test.h@0~0` and `:Test.h@1~0`, the lambda in the first is `/Test.h@0~0:0`, and
    the last one is `:0`. So the last keeps its name when the call is taken away.

Among what is not tested: nested `let` definitions, recursive groups, and names
that start with `_`.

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


{-| The tests of `lambdaHolders`, in the order the module docstring lists them.
-}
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
        , test "a lambda that is an argument has its place in its name, and does not count for the others" <|
            \_ ->
                case ( Pipeline.runToAssigned withCall, Pipeline.runToAssigned (siblings [ idLam ]) ) of
                    ( Ok a, Ok b ) ->
                        Expect.all
                            [ \_ -> Expect.equal [ "/Test.h@0~0:0", ":0", ":Test.h@0~0", ":Test.h@1~0" ] (Set.toList (gPaths (holdersOf a)))
                            , \_ -> Expect.equal [ ":0" ] (Set.toList (gPaths (holdersOf b)))
                            ]
                            ()

                    ( Err msg, _ ) ->
                        Expect.fail ("Compilation of the module with the call failed: " ++ msg)

                    ( _, Err msg ) ->
                        Expect.fail ("Compilation of the module without it failed: " ++ msg)
        ]


{-| The lambda `\a -> a`.
-}
idLam : Src.Expr
idLam =
    lambdaExpr [ pVar "a" ] (varExpr "a")


{-| The module with the call that the module docstring shows, and `h p q = q`.
-}
withCall : Src.Module
withCall =
    makeModuleWithDefs "Test"
        [ ( "h", [ pVar "p", pVar "q" ], varExpr "q" )
        , ( "g", [], listExpr [ callExpr (varExpr "h") [ lambdaExpr [ pVar "a" ] (lambdaExpr [ pVar "b" ] (varExpr "b")), idLam ], idLam ] )
        , ( "testValue", [], varExpr "g" )
        ]


{-| Returns the part after `#`, `<path>:<k>`, of the names of `g`'s lambdas.
-}
gPaths : Dict.Dict Int String -> Set.Set String
gPaths h =
    Dict.values h
        |> List.filter (String.contains "Test.g#")
        |> List.filterMap (String.split "Test.g#" >> List.drop 1 >> List.head)
        |> Set.fromList


{-| Returns a module whose `g` is a `let` with the definitions `defs` and, as its
body, the list of their names.
-}
lets : List ( String, Src.Expr ) -> Src.Module
lets defs =
    makeModuleWithDefs "Test"
        [ ( "g", [], letExpr (List.map (\( n, e ) -> define n [] e) defs) (listExpr (List.map (Tuple.first >> varExpr) defs)) )
        , ( "testValue", [], varExpr "g" )
        ]


{-| Returns a module whose `g` is the list of `lambdas`.
-}
siblings : List Src.Expr -> Src.Module
siblings lambdas =
    makeModuleWithDefs "Test" [ ( "g", [], listExpr lambdas ), ( "testValue", [], varExpr "g" ) ]


{-| The lambda `\a -> [ a ]`.
-}
lamA : Src.Expr
lamA =
    lambdaExpr [ pVar "a" ] (listExpr [ varExpr "a" ])


{-| The lambda `\b -> [ b, b ]`.
-}
lamB : Src.Expr
lamB =
    lambdaExpr [ pVar "b" ] (listExpr [ varExpr "b", varExpr "b" ])


{-| The lambda `\c -> [ c, c, c ]`.
-}
lamC : Src.Expr
lamC =
    lambdaExpr [ pVar "c" ] (listExpr [ varExpr "c", varExpr "c", varExpr "c" ])


{-| Returns the `lambdaHolders` table of a program, from source-lambda id to name.
-}
holdersOf : EntryPrep.Assigned -> Dict.Dict Int String
holdersOf assigned =
    let
        (TOpt.GlobalGraph nodes _ _ _) =
            assigned.graph
    in
    FreeLocals.lambdaHolders nodes


{-| The definition `f = \x -> \y -> [ x, y ]`.
-}
f : ( String, List Src.Pattern, Src.Expr )
f =
    ( "f", [], lambdaExpr [ pVar "x" ] (lambdaExpr [ pVar "y" ] (listExpr [ varExpr "x", varExpr "y" ])) )


{-| The definition `testValue = f 1 2`, which the test pipeline requires.
-}
testValue : ( String, List Src.Pattern, Src.Expr )
testValue =
    ( "testValue", [], callExpr (varExpr "f") [ intExpr 1, intExpr 2 ] )


{-| The module with `f` and `testValue`.
-}
programA : Src.Module
programA =
    makeModuleWithDefs "Test" [ f, testValue ]


{-| The module of `programA` with `a = \z -> z` added.
-}
programB : Src.Module
programB =
    makeModuleWithDefs "Test" [ ( "a", [], lambdaExpr [ pVar "z" ] (varExpr "z") ), f, testValue ]
