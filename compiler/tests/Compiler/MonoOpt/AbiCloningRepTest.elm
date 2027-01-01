module Compiler.MonoOpt.AbiCloningRepTest exposing (suite)

{-| Tests which closure `Compiler.MonoOpt.AbiCloning` names in a stamp when several
would do. If it chose among them, by SpecIds or by symbols, an edit in one place could
change the code generated for another.

A _lambda-set member_ stands for one function value, and a graph can hold several
closures that are instances of it. A call whose callee can only be that member can
be stamped with one of them, the _representative_: its lambda id goes in the call's
`fastEvaluator`. The representative is the one in the member's home, which the graph
names, and within the home the closure walked first. A member without a home has none.

The fixture, `graph`, has three definitions. Each is a list of a closure of the
member `m` and a call of a local `f` whose type carries `m`'s singleton set. The
closures differ only in lambda number. The specs' symbols are `M_c_$_1` at 0, `M_a_$_2` at
1 and `M_b_$_3` at 2, and `M_b_$_3` is the member's home, which is neither the first in
SpecId order nor the least symbol. The graph is not a runnable program.

The tests establish:

  - The call in each of the three nodes is stamped with the closure held by
    `M_b_$_3`.
  - Without a home for the member, no call is stamped.
  - After `Compiler.Monomorphize.Shuffle.shuffleGraph` has renumbered SpecIds and
    closures, for the seeds 1 to 5, the stamps name closures of the same nodes, by
    symbol, as without renumbering.

Among what is not tested: two instances in one spec, and instances of different
layouts.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test)


{-| The three tests, in the order the module docstring lists them.
-}
suite : Test
suite =
    Test.describe "AbiCloning representative: the instance in the member's home"
        [ Test.test "every site is stamped with the instance in the home" <|
            \() ->
                stampOwners (run 0)
                    |> Expect.equal (allWith "M_b_$_3")
        , Test.test "no site is stamped when the member has no home" <|
            \() ->
                stampOwners (Tuple.first (AbiCloningRun.abiCloningPass Nothing { reverseWalk = False, census = False, report = False, stableKinds = False } (graph Dict.empty)))
                    |> Expect.equal (allWith "unstamped")
        , Test.test "the stamps do not change when SpecIds and closures are renumbered" <|
            \() ->
                List.map (\seed -> stampOwners (run seed)) [ 1, 2, 3, 4, 5 ]
                    |> Expect.equal (List.repeat 5 (stampOwners (run 0)))
        ]



-- ====== FIXTURE MACHINERY ======


{-| What `stampOwners` returns when the call in each node has the stamp `owner`.
-}
allWith : String -> Dict String (List String)
allWith owner =
    Dict.fromList [ ( "M_a_$_2", [ owner ] ), ( "M_b_$_3", [ owner ] ), ( "M_c_$_1", [ owner ] ) ]


{-| The lambda-set member that the three closures are instances of.
-}
m : Int
m =
    77001


{-| The module the closures' lambda ids are named in.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| The type `Int -> Int` with the singleton set of `m` on its arrow, given to the
closures and to the callee `f`.
-}
intFn : Mono.MonoType
intFn =
    Mono.mFunction (Mono.LSet [ m ]) [ Mono.MInt ] Mono.MInt


{-| Builds a definition of a list of two items: a closure of `m` with lambda number
`uid`, which captures an `Int` as `k` and returns its parameter, and a call of the
local variable `f`.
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


{-| Returns `graph` after renumbering by `seed` and then the pass. Seed 0
renumbers nothing.
-}
run : Int -> Mono.MonoGraph
run seed =
    Tuple.first (AbiCloningRun.abiCloningPass Nothing { reverseWalk = False, census = False, report = False, stableKinds = True } (Shuffle.shuffleGraph seed (graph (Dict.singleton m 2))))


{-| The three definitions, with the home of the member. The registry has no other entries.
-}
graph : Dict Int Mono.SpecId -> Mono.MonoGraph
graph homes =
    Mono.MonoGraph
        { nodes = Array.fromList [ Just (node 10), Just (node 11), Just (node 12) ]
        , main = Mono.StaticMain 0
        , registry =
            { nextId = 3
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = Array.empty
            , countByGlobal = Kv.empty
            , lambdaPlaces = Dict.empty
            , unfiled = Array.empty
            , unitModules = Dict.empty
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
        , memberHomes = homes
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }


{-| Returns, for each node by symbol, the symbols of the nodes holding the closures
its calls are stamped with, or `"unstamped"` for a call without a `fastEvaluator`.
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
