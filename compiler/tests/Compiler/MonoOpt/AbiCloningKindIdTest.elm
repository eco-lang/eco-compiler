module Compiler.MonoOpt.AbiCloningKindIdTest exposing (suite)

{-| `AbiCloningRun.abiCloningPass` stamps a call that only one lambda-set member can reach with that
member's `ClosureKindId`. With `names.stable` on, the number must be the member's own hash and not
depend on the order in which the pass meets the members. A number that did would make the
compiler's output change with the order of the graph's nodes.

The first two tests run the pass over graphs of two nodes, in both orders. Each node is a list of
a closure of one member (`m1` or `m2`) and a call of a local `f` whose type names that member
alone. The graphs are not runnable programs: nothing binds `f`. The tests establish:

  - With hashes for the two members in the graph's `lssMemberHashes`, each call is stamped with its
    member's hash, in either order of the nodes.
  - With `lssMemberHashes` empty, as it is with `names.stable` off, the numbers are given out in
    the order of stamping, so swapping the nodes swaps them. This shows that the first test's
    swap does change the order that the pass sees.
  - `MemberNames.nameSpecsWithoutMembers` gives a source lambda the hash of `L` followed by its
    holder name, which says where in its definition it is. The lambda ids 5 and 9 with one holder
    name get the same hash.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Data.BitSet as BitSet
import Data.Map
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test)


{-| The three tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Closure kind ids (AbiCloning.kindIdFor, NAME_001)"
        [ Test.test "seeded: every kind is its member's hash, whatever the node order" <|
            \() ->
                let
                    hashes =
                        Dict.fromList [ ( m1, 4111222333444 ), ( m2, 98765432101 ) ]

                    forward =
                        kinds (run hashes [ node m1 1, node m2 2 ])

                    swapped =
                        kinds (run hashes [ node m2 2, node m1 1 ])
                in
                Expect.all
                    [ \_ -> forward |> Expect.equal (Dict.fromList [ ( m1, [ 4111222333444 ] ), ( m2, [ 98765432101 ] ) ])
                    , \_ -> swapped |> Expect.equal forward
                    ]
                    ()
        , Test.test "legacy (empty table): kinds follow the stamp order" <|
            \() ->
                ( kinds (run Dict.empty [ node m1 1, node m2 2 ]), kinds (run Dict.empty [ node m2 2, node m1 1 ]) )
                    |> Expect.equal
                        ( Dict.fromList [ ( m1, [ 0 ] ), ( m2, [ 1 ] ) ]
                        , Dict.fromList [ ( m1, [ 1 ] ), ( m2, [ 0 ] ) ]
                        )
        , Test.test "an un-interned source lambda's kind is the hash of its holder token" <|
            \() ->
                let
                    holder =
                        "author/proj/M.f#0"

                    expected =
                        StableHash.finish (StableHash.string ("L" ++ holder) StableHash.init)

                    hashesFor lam =
                        case MemberNames.nameSpecsWithoutMembers noProgram (Dict.singleton lam holder) (graph Dict.empty []) (graph Dict.empty []) of
                            Mono.MonoGraph g ->
                                g.lssMemberHashes
                in
                ( hashesFor 5, hashesFor 9 )
                    |> Expect.equal ( Dict.singleton 5 expected, Dict.singleton 9 expected )
        ]



-- ====== FIXTURE MACHINERY ======


{-| A program without definitions.
-}
noProgram : MemberNames.Program
noProgram =
    { node = \_ -> Nothing, bodies = \_ -> Nothing, freeLocals = Dict.empty, annotations = Data.Map.empty, typeEnv = Data.Map.empty }


{-| The lambda-set member of the first node's closure in the unswapped graph.
-}
m1 : Int
m1 =
    77001


{-| The lambda-set member of the second node's closure in the unswapped graph.
-}
m2 : Int
m2 =
    77002


{-| The module named in the closures' lambda ids.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| Returns the type `Int -> Int` with `anno` on its arrow.
-}
intFn : Mono.LambdaSetAnno -> Mono.MonoType
intFn anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


{-| Builds a node that is a list of a closure of `member`, with lambda id `uid` and an `Int`
capture `k`, and a call of `f`, whose type names `member` alone.
-}
node : Int -> Int -> Mono.MonoNode
node member uid =
    let
        closure =
            Mono.MonoClosure
                { lambdaId = Mono.AnonymousLambda home uid
                , srcLambda = Nothing
                , lssMember = Just member
                , captures = [ ( "k", Mono.MonoLiteral (Mono.LInt 3) Mono.MInt, False ) ]
                , params = [ ( "x", Mono.MInt ) ]
                , closureKind = Nothing
                , captureAbi = Nothing
                }
                (Mono.MonoVarLocal "x" Mono.MInt)
                (intFn (Mono.LSet [ member ]))

        call =
            Mono.MonoCall A.zero
                (Mono.MonoVarLocal "f" (intFn (Mono.LSet [ member ])))
                [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
                Mono.MInt
                Mono.defaultCallInfo
    in
    Mono.MonoDefine (Mono.MonoList A.zero [ closure, call ] (Mono.mList Mono.MInt)) (Mono.mList Mono.MInt)


{-| Returns the closure kind numbers that the calls in the graph's lists were stamped with, by the
member that the callee's type names.
-}
kinds : Mono.MonoGraph -> Dict Int (List Int)
kinds (Mono.MonoGraph g) =
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just (Mono.MonoDefine (Mono.MonoList _ items _) _) ->
                    List.foldl
                        (\e a ->
                            case e of
                                Mono.MonoCall _ f _ _ ci ->
                                    case ( Mono.typeOf f, ci.closureKind ) of
                                        ( Mono.MFunction (Mono.LSet [ m ]) _ _, Just (Mono.Known (Mono.ClosureKindId k)) ) ->
                                            Dict.update m (\ks -> Just (Maybe.withDefault [] ks ++ [ k ])) a

                                        _ ->
                                            a

                                _ ->
                                    a
                        )
                        acc
                        items

                _ ->
                    acc
        )
        Dict.empty
        g.nodes


{-| Runs the pass over `graph hashes nodes` and returns the rewritten graph.
-}
run : Dict Int Int -> List Mono.MonoNode -> Mono.MonoGraph
run hashes nodes =
    Tuple.first (AbiCloningRun.abiCloningPass Nothing { reverseWalk = False, census = False, report = False, stableKinds = not (Dict.isEmpty hashes) } (graph hashes nodes))


{-| Builds a graph of `nodes`, in that order, with `hashes` as its `lssMemberHashes`, an empty
registry, and the home of each member where its closure is.
-}
graph : Dict Int Int -> List Mono.MonoNode -> Mono.MonoGraph
graph hashes nodes =
    case LambdaHomeRun.settle Nothing (withoutHomes hashes nodes) of
        ( Mono.MonoGraph g, homes ) ->
            Mono.MonoGraph { g | memberHomes = homes }


withoutHomes : Dict Int Int -> List Mono.MonoNode -> Mono.MonoGraph
withoutHomes hashes nodes =
    Mono.MonoGraph
        { nodes = Array.fromList (List.map Just nodes)
        , main = Mono.StaticMain 0
        , registry =
            { nextId = List.length nodes
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = Array.empty
            , countByGlobal = Kv.empty
            , lambdaPlaces = Dict.empty
            , unfiled = Array.empty
            , unitModules = Dict.empty
            , symbols = Array.empty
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
        , lssMemberHashes = hashes
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }
