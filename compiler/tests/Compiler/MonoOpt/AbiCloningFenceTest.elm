module Compiler.MonoOpt.AbiCloningFenceTest exposing (suite)

{-| Tests for the body check in `Compiler.MonoOpt.AbiCloning` that stops a
call from being stamped with the code of the wrong closure.

The AbiCloning pass looks at calls whose callee's lambda set names exactly one
member, and stamps such a call for fast dispatch: the call then jumps straight
to the code of one representative closure instance of that member, with no
check at run time of which closure actually arrived. Several closure instances
can carry the same member id. If two of them had the same layouts but different
bodies, a stamp would run the representative's body where the other's was
meant. So when the pass stamps a call with one of several closure instances,
the instances in the layout group the call is matched to must agree on their
capture layout and on their body fingerprint. The fingerprint is a
serialization of the closure's info and body in which source regions are left
out, and local names and the closure's own lambda ids are numbered by first
appearance. The types of the expressions in the body are kept, annotations
included. A stamp across two different bodies would show only when the wrong
code ran.

Each of the first five tests runs `AbiCloningRun.abiCloningPass`, with its census
and report switches on, over a graph of one `MonoDefine` node whose body is a
list of three expressions: two closures carrying member 99991 with distinct
lambda ids, each taking one `Int` parameter `x`, and one call that applies a
local `h` to an `Int`, where `h` is a function whose lambda set is the singleton
{99991}. That member id is what links the call to the closures. The graph is not a runnable program:
the list is typed `List Int` whatever it holds, and `h` (and `k` in the second
test) is bound nowhere. Only the counters the pass returns are inspected.

The tests establish:

  - Two closures with no captures whose bodies are both `x`: the call is
    stamped (`dispatchUpgraded` is 1), there is no body or capture-layout
    decline, and the closures form one layout group of more than one instance
    (`multiInstanceGroups` is 1).
  - Two closures with no captures whose bodies are a variable `k` of type
    `Int -> Int`, the arrow annotated with the set {777} in one and {778} in
    the other: nothing is stamped, there is one body decline
    (`declinedBodyMismatch`) and no capture-layout decline, and the closures
    still form one multi-instance group. Bodies that differ only in the member
    an inner annotation names therefore count as different.
  - Two closures with the body `x`, one capturing an `Int` and the other a
    `String`: nothing is stamped, and there is one capture-layout decline
    (`declinedAbiMismatch`) and no body decline. The pass checks capture
    layout before the fingerprint.
  - Two closures with no captures whose bodies are both `Debug.toString x`,
    one call recording a `printType` (`Box Int`, as `EraseWrappers` leaves on
    a call whose argument's wrapper it erased) and one not: nothing is
    stamped, and there is one body decline. Such closures print differently
    though their code is otherwise equal.
  - Two closures with no captures whose bodies are references to the specs 7
    and 8, of one type: nothing is stamped, and there is one body decline. The
    registry has no symbol for either, so bodies that refer to different specs
    count as different even when those have no name. With both bodies a
    reference to spec 7 the call is stamped.
  - The second test's expressions, followed by calls through a two-member set,
    an `LTop` and an `LVar` callee, run once with the report switch on and
    once with it off: with it on, the six report tallies (`declineByMember`,
    `memberReps`, `multiSetSiteHist`, `multiSetMembers`, `topSiteShapes`,
    `varSiteShapes`) are all non-empty; with it off, all six are empty and
    the statistics are otherwise equal to the report-on run's, but for the census of the
    sites with several members, which needs the members' keys, as the report does.

Among what is not tested: what the stamp writes into the call's `CallInfo`;
blocked members; `Char` captures; calls that apply more or fewer arguments
than the callee's first stage, or that reach a partially applied closure;
whether a fingerprint is computed at all in the third test; and the pass with
its census switch off.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The six tests described in the module docstring: one for each of five kinds of
pair of closures, and one for the report switch.
-}
suite : Test
suite =
    Test.describe "Fingerprint fence (AbiCloning)"
        [ Test.test "verbatim clones under one member: multi group, fingerprints agree, site STAMPS" <|
            \() ->
                let
                    stats =
                        statsOf
                            [ mkClosure 1 member [] plainBody plainRet
                            , mkClosure 2 member [] plainBody plainRet
                            , callSite plainRet
                            ]
                in
                Expect.all
                    [ \s -> Expect.equal 1 s.dispatchUpgraded
                    , \s -> Expect.equal 0 s.declinedBodyMismatch
                    , \s -> Expect.equal 0 s.declinedAbiMismatch
                    , \s -> Expect.equal 1 s.multiInstanceGroups
                    ]
                    stats
        , Test.test "E11-shaped pair (inner annotation names a different member): bodyMismatch decline" <|
            \() ->
                let
                    stats =
                        statsOf
                            [ mkClosure 1 member [] (annoBody 777) (annoRet 777)
                            , mkClosure 2 member [] (annoBody 778) (annoRet 778)
                            , callSite (intFn Mono.topLegacy)
                            ]
                in
                Expect.all
                    [ \s -> Expect.equal 0 s.dispatchUpgraded
                    , \s -> Expect.equal 1 s.declinedBodyMismatch
                    , \s -> Expect.equal 0 s.declinedAbiMismatch
                    , \s -> Expect.equal 1 s.multiInstanceGroups
                    ]
                    stats
        , Test.test "capture-layout-divergent pair: abiMismatch (existing fence unchanged)" <|
            \() ->
                let
                    stats =
                        statsOf
                            [ mkClosure 1 member [ ( "c", Mono.MonoLiteral (Mono.LInt 1) Mono.MInt, False ) ] plainBody plainRet
                            , mkClosure 2 member [ ( "c", Mono.MonoLiteral (Mono.LStr "s") Mono.MString, False ) ] plainBody plainRet
                            , callSite plainRet
                            ]
                in
                Expect.all
                    [ \s -> Expect.equal 0 s.dispatchUpgraded
                    , \s -> Expect.equal 0 s.declinedBodyMismatch
                    , \s -> Expect.equal 1 s.declinedAbiMismatch
                    ]
                    stats
        , Test.test "Debug.toString bodies that differ only in their print type: bodyMismatch decline" <|
            \() ->
                let
                    stats =
                        statsOf
                            [ mkClosure 1 member [] (showBody Nothing) Mono.MString
                            , mkClosure 2 member [] (showBody (Just (Mono.mCustom home "Box" [ Mono.MInt ]))) Mono.MString
                            , callSite Mono.MString
                            ]
                in
                Expect.all
                    [ \s -> Expect.equal 0 s.dispatchUpgraded
                    , \s -> Expect.equal 1 s.declinedBodyMismatch
                    , \s -> Expect.equal 1 s.multiInstanceGroups
                    ]
                    stats
        , Test.test "bodies that refer to different specs without symbols: bodyMismatch decline" <|
            \() ->
                let
                    referring first second =
                        statsOf
                            [ mkClosure 1 member [] (Mono.MonoVarGlobal A.zero first Mono.MInt) Mono.MInt
                            , mkClosure 2 member [] (Mono.MonoVarGlobal A.zero second Mono.MInt) Mono.MInt
                            , callSite Mono.MInt
                            ]
                in
                Expect.all
                    [ \_ -> Expect.equal ( 0, 1 ) (outcome (referring 7 8))
                    , \_ -> Expect.equal ( 1, 0 ) (outcome (referring 7 7))
                    ]
                    ()
        , Test.test "the report tallies are filled only with the report switch on" <|
            \() ->
                let
                    exprs =
                        [ mkClosure 1 member [] (annoBody 777) (annoRet 777)
                        , mkClosure 2 member [] (annoBody 778) (annoRet 778)
                        , callSite (intFn Mono.topLegacy)
                        , callThrough (Mono.LSet [ member, member + 1 ])
                        , callThrough Mono.topLegacy
                        , callThrough (Mono.LVar 5)
                        ]

                    on =
                        statsWithSwitches True exprs

                    off =
                        statsWithSwitches False exprs

                    withoutMultiSites instQual =
                        { instQual | multiSites = Dict.empty }

                    tallies s =
                        [ Dict.isEmpty s.declineByMember
                        , Dict.isEmpty s.memberReps
                        , Dict.isEmpty s.multiSetSiteHist
                        , Dict.isEmpty s.multiSetMembers
                        , Dict.isEmpty s.topSiteShapes
                        , Dict.isEmpty s.varSiteShapes
                        ]
                in
                Expect.all
                    [ \_ -> Expect.equal (List.repeat 6 False) (tallies on)
                    , \_ -> Expect.equal (List.repeat 6 True) (tallies off)
                    , \_ ->
                        Expect.equal True
                            ({ on
                                | instQual = withoutMultiSites on.instQual
                                , declineByMember = Dict.empty
                                , memberReps = Dict.empty
                                , multiSetSiteHist = Dict.empty
                                , multiSetMembers = Dict.empty
                                , topSiteShapes = Dict.empty
                                , varSiteShapes = Dict.empty
                             }
                                == { off | instQual = withoutMultiSites off.instQual }
                            )
                    ]
                    ()
        ]



-- ====== FIXTURE MACHINERY ======


{-| The member id that both closures in every test carry and that the call's
lambda set names. The value itself is arbitrary.
-}
member : Int
member =
    99991


{-| The module named in the closures' lambda ids.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| Returns the type `Int -> Int` with `anno` as its arrow's lambda-set
annotation.
-}
intFn : Mono.LambdaSetAnno -> Mono.MonoType
intFn anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


{-| The closure body of the first and third tests: the parameter `x`, an `Int`.
-}
plainBody : Mono.MonoExpr
plainBody =
    Mono.MonoVarLocal "x" Mono.MInt


{-| The return type of the closures and of the call in the first and third
tests.
-}
plainRet : Mono.MonoType
plainRet =
    Mono.MInt


{-| Returns the second test's closure body: a variable `k` of type `Int -> Int`
whose arrow carries the singleton set {`mid`}. Bodies built with different
`mid` have the same layout but different fingerprints.
-}
annoBody : Int -> Mono.MonoExpr
annoBody mid =
    Mono.MonoVarLocal "k" (intFn (Mono.LSet [ mid ]))


{-| Returns the type of `annoBody mid`, used as the second test's closure
return type.
-}
annoRet : Int -> Mono.MonoType
annoRet mid =
    intFn (Mono.LSet [ mid ])


{-| Returns the closure body `Debug.toString x` for the fourth test, whose call
records `printType`: the type it prints, from before `EraseWrappers` erased a
wrapper (`Box Int` printed as `Box 1`, plain `Int` as `1`). Bodies that differ
only there have the same layout but print differently.
-}
showBody : Maybe Mono.MonoType -> Mono.MonoExpr
showBody printType =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" "Debug" "toString" (Mono.mFunction Mono.topLegacy [ Mono.MInt ] Mono.MString))
        [ Mono.MonoVarLocal "x" Mono.MInt ]
        Mono.MString
        (let
            ci =
                Mono.defaultCallInfo
         in
         { ci | printType = printType }
        )


{-| Builds a closure that takes one `Int` parameter `x`, with lambda id `uid`
in `home`, member `mid`, and the given captures and body. Its type is
`Int -> retTy` with the singleton set {`mid`} on the arrow. The pass reads an
instance's return layout from its body, not from this type, so `retTy` should
be the body's type.
-}
mkClosure : Int -> Int -> List ( String, Mono.MonoExpr, Bool ) -> Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
mkClosure uid mid captures body retTy =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Nothing
        , lssMember = Just mid
        , captures = captures
        , params = [ ( "x", Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (Mono.mFunction (Mono.LSet [ mid ]) [ Mono.MInt ] retTy)


{-| Builds the call: a local `h` of type `Int -> retTy`, whose arrow carries
the singleton set {`member`}, applied to the literal 1, with the default
`CallInfo`, which holds no stamp.
-}
callSite : Mono.MonoType -> Mono.MonoExpr
callSite retTy =
    Mono.MonoCall A.zero
        (Mono.MonoVarLocal "h" (Mono.mFunction (Mono.LSet [ member ]) [ Mono.MInt ] retTy))
        [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
        retTy
        Mono.defaultCallInfo


{-| Builds a call of a local `g` of type `Int -> Int` whose arrow carries
`anno`, applied to the literal 1.
-}
callThrough : Mono.LambdaSetAnno -> Mono.MonoExpr
callThrough anno =
    Mono.MonoCall A.zero
        (Mono.MonoVarLocal "g" (intFn anno))
        [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
        Mono.MInt
        Mono.defaultCallInfo


{-| Returns how many calls were stamped, and how many were declined because the
bodies differ.
-}
outcome : AbiCloning.AbiCloningStats -> ( Int, Int )
outcome stats =
    ( stats.dispatchUpgraded, stats.declinedBodyMismatch )


{-| Returns the pass's counters for a graph holding the given expressions. It
is another name for `statsWithFence`.
-}
statsOf : List Mono.MonoExpr -> AbiCloning.AbiCloningStats
statsOf =
    statsWithFence


{-| Returns the counters from `AbiCloningRun.abiCloningPass`, run with its census
and report switches on, over a graph whose one node is a `MonoDefine` of a list
of `exprs` typed `List Int`. The rewritten graph is dropped. The registry is empty, no
member is blocked or has an origin, and the node is the home of `member`, so the closures
in `exprs` are all the pass has to resolve a call against.
-}
statsWithFence : List Mono.MonoExpr -> AbiCloning.AbiCloningStats
statsWithFence =
    statsWithSwitches True


{-| Returns the counters `statsWithFence` returns, with the census on and the
report switch set to `report`.
-}
statsWithSwitches : Bool -> List Mono.MonoExpr -> AbiCloning.AbiCloningStats
statsWithSwitches report exprs =
    Tuple.second
        (AbiCloningRun.abiCloningPass
            Nothing
            { reverseWalk = False, census = True, report = report, stableKinds = False }
            (Mono.MonoGraph
                { nodes =
                    Array.fromList
                        [ Just
                            (Mono.MonoDefine
                                (Mono.MonoList A.zero exprs (Mono.mList Mono.MInt))
                                (Mono.mList Mono.MInt)
                            )
                        ]
                , main = Mono.StaticMain 0
                , registry =
                    { nextId = 0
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
                , lssMemberHashes = Dict.empty
                , nameCensus = Dict.empty
                , listCallbacks = Dict.empty
                , memberHomes = Dict.singleton member 0
                , lambdaFacts = Mono.noLambdaFacts
                , loaded = Loaded.everything
                , repr = Mono.emptyReprInfo
                }
            )
        )
