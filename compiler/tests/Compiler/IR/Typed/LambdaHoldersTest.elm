module Compiler.IR.Typed.LambdaHoldersTest exposing (suite)

{-| Tests `Compiler.IR.Typed.FreeLocals.lambdaHolders`, which names each source
lambda by where it is in the program, and `lambdaSitesOf`, which has the locals around each lambda of a node. Source-lambda ids are counted across the
whole program, so an edit in one place can change them elsewhere. If two lambdas
shared a name, or a name moved with an unrelated edit, the symbols the compiler
builds from these names could clash or change.

A name is `<author>/<project>/<Module>.<holder>#<path>:<place><k>`: the global that
holds the lambda, the local functions around it, which argument of which function or
which field of a record it is, if it is one, and its position among the lambdas with that
path and place. The fixtures are small modules named `Test`, given their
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
  - A call has the same names for its lambdas in a `let` as without one, because only
    the `let` of a function is a step of the path.
  - In `g = { b = \a -> a, c = \a -> a }` the lambdas are `:.b~0` and `:.c~0`.
  - In `g p = let q = p in [ \r -> [ \s -> r ] ]` the site of the outer lambda has `p` before `q`,
    and that of the inner one has them and then `r`. Both have `g` as holder.
  - A local that is bound again has the depth of the binding that is in scope.
  - In `g p = let one x = h (\y -> two y) x; two x = h (\y -> one y) x in one` all four lambdas, also
    those of the function that is bound first, have `p`, `one` and `two` in scope.
  - The lambda in `let q = [ \a -> a ] in q` is marked as one that can be copied, and the
    one in `let q = p in [ \a -> a ]` is not.

Among what is not tested: nested `let` definitions, the names of lambdas in recursive groups, and
names that start with `_`.

-}

import Compiler.AST.SourceBuilder exposing (callExpr, define, intExpr, lambdaExpr, letExpr, listExpr, makeModuleWithDefs, pVar, recordExpr, varExpr)
import Compiler.IR.Source as Src
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.PreMono.EntryPrep as EntryPrep
import Data.Map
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
        , test "a let definition that is no function is no step of the path" <|
            \_ ->
                let
                    call =
                        callExpr (varExpr "h") [ intExpr 1, idLam ]

                    module_ body =
                        makeModuleWithDefs "Test"
                            [ ( "h", [ pVar "p", pVar "q" ], varExpr "q" )
                            , ( "g", [], body )
                            , ( "testValue", [], varExpr "g" )
                            ]
                in
                ( Pipeline.runToAssigned (module_ call), Pipeline.runToAssigned (module_ (letExpr [ define "v" [] call ] (varExpr "v"))) )
                    |> Tuple.mapBoth (Result.map (holdersOf >> gPaths >> Set.toList)) (Result.map (holdersOf >> gPaths >> Set.toList))
                    |> Expect.equal ( Ok [ ":Test.h@1~0" ], Ok [ ":Test.h@1~0" ] )
        , test "a lambda in a record has its field in its name" <|
            \_ ->
                Pipeline.runToAssigned (siblings [ recordExpr [ ( "b", idLam ), ( "c", idLam ) ] ])
                    |> Result.map (holdersOf >> gPaths >> Set.toList)
                    |> Expect.equal (Ok [ ":.b~0", ":.c~0" ])
        , test "lambdaSitesOf has the locals in scope in the order they are bound" <|
            \_ ->
                sitesOfG (letExpr [ define "q" [] (varExpr "p") ] (listExpr [ lambdaExpr [ pVar "r" ] (listExpr [ lambdaExpr [ pVar "s" ] (varExpr "r") ]) ]))
                    |> Expect.equal (Ok [ [ "p", "q" ], [ "p", "q", "r" ] ])
        , test "lambdaSitesOf gives a local that is bound again its last place" <|
            \_ ->
                sitesOfG (lambdaExpr [ pVar "b" ] (callExpr (lambdaExpr [ pVar "a" ] (lambdaExpr [ pVar "c" ] (varExpr "a"))) [ varExpr "b" ]))
                    |> Expect.equal (Ok [ [ "p" ], [ "p", "b" ], [ "p", "b", "a" ] ])
        , test "lambdaSitesOf has all functions of a group in scope in each of them" <|
            \_ ->
                let
                    calls name =
                        callExpr (varExpr "h") [ lambdaExpr [ pVar "y" ] (callExpr (varExpr name) [ varExpr "y" ]), varExpr "x" ]
                in
                sitesOfG (letExpr [ define "one" [ pVar "x" ] (calls "two"), define "two" [ pVar "x" ] (calls "one") ] (varExpr "one"))
                    |> Result.map (List.map List.sort)
                    |> Expect.equal (Ok [ [ "one", "p", "two" ], [ "one", "p", "two" ], [ "one", "p", "two", "x" ], [ "one", "p", "two", "x" ] ])
        , test "lambdaSitesOf tells the lambdas in what a let binds" <|
            \_ ->
                let
                    copied body =
                        gSites body |> Result.map (List.map .copied)
                in
                ( copied (letExpr [ define "q" [] (listExpr [ idLam ]) ] (varExpr "q")), copied (letExpr [ define "q" [] (varExpr "p") ] (listExpr [ idLam ])) )
                    |> Expect.equal ( Ok [ True ], Ok [ False ] )
        ]


{-| Returns the locals in scope at each lambda of `g p = <body>`, other than `g` itself, in
the order of their depths, for the lambdas in the order of how many that are.
-}
sitesOfG : Src.Expr -> Result String (List (List String))
sitesOfG body =
    gSites body
        |> Result.map
            (List.map (\site -> Dict.toList site.depths |> List.sortBy Tuple.second |> List.map Tuple.first)
                >> List.sortBy List.length
            )


{-| Returns the sites of the lambdas in `<body>` of `g p = <body>`.
-}
gSites : Src.Expr -> Result String (List FreeLocals.LambdaSite)
gSites body =
    Pipeline.runToAssigned (makeModuleWithDefs "Test" [ ( "g", [ pVar "p" ], body ), ( "h", [ pVar "f", pVar "x" ], varExpr "x" ), ( "testValue", [], varExpr "g" ) ])
        |> Result.map
            (\assigned ->
                let
                    (TOpt.GlobalGraph nodes _ _ _) =
                        assigned.graph
                in
                Data.Map.toList nodes
                    |> List.concatMap (\( global, node ) -> Dict.values (FreeLocals.lambdaSitesOf global node))
                    |> List.filter (\site -> (\(TOpt.Global _ name) -> name) site.holder == "g" && not (Dict.isEmpty site.depths))
            )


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
