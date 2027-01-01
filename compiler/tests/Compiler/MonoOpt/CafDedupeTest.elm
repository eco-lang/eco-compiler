module Compiler.MonoOpt.CafDedupeTest exposing (suite)

{-| Tests for `Compiler.MonoOpt.CafDedupeRun`, the pass that merges top-level
`MonoDefine` definitions whose types are equal and whose bodies are equal apart
from source regions. Without them, a change to the pass could merge two
definitions that differ, leave a reference pointing at a definition it has
removed, or stop after one round when a merge has made two further definitions
equal.

A spec is one node of a `MonoGraph`, numbered by its position in the node
array. When the pass finds a group of equal `MonoDefine` specs, it keeps the one
with the least symbol (`StableNames.symbolOf`), the _canonical_ spec, and removes
the others, the _victims_, by setting their node to `Nothing`. References to a
victim written as `MonoVarGlobal` in expressions, and the graph's flags init
(`flagsDecoder`) and `main`, are redirected to the canonical spec. The fixtures
have no stable symbols, except in one test, and the symbols they get instead sort
as their spec numbers.

The fixtures are small graphs built by hand with `mkGraph`. Most of their specs
are thunks: definitions of type `String` whose body calls the kernel
`String.repeat` with `3` and a string literal, so two thunks are equal exactly
when their literals are. The kernel functions `String.repeat` and
`String.append` are both given the type `String -> String`, which is the real
type of neither, and every registry entry is typed `String` whatever its node's
type; the tests do not depend on either.

The tests establish:

  - On `testGraph`, after `run`: the stats report one group, one removed spec
    and one rewritten reference; the node array still has four entries; spec 2
    is `Nothing`; spec 0 is still a `MonoDefine`; the closure in spec 3 now
    refers to spec 0; the graph's `flagsDecoder` is `Just 0`; and the port is
    unchanged. Because the count of rewritten references is one, the
    `flagsDecoder` field is not counted in it.
  - On `distinctGraph`, two thunks with different literals, no group is found
    and nothing is removed.
  - On `typeSplitGraph`, two specs with the same body but different declared
    types, no group is found and nothing is removed.
  - Running the pass a second time on its own result for `testGraph` removes
    nothing.
  - On `cascadeGraph`, the stats report two groups, two removed specs and at
    least two rounds, and specs 1 and 3 are `Nothing`.
  - On `testGraph` with stable symbols under which spec 2's sorts before spec
    0's, spec 2 is kept and spec 0 removed: the choice follows the symbols,
    not the SpecIds.

Among what is not tested: the redirection of `main`;
references inside closure captures, `let`s, `case`s and other expression forms
besides a call inside a closure body and, in the cascade test, a reference that
is a whole definition body; a group of more than two equal specs; bodies that
differ only in their source regions; the cap on the number of rounds and the
exact round count; and whether the canonical spec's body is unchanged.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.MonoOpt.CafDedupeRun as CafDedupeRun
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The tests of the dedupe pass described in the module docstring.
-}
suite : Test
suite =
    Test.describe "CafDedupe"
        [ Test.test "the canonical spec is the least symbol, not the smallest SpecId" <|
            \_ ->
                let
                    (Mono.MonoGraph g0) =
                        testGraph

                    reg =
                        g0.registry

                    ( Mono.MonoGraph g1, _ ) =
                        CafDedupeRun.run (Mono.MonoGraph { g0 | registry = { reg | symbols = Array.fromList [ "M_z_$_9", "M_c_$_1", "M_a_$_5", "M_k_$_2" ] } })
                in
                Expect.equal ( True, True )
                    ( Array.get 0 g1.nodes == Just Nothing
                    , case Array.get 2 g1.nodes of
                        Just (Just (Mono.MonoDefine _ _)) ->
                            True

                        _ ->
                            False
                    )
        , Test.test "identical thunks merge onto the lowest specId; refs and the flags init remap" <|
            \_ ->
                let
                    ( Mono.MonoGraph g1, stats ) =
                        CafDedupeRun.run testGraph
                in
                Expect.all
                    [ \_ -> Expect.equal 1 stats.groups
                    , \_ -> Expect.equal 1 stats.removed

                    -- Only the reference inside spec 3 is counted; the flags
                    -- init is a field of the graph, not an expression.
                    , \_ -> Expect.equal 1 stats.refsRewritten
                    , \_ ->
                        Expect.equal 4 (Array.length g1.nodes)
                    , \_ ->
                        case Array.get 2 g1.nodes of
                            Just Nothing ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected victim spec 2 nulled out"
                    , \_ ->
                        case Array.get 0 g1.nodes of
                            Just (Just (Mono.MonoDefine _ _)) ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected canonical spec 0 intact"
                    , \_ ->
                        case Array.get 3 g1.nodes of
                            Just (Just (Mono.MonoDefine (Mono.MonoClosure _ (Mono.MonoCall _ _ [ Mono.MonoVarGlobal _ 0 _, Mono.MonoVarLocal _ _ ] _ _) _) _)) ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected node 3 arg remapped to MonoVarGlobal 0"
                    , \_ -> Expect.equal (Just 0) g1.flagsDecoder
                    , \_ -> Expect.equal [ testPort ] g1.ports
                    ]
                    ()
        , Test.test "different bodies do not merge" <|
            \_ ->
                let
                    ( _, stats ) =
                        CafDedupeRun.run distinctGraph
                in
                Expect.equal ( 0, 0 ) ( stats.groups, stats.removed )
        , Test.test "different types do not merge even with equal bodies" <|
            \_ ->
                let
                    ( _, stats ) =
                        CafDedupeRun.run typeSplitGraph
                in
                Expect.equal ( 0, 0 ) ( stats.groups, stats.removed )
        , Test.test "idempotent: re-running the deduped graph removes nothing" <|
            \_ ->
                let
                    ( g1, _ ) =
                        CafDedupeRun.run testGraph

                    ( _, stats2 ) =
                        CafDedupeRun.run g1
                in
                Expect.equal 0 stats2.removed
        , Test.test "cascade: aliases of merged specs merge on a later round" <|
            \_ ->
                let
                    ( Mono.MonoGraph g1, stats ) =
                        CafDedupeRun.run cascadeGraph
                in
                Expect.all
                    [ -- Round 1 merges spec 1 into spec 0, after which
                      -- specs 2 and 3 both refer to spec 0; round 2 merges
                      -- spec 3 into 2.
                      \_ -> Expect.equal 2 stats.groups
                    , \_ -> Expect.equal 2 stats.removed
                    , \_ -> Expect.atLeast 2 stats.rounds
                    , \_ ->
                        case ( Array.get 1 g1.nodes, Array.get 3 g1.nodes ) of
                            ( Just Nothing, Just Nothing ) ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected specs 1 and 3 nulled out"
                    ]
                    ()
        ]



-- ====== SYNTHETIC GRAPHS ======


{-| The module every global and lambda in the fixtures is named in.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| The `String` type, which every thunk has.
-}
strTy : Mono.MonoType
strTy =
    Mono.MString


{-| The function type from `String` to `String`, used for the kernel functions,
for the closure in `consumerNode`, and as the declared type of the second spec
in `typeSplitGraph`.
-}
fnTy : Mono.MonoType
fnTy =
    Mono.mFunction Mono.topLegacy [ strTy ] strTy


{-| Builds the body of a thunk: a call of the kernel `String.repeat` with `3`
and the string literal `lit`.
-}
thunkBody : String -> Mono.MonoExpr
thunkBody lit =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" "String" "repeat" fnTy)
        [ Mono.MonoLiteral (Mono.LInt 3) Mono.MInt
        , Mono.MonoLiteral (Mono.LStr lit) strTy
        ]
        strTy
        Mono.defaultCallInfo


{-| Builds a thunk: a definition of type `String` whose body is `thunkBody lit`.
-}
thunkNode : String -> Mono.MonoNode
thunkNode lit =
    Mono.MonoDefine (thunkBody lit) strTy


{-| Builds a definition whose value is the closure `\x -> String.append g x`,
where `g` is a reference to spec `refId`. The reference sits in the closure's
body, not among its captures, which are empty.
-}
consumerNode : Int -> Mono.MonoNode
consumerNode refId =
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home 0
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "x", strTy ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            (Mono.MonoCall A.zero
                (Mono.MonoVarKernel A.zero "Elm" "String" "append" fnTy)
                [ Mono.MonoVarGlobal A.zero refId strTy
                , Mono.MonoVarLocal "x" strTy
                ]
                strTy
                Mono.defaultCallInfo
            )
            fnTy
        )
        fnTy


{-| Builds a registry for `n` specs, in which spec `i` is the global `g<i>` of
`home` at type `String`. The forward mapping and the per-global counts are
empty.
-}
baseRegistry : Int -> Mono.SpecializationRegistry
baseRegistry n =
    { nextId = n
    , mapping = Mono.specKeyMapEmpty
    , reverseMapping =
        Array.fromList
            (List.map
                (\i -> Just ( Mono.Global home ("g" ++ String.fromInt i), strTy ))
                (List.range 0 (n - 1))
            )
    , countByGlobal = Kv.empty
    , lambdaPlaces = Dict.empty
    , unfiled = Array.empty
    , unitModules = Dict.empty
    , symbols = Array.empty
    }


{-| Builds a graph from its nodes and ports, with a registry from
`baseRegistry` sized to the nodes, a `main` of spec 0 and no flags decoder. The other
tables are empty, and the next lambda index is 1.
-}
mkGraph : List (Maybe Mono.MonoNode) -> List Mono.PortRegistration -> Mono.MonoGraph
mkGraph nodes ports =
    Mono.MonoGraph
        { nodes = Array.fromList nodes
        , main = Mono.StaticMain 0
        , registry = baseRegistry (List.length nodes)
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 1
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = ports
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }


{-| A graph of four specs and one port. Specs 0 and 2 are equal thunks, spec 1
is a thunk with a different literal, and spec 3 is a closure whose body refers
to spec 2. The flags init is spec 2. With the symbols the graph has here, spec 0
is canonical and spec 2 its victim.
-}
testGraph : Mono.MonoGraph
testGraph =
    case
        mkGraph
            [ Just (thunkNode "ab")
            , Just (thunkNode "cd")
            , Just (thunkNode "ab")
            , Just (consumerNode 2)
            ]
            [ testPort ]
    of
        Mono.MonoGraph g ->
            Mono.MonoGraph { g | flagsDecoder = Just 2 }


{-| The incoming port of `testGraph`, which names no spec.
-}
testPort : Mono.PortRegistration
testPort =
    { name = "p", key = "p", incoming = True, payloadType = Mono.MString }


{-| A graph of two thunks with different literals, which the pass must not
merge.
-}
distinctGraph : Mono.MonoGraph
distinctGraph =
    mkGraph
        [ Just (thunkNode "ab")
        , Just (thunkNode "cd")
        ]
        []


{-| A graph of two specs with the same body, a reference to the kernel
`String.empty`, declared at different types: one `String`, the other a
function type. Definitions of different types may have different layouts, so
the pass must not merge them; it uses equality of the declared type to rule
that out.
-}
typeSplitGraph : Mono.MonoGraph
typeSplitGraph =
    mkGraph
        [ Just (Mono.MonoDefine (Mono.MonoVarKernel A.zero "Elm" "String" "empty" strTy) strTy)
        , Just (Mono.MonoDefine (Mono.MonoVarKernel A.zero "Elm" "String" "empty" strTy) fnTy)
        ]
        []


{-| A graph in which one merge makes two further specs equal. Specs 0 and 1 are
equal thunks. Spec 2 is defined as a reference to spec 0 and spec 3 as a
reference to spec 1, so specs 2 and 3 differ until spec 1 has been merged into
spec 0 and the reference in spec 3 redirected.
-}
cascadeGraph : Mono.MonoGraph
cascadeGraph =
    mkGraph
        [ Just (thunkNode "ab")
        , Just (thunkNode "ab")
        , Just (Mono.MonoDefine (Mono.MonoVarGlobal A.zero 0 strTy) strTy)
        , Just (Mono.MonoDefine (Mono.MonoVarGlobal A.zero 1 strTy) strTy)
        ]
        []
