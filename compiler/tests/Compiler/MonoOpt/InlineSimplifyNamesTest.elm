module Compiler.MonoOpt.InlineSimplifyNamesTest exposing (suite)

{-| The fresh names of the post-monomorphization inliner, `mono_inline_<n>`, are
numbered per node (plans/incremental-front-end-03-order-free-output.md, step
B2): the counter starts again in each node and is kept across that node's
rounds.

The fixture (`TestLogic.TestPipeline.runToMono`, then
`Compiler.MonoOpt.InlineSimplify.optimize` with a post-mono threshold of 40):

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

In `go`, the first round inlines `wrap`; the second inlines the two calls of
`twice` that `wrap`'s body brought. Arguments used twice keep their
`let`s, so the fresh names survive simplification. The tests establish:

  - in every node, no two `mono_inline_<n>` binders are equal, though `twice`
    was inlined into `go` in two rounds;
  - every node's binders are the same under the order-shuffle switch with
    seeds 0 to 6 (`test.shuffle`), which permute the order the inliner rewrites
    the nodes in: a node's names do not depend on the other nodes.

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
                                -- Round 1 binds `wrap`'s argument, round 2 `twice (n + 1)`'s: fresh names from both rounds in `go`.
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


isFresh : String -> Bool
isFresh =
    String.startsWith "mono_inline_"


hasDuplicate : List String -> Bool
hasDuplicate names =
    case List.sort names of
        [] ->
            False

        first :: rest ->
            List.foldl (\n ( prev, dup ) -> ( n, dup || n == prev )) ( first, False ) rest
                |> Tuple.second


{-| Every node's binders (let, destructuring, local tail function and its
parameters, closure parameters), by spec symbol.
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


bindersOf : String -> Mono.MonoGraph -> List String
bindersOf prefix graph =
    nodeBinders graph
        |> List.filter (\( sym, _ ) -> String.startsWith prefix sym)
        |> List.concatMap Tuple.second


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


{-| The fixture monomorphized under `test.shuffle` `seed` (`runToMonoWith`),
then through the inliner (`inlineConfig`).
-}
inlined : Int -> Result String { monoGraph : Mono.MonoGraph }
inlined seed =
    Pipeline.runToMonoWith (shuffled seed) fixture
        |> Result.map (\a -> { monoGraph = Tuple.first (MonoInlineSimplify.optimize inlineConfig a.monoGraph) })


{-| `Config.default.inline` with a threshold high enough for `wrap` to be inlined.
-}
inlineConfig : Config.InlineConfig
inlineConfig =
    let
        d =
            Config.default.inline
    in
    { d | postMonoThreshold = 40 }


{-| `test.shuffle` set to `seed` (`Compiler.Monomorphize.Shuffle`): SpecIds,
so the order nodes are rewritten in, permuted.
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


{-| The fixture of the module comment.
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
