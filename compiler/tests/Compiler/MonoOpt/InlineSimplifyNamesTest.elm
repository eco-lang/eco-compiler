module Compiler.MonoOpt.InlineSimplifyNamesTest exposing (suite)

{-| The post-monomorphization inliner, `Compiler.MonoOpt.InlineSimplify`, gives the names it binds
in a copied body fresh names, `mono_inline_<n>`. The numbers are counted per node of the graph. If
two binders of one node got the same number, one could hide the other; if the count ran on from
node to node, the names in one function would depend on the others.

The fixture, inlined with a cost threshold of 40:

    twice : Int -> Int
    twice x =
        x + x

    wrap : Int -> Int
    wrap n =
        twice n + twice (n + 1)

    go : Int -> Int
    go m =
        wrap (m * 5)

    testValue : Int
    testValue =
        go 7

Inlining `wrap` into `go` brings two calls of `twice` with it, which are inlined there too. `wrap`
and `twice` use their parameters twice, so that the `let` of an argument that is computed, and its
fresh name with it, survives simplification. The tests establish:

  - no node binds the same `mono_inline_<n>` twice, and `go` binds at least two of them;
  - the names each node binds are the same under the seeds 0 to 6 of the setting `test.shuffle`.
    A seed other than 0 permutes the node numbers, and so can change the order the inliner takes
    the nodes in.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pVar
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The two tests of the module docstring.
-}
suite : Test
suite =
    Test.describe "mono_inline_<n> names are per node (plans/incremental-front-end-03 B2)"
        [ Test.test "no two fresh binders in a node are equal, after inlines in two rounds" <|
            \_ ->
                case inlined 0 of
                    Err e ->
                        Expect.fail e

                    Ok a ->
                        let
                            dups =
                                nodeBinders a.monoGraph
                                    |> List.filter (\( _, names ) -> hasDuplicate (List.filter isFresh names))
                                    |> List.map Tuple.first
                        in
                        Expect.all
                            [ \_ -> Expect.equal [] dups
                            , \_ ->
                                -- With fewer, the check above says nothing about `go`.
                                bindersOf "Test_go_" a.monoGraph
                                    |> List.filter isFresh
                                    |> List.length
                                    |> Expect.atLeast 2
                            ]
                            ()
        , Test.test "a node's fresh names do not depend on the order nodes are rewritten in" <|
            \_ ->
                -- `wrap`'s node also inlines `twice` twice; with a counter over the whole run,
                -- `testValue`'s names would depend on whether `wrap` came first.
                case List.map (\seed -> Result.map (.monoGraph >> nodeBinders >> List.sort) (inlined seed)) (List.range 0 6) of
                    (Ok first) :: rest ->
                        Expect.equal (List.repeat (List.length rest) (Ok first)) rest

                    _ ->
                        Expect.fail "the fixture does not compile"
        ]


{-| Tells whether a name starts as the inliner's fresh names do.
-}
isFresh : String -> Bool
isFresh =
    String.startsWith "mono_inline_"


{-| Tells whether a name occurs more than once in `names`.
-}
hasDuplicate : List String -> Bool
hasDuplicate names =
    case List.sort names of
        [] ->
            False

        first :: rest ->
            List.foldl (\n ( prev, dup ) -> ( n, dup || n == prev )) ( first, False ) rest
                |> Tuple.second


{-| Returns the names bound in each function or value definition of the graph, paired with the
symbol of its specialization. The parameters of a tail function are included.
-}
nodeBinders : Mono.MonoGraph -> List ( String, List String )
nodeBinders (Mono.MonoGraph g) =
    Array.toIndexedList g.nodes
        |> List.filterMap
            (\( i, n ) ->
                case n of
                    Just (Mono.MonoDefine e _) ->
                        Just ( StableNames.symbolOf g.registry i, binders e )

                    Just (Mono.MonoTailFunc ps e _) ->
                        Just ( StableNames.symbolOf g.registry i, List.map Tuple.first ps ++ binders e )

                    _ ->
                        Nothing
            )


{-| Returns the names bound in the definitions whose symbol starts with `prefix`.
-}
bindersOf : String -> Mono.MonoGraph -> List String
bindersOf prefix graph =
    nodeBinders graph
        |> List.filter (\( sym, _ ) -> String.startsWith prefix sym)
        |> List.concatMap Tuple.second


{-| Returns the names that `let`s, destructurings, local tail functions with their parameters, and
closure parameters bind in an expression.
-}
binders : Mono.MonoExpr -> List String
binders =
    Traverse.foldExpr
        (\e acc ->
            case e of
                Mono.MonoLet (Mono.MonoDef n _) _ _ ->
                    n :: acc

                Mono.MonoLet (Mono.MonoTailDef n ps _) _ _ ->
                    n :: List.map Tuple.first ps ++ acc

                Mono.MonoDestruct (Mono.MonoDestructor n _ _) _ _ ->
                    n :: acc

                Mono.MonoClosure info _ _ ->
                    List.map Tuple.first info.params ++ acc

                _ ->
                    acc
        )
        []


{-| Returns the graph of the fixture, monomorphized with `test.shuffle` set to `seed` and then
inlined with `inlineConfig`.
-}
inlined : Int -> Result String { monoGraph : Mono.MonoGraph }
inlined seed =
    Pipeline.runToMonoWith (shuffled seed) fixture
        |> Result.map (\a -> { monoGraph = Tuple.first (MonoInlineSimplify.optimize inlineConfig a.monoGraph) })


{-| The default inliner settings with a threshold high enough for `wrap` to be inlined.
-}
inlineConfig : Config.InlineConfig
inlineConfig =
    let
        d =
            Config.default.inline
    in
    { d | postMonoThreshold = 40 }


{-| Returns the production configuration with `test.shuffle` set to `seed`, which permutes the
SpecIds as `Compiler.Monomorphize.Shuffle` describes.
-}
shuffled : Int -> Config.EcoConfig
shuffled seed =
    let
        d =
            Pipeline.productionConfig

        t =
            d.test
    in
    { d | test = { t | shuffle = seed } }


{-| The program shown in the module docstring.
-}
fixture : Src.Module
fixture =
    let
        int =
            tType "Int" []

        twiceDef : TypedDef
        twiceDef =
            { name = "twice"
            , args = [ pVar "x" ]
            , tipe = tLambda int int
            , body =
                binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "x")
            }

        wrapDef : TypedDef
        wrapDef =
            { name = "wrap"
            , args = [ pVar "n" ]
            , tipe = tLambda int int
            , body =
                binopsExpr [ ( callExpr (varExpr "twice") [ varExpr "n" ], "+" ) ]
                    (callExpr (varExpr "twice") [ binopsExpr [ ( varExpr "n", "+" ) ] (intExpr 1) ])
            }

        testValueDef : TypedDef
        testValueDef =
            { name = "testValue"
            , args = []
            , tipe = int
            , body = callExpr (varExpr "go") [ intExpr 7 ]
            }

        goDef : TypedDef
        goDef =
            { name = "go"
            , args = [ pVar "m" ]
            , tipe = tLambda int int
            , body = callExpr (varExpr "wrap") [ binopsExpr [ ( varExpr "m", "*" ) ] (intExpr 5) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "Test" [ twiceDef, wrapDef, goDef, testValueDef ] [] []
