module Compiler.MonoOpt.AbiCloningRepTest exposing (suite)

{-| The representative a layout group stamps does not depend on SpecId order
(plans/incremental-front-end-03-order-free-output.md, step B3).

`AbiCloning.abiCloningPass` groups the instances of a lambda-set member by
layout and stamps every singleton call site of the member with one instance of
the group, its representative (`_fast_evaluator`). The representative is the
instance with the least (owner symbol, closure ordinal within the owner): the
spec symbol of the node holding the closure (`StableNames.symbolOf`), then the
closure's position among that node's closures in the order the pass walks them.

The tests run the pass over a hand-built graph of three `MonoDefine` nodes, each
a list of a closure of member `m` (capturing an `Int`, the same body in each)
and a call of a local `f` whose arrow carries `m`'s singleton set. The nodes'
symbols sort in another order than their SpecIds (`M_c` at 0, `M_a` at 1, `M_b`
at 2). The graph is not a runnable program. They establish:

  - every call is stamped with the closure of the node whose symbol is least
    (`M_a`), not with the first in SpecId order;
  - the stamps are the same after `Compiler.Monomorphize.Shuffle.shuffleGraph`
    renumbers the SpecIds and closures of the whole graph, for several seeds.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test)


suite : Test
suite =
    Test.describe "AbiCloning representative: least (owner symbol, ordinal) (B3)"
        [ Test.test "every site is stamped with the instance of the least owner symbol" <|
            \() ->
                stampOwners (run 0)
                    |> Expect.equal (Dict.fromList [ ( "M_a_$_2", [ "M_a_$_2" ] ), ( "M_b_$_3", [ "M_a_$_2" ] ), ( "M_c_$_1", [ "M_a_$_2" ] ) ])
        , Test.test "the stamps do not change when SpecIds and closures are renumbered" <|
            \() ->
                List.map (\seed -> stampOwners (run seed)) [ 1, 2, 3, 4, 5 ]
                    |> Expect.equal (List.repeat 5 (stampOwners (run 0)))
        ]



-- ====== FIXTURE MACHINERY ======


m : Int
m =
    77001


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


intFn : Mono.MonoType
intFn =
    Mono.mFunction (Mono.LSet [ m ]) [ Mono.MInt ] Mono.MInt


{-| A node holding a closure of `m` (lambda `uid`, capturing `k`) and a call of
`f` through `m`'s singleton set.
-}
node : Int -> Mono.MonoNode
node uid =
    let
        closure =
            Mono.MonoClosure
                { lambdaId = Mono.AnonymousLambda home uid
                , srcLambda = Nothing
                , lssMember = Just m
                , captures = [ ( "k", Mono.MonoLiteral (Mono.LInt 3) Mono.MInt, False ) ]
                , params = [ ( "x", Mono.MInt ) ]
                , closureKind = Nothing
                , captureAbi = Nothing
                }
                (Mono.MonoVarLocal "x" Mono.MInt)
                intFn

        call =
            Mono.MonoCall A.zero
                (Mono.MonoVarLocal "f" intFn)
                [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
                Mono.MInt
                Mono.defaultCallInfo
    in
    Mono.MonoDefine (Mono.MonoList A.zero [ closure, call ] (Mono.mList Mono.MInt)) (Mono.mList Mono.MInt)


{-| The graph under `test.shuffle` `seed`, through the pass.
-}
run : Int -> Mono.MonoGraph
run seed =
    Tuple.first (AbiCloning.abiCloningPass False False False (Shuffle.shuffleGraph seed graph))


graph : Mono.MonoGraph
graph =
    Mono.MonoGraph
        { nodes = Array.fromList [ Just (node 10), Just (node 11), Just (node 12) ]
        , main = Mono.StaticMain 0
        , registry =
            { nextId = 3
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = Array.empty
            , countByGlobal = Kv.empty
            , symbols = Array.fromList [ "M_c_$_1", "M_a_$_2", "M_b_$_3" ]
            }
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 100
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.singleton m 4111222333444
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , repr = Mono.emptyReprInfo
        }


{-| For each node, by symbol, the symbols of the nodes holding the closures its
calls are stamped with (`fastEvaluator`).
-}
stampOwners : Mono.MonoGraph -> Dict String (List String)
stampOwners (Mono.MonoGraph g) =
    let
        sym i =
            Array.get i g.registry.symbols |> Maybe.withDefault "?"

        -- closure uid -> symbol of the node that holds it
        holders : Dict Int String
        holders =
            Array.toIndexedList g.nodes
                |> List.concatMap
                    (\( i, n ) ->
                        case n of
                            Just (Mono.MonoDefine (Mono.MonoList _ items _) _) ->
                                List.filterMap
                                    (\e ->
                                        case e of
                                            Mono.MonoClosure info _ _ ->
                                                case info.lambdaId of
                                                    Mono.AnonymousLambda _ uid ->
                                                        Just ( uid, sym i )

                                            _ ->
                                                Nothing
                                    )
                                    items

                            _ ->
                                []
                    )
                |> Dict.fromList
    in
    Array.toIndexedList g.nodes
        |> List.filterMap
            (\( i, n ) ->
                case n of
                    Just (Mono.MonoDefine (Mono.MonoList _ items _) _) ->
                        Just
                            ( sym i
                            , List.filterMap
                                (\e ->
                                    case e of
                                        Mono.MonoCall _ _ _ _ ci ->
                                            case ci.fastEvaluator of
                                                Just (Mono.AnonymousLambda _ uid) ->
                                                    Just (Dict.get uid holders |> Maybe.withDefault "?")

                                                Nothing ->
                                                    Just "unstamped"

                                        _ ->
                                            Nothing
                                )
                                items
                            )

                    _ ->
                        Nothing
            )
        |> Dict.fromList
