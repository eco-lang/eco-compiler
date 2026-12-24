module Compiler.MonoOpt.AbiCloningKindIdTest exposing (suite)

{-| Closure kind numbers do not depend on order (step N10 of
plans/incremental-front-end-01-stable-names.md, NAME\_001 clause 4).

`AbiCloning.abiCloningPass` stamps a call through a singleton lambda set with
the member's `ClosureKindId`. The tests run it over hand-built graphs of two
`MonoDefine` nodes, each a list of a closure of one member (`m1` or `m2`,
capturing an `Int`) and a call of a local `f` whose arrow carries that member's
singleton set. The graphs are not runnable programs. They establish:

  - With `lssMemberHashes` seeded (as `MemberNames.nameSpecs` seeds it under
    `names.stable`), every stamped call carries its member's hash, and
    swapping the two nodes (so their SpecIds, the order they are walked in)
    gives every member the same kind.
  - With an empty table (`names.stable` off: the legacy numbering, kept until
    step N11), kinds are numbered in first-stamp order, so the same swap gives
    the members each other's numbers: the property above is not vacuous.
  - `MemberNames.nameSpecsWithoutMembers` gives a source lambda with no
    interned key the hash of its holder token, whatever its run-wide id.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test)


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
                        case MemberNames.nameSpecsWithoutMembers (Dict.singleton lam holder) (graph Dict.empty []) (graph Dict.empty []) of
                            Mono.MonoGraph g ->
                                g.lssMemberHashes
                in
                ( hashesFor 5, hashesFor 9 )
                    |> Expect.equal ( Dict.singleton 5 expected, Dict.singleton 9 expected )
        ]



-- ====== FIXTURE MACHINERY ======


m1 : Int
m1 =
    77001


m2 : Int
m2 =
    77002


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


intFn : Mono.LambdaSetAnno -> Mono.MonoType
intFn anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


{-| A node holding a closure of `member` (lambda `uid`, capturing `k`) and a
call of `f` through `member`'s singleton set.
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


{-| The kinds the calls of the graph were stamped with, by the member of their
callee's set.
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


run : Dict Int Int -> List Mono.MonoNode -> Mono.MonoGraph
run hashes nodes =
    Tuple.first (AbiCloning.abiCloningPass False False False (graph hashes nodes))


graph : Dict Int Int -> List Mono.MonoNode -> Mono.MonoGraph
graph hashes nodes =
    Mono.MonoGraph
        { nodes = Array.fromList (List.map Just nodes)
        , main = Mono.StaticMain 0
        , registry =
            { nextId = List.length nodes
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = Array.empty
            , countByGlobal = Kv.empty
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
        , repr = Mono.emptyReprInfo
        }
