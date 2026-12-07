module Compiler.MonoOpt.AbiCloning exposing
    ( AbiCloningStats, abiCloningPass, renderCallbackCensus
    , Fingerprint, instanceFingerprint, peelStages
    )

{-| Lets a call through a closure value jump straight to the closure's code when
the pass can prove which closure arrives there, and leaves every other call on
generic dispatch.

Each arrow in a monomorphized type carries a lambda-set annotation naming the
functions, called _members_, that may flow through it (see
`Compiler.IR.Mono`). When the outermost arrow of a call's callee type
is annotated with an `LSet` of exactly one member, the call is a _singleton
site_: only that member can arrive there. Knowing the member is not yet enough
to call its code. One source lambda becomes many closures in the graph, its
_instances_, one per specialization or inlined copy, and they may differ in the
types of their parameters, return value and captures. The pass looks for an
instance that whatever arrives at the site must be interchangeable with, and
_stamps_ the call's `CallInfo` with it: `closureKind`, `captureAbi`,
`fastEvaluator`, `fastEvaluatorSpec` and, for a partial application,
`fastPapPrefix`, with the meanings `Mono.CallInfo` gives them. A stamp is
trusted, not checked when the program runs, so a wrong one is a silent
miscompile. Each rule below makes the pass decline when interchangeability is
not proven, and a declined call keeps its `CallInfo` as it was.

The pass works in two halves.

The first builds an index of instances by member. A closure counts against the
member in its `lssMember`, or else its source lambda's id. A closure with
neither, whose own type names a single member, has an _adopted_ identity: it
claims the member without being a copy of the member's code, so it _blocks_
the member, and so does being listed in the graph's `lssBlockedMembers`. A
blocked member's sites are never stamped or rewritten. A member's instances are
divided into _layout groups_, whose instances have the same parameter and
return types apart from arrow annotations (`Mono.eqLayout`). The first instance
of a group in node order is its _representative_, the one a stamp names. A
group is stamped only while every instance in it has the representative's
capture types, apart from arrow annotations, there is no `Char` capture, and
every instance with another lambda id has the representative's
_fingerprint_. The fingerprint (`instanceFingerprint`) is a rendering of a
closure, as text with its types held apart, in which the details that differ
between copies of the same code are left out or renumbered.

The second half walks the graph and decides each call. Only nodes that contain
a singleton site are walked; the others are kept as they are. At a singleton
site whose member has instances, the argument count is compared with the
callee type. A call that supplies exactly the parameters of a group is stamped
with its representative, directly or after flattening a curried callee type. A
call that supplies more is stamped for the first stage alone when only that
matches, and a callee that is an instance partially applied to some arguments
is stamped as such. At a singleton site whose member has no instance, the
member's origin in the graph's `lssMemberOrigins` can still name a target. A
call through a local variable to a global function or a constructor, supplying
all of its arguments, is rewritten to call the one specialization of that
global whose type matches, and a call through a partial application of a global
is stamped with that global's specialization. The match must be unique: two
specializations of one global with the same layout can compute different
functions. Sites whose annotation is any other `LSet`, an `LTop`, an `LVar` or
an `LPartial` are never stamped.

Most of the rest of the module is the census: the counts in `AbiCloningStats`,
and, when the pass runs with `census` on, tallies keyed by text that attribute
each outcome to the specialization containing the site. The census changes no
decision.


# API

@docs AbiCloningStats, abiCloningPass, renderCallbackCensus
@docs Fingerprint, instanceFingerprint, peelStages

-}

import Array
import Compiler.Core.Annotation exposing (Region)
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.Package as Pkg
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Set exposing (Set)



-- ============================================================================
-- ====== STATS ======
-- ============================================================================


{-| The counts the pass reports about the calls it saw and what it did with each.

Only calls in nodes that contain at least one singleton site are seen, and none
at all when the graph has no closure, no member listed as blocked and no member
origin, in which case every count is zero.

Stamps: `dispatchUpgraded` counts sites stamped with an instance whose
parameters the call supplies exactly, either as the callee type's first stage
or after flattening a curried callee type (the latter also counted in
`instQual.flatStamped`). `stampedStaged` counts sites supplying more arguments
than the first stage, stamped for that stage. `stampedPapPrefix` counts sites
whose callee is an instance partially applied, and `stampedPapGlobal` sites
whose callee is a global function partially applied.

Declines at a member in the index (one with instances, or one that is blocked):
`declinedBlocked` for a blocked member. `declinedShape` for a site no layout
group fits, or whose fitting group has a `Char` capture or `Char` prefix, split
into `declinedShapeArity` (itself split into `Under` and `Over` by how
the argument count compares with the callee type's first stage),
`declinedShapeBucketMiss`, `declinedShapeLayout` and `declinedShapeChar`, so
that the parts add up to the whole.
`declinedAbiMismatch` counts sites whose group's capture types disagree, and
`declinedBodyMismatch` sites whose group's fingerprints disagree.

Sites whose member is not in the index (it has no instance and is not blocked):
`devirtPost.fn` and `devirtPost.ctor` count calls rewritten to call a function
or constructor specialization directly. `declinedNoInstance` counts the others
that were not stamped, among them `devirtPost.noSpec`, where no specialization
matched, and `devirtPost.ambiguous`, where no single one did.
`devirtPost.partialDeclined` counts `LPartial` sites, which are never stamped.

`multiInstanceGroups` counts layout groups holding two or more distinct lambda
ids. `blockedMembers` lists the blocked members in ascending order, each with
the adopted closure that blocked it, or `Nothing` when the graph listed it as
blocked.

Collected only when the pass runs with `report`: `declineByMember` counts the declines at each member
in the index (one with instances, or one that is blocked), and `memberReps`
gives the group representatives of the members appearing there or in a set of
several members. `multiSetSiteHist` counts sites by the size of a set that is
not a singleton, and `multiSetMembers` counts each member's appearances in such
sets. `topSiteShapes` and `varSiteShapes` count `LTop` and `LVar` sites by the
form of the callee expression.

`instQual` holds tallies keyed by text, filled only when the pass runs with
`census`: `byHost` counts outcomes by the global containing the site, `shape`
the over-applying declines, `niGuard` the reasons sites without an instance were
turned away, `absentL` rows per site and per member, and `multiSites` the
make-up of sets of other than one member. `flatStamped` is counted whether or
not `census` is on.

Callback arguments of the JsArray template kernels (`stampCallbackArg`):
`callbackStamped` counts those stamped with a lambda instance, `callbackSpec`
those stamped with a global's specialization, and `callbackDeclined` the rest.

`templateCallbacks` counts every template callback, call-site and List spec-body
alike, by `<template>|<outcome>` (`callbackOutcome`), and `siteDeclines` the
singleton call sites `postSettleTarget` turned away, by reason (`reasonKey`).
Both are counted whether or not `census` is on (plans/eco-span-06 phase 0).

-}
type alias AbiCloningStats =
    { dispatchUpgraded : Int
    , stampedPapPrefix : Int
    , stampedPapGlobal : Int
    , stampedStaged : Int
    , declinedBlocked : Int
    , declinedNoInstance : Int
    , declinedShape : Int
    , declinedShapeArity : Int
    , declinedShapeArityUnder : Int
    , declinedShapeArityOver : Int
    , declinedShapeBucketMiss : Int
    , declinedShapeLayout : Int
    , declinedShapeChar : Int
    , declinedAbiMismatch : Int
    , declinedBodyMismatch : Int
    , devirtPost : { fn : Int, ctor : Int, noSpec : Int, partialDeclined : Int, ambiguous : Int }
    , multiInstanceGroups : Int
    , declineByMember : Dict Int Int
    , memberReps : Dict Int (List Mono.LambdaId)
    , multiSetSiteHist : Dict Int Int
    , multiSetMembers : Dict Int Int
    , topSiteShapes : Dict String Int
    , varSiteShapes : Dict String Int
    , instQual : { byHost : Dict String Int, flatStamped : Int, shape : Dict String Int, niGuard : Dict String Int, absentL : Dict String Int, multiSites : Dict String Int }
    , blockedMembers : List ( Int, Maybe Mono.LambdaId )
    , callbackStamped : Int
    , callbackSpec : Int
    , callbackDeclined : Int
    , templateCallbacks : Dict String Int
    , siteDeclines : Dict String Int
    }


{-| Statistics with every count zero and every tally empty.
-}
emptyStats : AbiCloningStats
emptyStats =
    { dispatchUpgraded = 0
    , stampedPapPrefix = 0
    , stampedPapGlobal = 0
    , stampedStaged = 0
    , declinedBlocked = 0
    , declinedNoInstance = 0
    , declinedShape = 0
    , declinedShapeArity = 0
    , declinedShapeArityUnder = 0
    , declinedShapeArityOver = 0
    , declinedShapeBucketMiss = 0
    , declinedShapeLayout = 0
    , declinedShapeChar = 0
    , declinedAbiMismatch = 0
    , declinedBodyMismatch = 0
    , devirtPost = { fn = 0, ctor = 0, noSpec = 0, partialDeclined = 0, ambiguous = 0 }
    , multiInstanceGroups = 0
    , declineByMember = Dict.empty
    , memberReps = Dict.empty
    , multiSetSiteHist = Dict.empty
    , multiSetMembers = Dict.empty
    , topSiteShapes = Dict.empty
    , varSiteShapes = Dict.empty
    , instQual = { byHost = Dict.empty, flatStamped = 0, shape = Dict.empty, niGuard = Dict.empty, absentL = Dict.empty, multiSites = Dict.empty }
    , blockedMembers = []
    , callbackStamped = 0
    , callbackSpec = 0
    , callbackDeclined = 0
    , templateCallbacks = Dict.empty
    , siteDeclines = Dict.empty
    }



-- ============================================================================
-- ====== INSTANCE INDEX ======
-- ============================================================================


{-| What the index holds for one member: whether its sites may be stamped, and its
instances in layout groups.

`buckets` files the groups under `siteFingerprint` keys. One key can cover
several groups, which `Mono.eqLayout` tells apart. A blocked member has no
buckets.

-}
type alias MemberInfo =
    { blocked : Bool
    , blockedBy : Maybe Mono.LambdaId -- the adopted closure that blocked it; Nothing when the graph lists it
    , buckets : Dict String (List LayoutGroup)
    }


{-| The instances of one member that share a parameter and return layout, with what
is known about whether a stamp naming `rep` is right for all of them.

`rep` is the first instance in node order and is the one a stamp names.
`unanimous` is whether every instance's capture types equal `rep`'s apart from
arrow annotations, and `charFree` whether `rep` has no `Char` capture.
`fpUnanimous` is whether every instance with a lambda id other than `rep`'s has
`rep`'s fingerprint; it is kept up to date only while it and `unanimous` are
both `True`, and once either is `False` the group is never stamped.
`paramCount` is the number of `rep`'s parameters.

-}
type alias LayoutGroup =
    { rep : Instance
    , paramCount : Int
    , unanimous : Bool
    , charFree : Bool
    , multi : Bool -- statistics only
    , fpUnanimous : Bool
    , repFp : Maybe Fingerprint -- computed on first need
    , count : Int -- statistics only
    }


{-| One closure as the index records it: its lambda id, its capture, parameter and
return types, its header and body for the fingerprint, and `topLevelSpec`.

`topLevelSpec` is the SpecId whose function this closure is emitted as, set
when the closure is the capture-free top-level expression of a definition or
port node, and `Nothing` otherwise (see `fastEvaluatorSpec` on `Mono.CallInfo`).

-}
type alias Instance =
    { lambdaId : Mono.LambdaId
    , captureTypes : List Mono.MonoType
    , paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , info : Mono.ClosureInfo
    , body : Mono.MonoExpr
    , topLevelSpec : Maybe Mono.SpecId
    }


{-| The depth to which `siteFingerprint` renders each type. Layouts that agree to
this depth share a bucket key and are told apart by a full `Mono.eqLayout`
comparison, so a shared key costs a comparison, not a wrong stamp.
-}
fingerprintDepth : Int
fingerprintDepth =
    4


{-| Returns the bucket key for parameter types `params` and return type `ret`: each
type's `Mono.shallowLayoutKey` to `fingerprintDepth`.
-}
siteFingerprint : List Mono.MonoType -> Mono.MonoType -> String
siteFingerprint params ret =
    String.join "," (List.map (Mono.shallowLayoutKey fingerprintDepth) params)
        ++ "->"
        ++ Mono.shallowLayoutKey fingerprintDepth ret


{-| Builds the instance index of a graph, by member id. Nodes are walked in SpecId
order, which decides each layout group's representative. Members the graph
lists as blocked are not added here.
-}
collectInstances : Mono.MonoGraph -> Dict Int MemberInfo
collectInstances (Mono.MonoGraph record) =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                case maybeNode of
                    Just node ->
                        ( specId + 1, collectNode specId node acc )

                    Nothing ->
                        ( specId + 1, acc )
            )
            ( 0, Dict.empty )
            record.nodes
        )


{-| Adds the closures of one node to the index. When a `MonoDefine` or port node's
whole expression is a closure, that closure is offered `specId` as its
`topLevelSpec` (see `collectRoot`). A `MonoTailFunc`'s expression is its body,
so a closure there is a nested one.
-}
collectNode : Mono.SpecId -> Mono.MonoNode -> Dict Int MemberInfo -> Dict Int MemberInfo
collectNode specId node acc =
    case node of
        Mono.MonoDefine expr _ ->
            collectRoot specId expr acc

        Mono.MonoPortIncoming expr _ ->
            collectRoot specId expr acc

        Mono.MonoPortOutgoing expr _ ->
            collectRoot specId expr acc

        Mono.MonoTailFunc _ expr _ ->
            collectGo expr acc

        Mono.MonoCtor _ _ _ ->
            acc

        Mono.MonoEnum _ _ _ _ ->
            acc

        Mono.MonoExtern _ ->
            acc

        Mono.MonoManagerLeaf _ _ ->
            acc


{-| Adds the closures in the whole expression of the node `specId` to the
index. When the expression is itself a closure, it is offered `specId` as its
`topLevelSpec`, which `collectClosure` keeps only for a capture-free closure.
-}
collectRoot : Mono.SpecId -> Mono.MonoExpr -> Dict Int MemberInfo -> Dict Int MemberInfo
collectRoot specId expr acc =
    case expr of
        Mono.MonoClosure closureInfo body tipe ->
            collectClosure (Just specId) closureInfo body tipe acc

        _ ->
            collectGo expr acc


{-| Returns the expression a definition, tail function or port node holds, or
nothing for the other kinds of node.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine expr _ ->
            [ expr ]

        Mono.MonoTailFunc _ expr _ ->
            [ expr ]

        Mono.MonoPortIncoming expr _ ->
            [ expr ]

        Mono.MonoPortOutgoing expr _ ->
            [ expr ]

        Mono.MonoCtor _ _ _ ->
            []

        Mono.MonoEnum _ _ _ _ ->
            []

        Mono.MonoExtern _ ->
            []

        Mono.MonoManagerLeaf _ _ ->
            []


{-| Adds every closure in `expr`, at any depth, to the index as a nested closure.
-}
collectGo : Mono.MonoExpr -> Dict Int MemberInfo -> Dict Int MemberInfo
collectGo expr acc =
    case expr of
        Mono.MonoClosure closureInfo body tipe ->
            collectClosure Nothing closureInfo body tipe acc

        Mono.MonoCall _ func args _ _ ->
            List.foldl collectGo (collectGo func acc) args

        Mono.MonoTailCall _ args _ ->
            List.foldl (\( _, e ) a -> collectGo e a) acc args

        Mono.MonoIf branches final _ ->
            collectGo final (List.foldl (\( c, t ) a -> collectGo t (collectGo c a)) acc branches)

        Mono.MonoLet def body _ ->
            case detectMutualRecGroup def body of
                Just ( members, restBody ) ->
                    let
                        memberSet =
                            Set.fromList (List.map .name members)

                        orderCaptures captures =
                            let
                                ( nonSibling, sibling ) =
                                    List.partition
                                        (\( _, captureExpr, _ ) ->
                                            case captureExpr of
                                                Mono.MonoVarLocal refName _ ->
                                                    not (Set.member refName memberSet)

                                                _ ->
                                                    True
                                        )
                                        captures
                            in
                            nonSibling ++ sibling

                        accMembers =
                            List.foldl
                                (\m a ->
                                    let
                                        ci =
                                            m.closureInfo
                                    in
                                    collectClosure Nothing { ci | captures = orderCaptures ci.captures } m.lambdaBody m.monoType a
                                )
                                acc
                                members
                    in
                    collectGo restBody accMembers

                Nothing ->
                    collectGo body (collectGoDef def acc)

        Mono.MonoDestruct _ inner _ ->
            collectGo inner acc

        Mono.MonoCase _ _ decider jumps _ ->
            List.foldl (\( _, e ) a -> collectGo e a) (collectGoDecider decider acc) jumps

        Mono.MonoList _ items _ ->
            List.foldl collectGo acc items

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( _, e ) a -> collectGo e a) acc fields

        Mono.MonoRecordAccess inner _ _ ->
            collectGo inner acc

        Mono.MonoRecordUpdate record updates _ ->
            List.foldl (\( _, e ) a -> collectGo e a) (collectGo record acc) updates

        Mono.MonoTupleCreate _ elements _ ->
            List.foldl collectGo acc (Mono.tupleToList elements)

        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoVarLocal _ _ ->
            acc

        Mono.MonoVarGlobal _ _ _ ->
            acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoAccessorValue _ _ _ ->
            acc


{-| Adds one closure, of type `tipe`, and every closure in its captures and
body, to the index.

`topLevelSpec` is recorded on the instance only when the closure has no
captures. A closure with an adopted identity replaces its member's entry with a
blocked one and no groups, and a closure of a member that is already blocked is
ignored.

-}
collectClosure : Maybe Mono.SpecId -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Dict Int MemberInfo -> Dict Int MemberInfo
collectClosure topLevelSpec closureInfo body tipe acc =
    let
        emittedSpec =
            if List.isEmpty closureInfo.captures then
                topLevelSpec

            else
                Nothing

        acc1 =
            case instanceMember closureInfo tipe of
                Just ( m, isAdopted ) ->
                    if isAdopted then
                        Dict.insert m { blocked = True, blockedBy = Just closureInfo.lambdaId, buckets = Dict.empty } acc

                    else
                        Dict.update m
                            (\present ->
                                case present of
                                    Just mi ->
                                        if mi.blocked then
                                            present

                                        else
                                            Just { mi | buckets = insertInstance emittedSpec closureInfo body mi.buckets }

                                    Nothing ->
                                        Just { blocked = False, blockedBy = Nothing, buckets = insertInstance emittedSpec closureInfo body Dict.empty }
                            )
                            acc

                Nothing ->
                    acc

        acc2 =
            List.foldl (\( _, e, _ ) a -> collectGo e a) acc1 closureInfo.captures
    in
    collectGo body acc2


{-| Adds the closures inside a let definition's expression to the index.
-}
collectGoDef : Mono.MonoDef -> Dict Int MemberInfo -> Dict Int MemberInfo
collectGoDef def acc =
    case def of
        Mono.MonoDef _ e ->
            collectGo e acc

        Mono.MonoTailDef _ _ e ->
            collectGo e acc


type alias MutualClosureBinding =
    { name : Name
    , closureInfo : Mono.ClosureInfo
    , lambdaBody : Mono.MonoExpr
    , monoType : Mono.MonoType
    }


{-| Mirrors `GenerateMlir.Expr.detectMutualRecGroup` so `AbiCloning` computes
`captureTypes` in the exact same `nonSibling ++ sibling` slot order that
`generateLetGroup` uses for `$cap` evaluators and `eco.papCreateGroup`.
-}
detectMutualRecGroup : Mono.MonoDef -> Mono.MonoExpr -> Maybe ( List MutualClosureBinding, Mono.MonoExpr )
detectMutualRecGroup def body =
    case classifyMutualClosureDef def of
        Nothing ->
            Nothing

        Just firstClosure ->
            let
                ( followingDefs, finalBody ) =
                    splitLetChain body

                ( closureWindow, tailAfterWindow ) =
                    collectClosurePrefix (def :: followingDefs)

                boundSet =
                    Set.fromList (List.map .name closureWindow)

                forwardGraph =
                    List.foldl
                        (\cb acc ->
                            Dict.insert cb.name
                                (closureSiblingRefs boundSet cb.name cb.closureInfo)
                                acc
                        )
                        Dict.empty
                        closureWindow

                scc =
                    computeMutualSCC boundSet forwardGraph firstClosure.name

                sccSize =
                    Set.size scc
            in
            if sccSize < 2 then
                Nothing

            else
                let
                    sccIndices =
                        List.indexedMap Tuple.pair closureWindow
                            |> List.filterMap
                                (\( i, cb ) ->
                                    if Set.member cb.name scc then
                                        Just i

                                    else
                                        Nothing
                                )

                    minIdx =
                        List.minimum sccIndices |> Maybe.withDefault 0

                    maxIdx =
                        List.maximum sccIndices |> Maybe.withDefault 0

                    isContiguous =
                        minIdx == 0 && (maxIdx - minIdx + 1 == sccSize)
                in
                if not isContiguous then
                    Nothing

                else
                    let
                        members =
                            List.take sccSize closureWindow

                        rest =
                            List.drop sccSize closureWindow

                        restAsDefs =
                            List.map
                                (\cb -> Mono.MonoDef cb.name (Mono.MonoClosure cb.closureInfo cb.lambdaBody cb.monoType))
                                rest

                        rebuild defs inner =
                            case defs of
                                [] ->
                                    inner

                                d :: ds ->
                                    Mono.MonoLet d (rebuild ds inner) (Mono.typeOf inner)
                    in
                    Just ( members, rebuild (restAsDefs ++ tailAfterWindow) finalBody )


classifyMutualClosureDef : Mono.MonoDef -> Maybe MutualClosureBinding
classifyMutualClosureDef def =
    case def of
        Mono.MonoDef name (Mono.MonoClosure ci lambdaBody monoType) ->
            Just { name = name, closureInfo = ci, lambdaBody = lambdaBody, monoType = monoType }

        _ ->
            Nothing


splitLetChain : Mono.MonoExpr -> ( List Mono.MonoDef, Mono.MonoExpr )
splitLetChain expr =
    case expr of
        Mono.MonoLet d rest _ ->
            let
                ( ds, final ) =
                    splitLetChain rest
            in
            ( d :: ds, final )

        _ ->
            ( [], expr )


collectClosurePrefix : List Mono.MonoDef -> ( List MutualClosureBinding, List Mono.MonoDef )
collectClosurePrefix defs =
    case defs of
        [] ->
            ( [], [] )

        d :: rest ->
            case classifyMutualClosureDef d of
                Just cb ->
                    let
                        ( more, tail ) =
                            collectClosurePrefix rest
                    in
                    ( cb :: more, tail )

                Nothing ->
                    ( [], defs )


closureSiblingRefs : Set Name -> Name -> Mono.ClosureInfo -> Set Name
closureSiblingRefs boundSet selfName ci =
    List.foldl
        (\( _, captureExpr, _ ) acc ->
            case captureExpr of
                Mono.MonoVarLocal refName _ ->
                    if refName /= selfName && Set.member refName boundSet then
                        Set.insert refName acc

                    else
                        acc

                _ ->
                    acc
        )
        Set.empty
        ci.captures


computeMutualSCC : Set Name -> Dict Name (Set Name) -> Name -> Set Name
computeMutualSCC closureNames forwardGraph startName =
    let
        reverseGraph =
            Dict.foldl
                (\from tos acc ->
                    Set.foldl
                        (\to acc2 ->
                            Dict.insert to
                                (Set.insert from (Dict.get to acc2 |> Maybe.withDefault Set.empty))
                                acc2
                        )
                        acc
                        tos
                )
                Dict.empty
                forwardGraph

        bfs graph start =
            let
                step visited frontier =
                    if Set.isEmpty frontier then
                        visited

                    else
                        let
                            nextFrontier =
                                Set.foldl
                                    (\n acc ->
                                        Dict.get n graph
                                            |> Maybe.withDefault Set.empty
                                            |> Set.foldl
                                                (\next a ->
                                                    if Set.member next closureNames && not (Set.member next visited) then
                                                        Set.insert next a

                                                    else
                                                        a
                                                )
                                                acc
                                    )
                                    Set.empty
                                    frontier
                        in
                        step (Set.union visited nextFrontier) nextFrontier
            in
            step (Set.singleton start) (Set.singleton start)
    in
    Set.intersect (bfs forwardGraph startName) (bfs reverseGraph startName)


{-| Adds the closures in a decision tree's inline leaves to the index. Jump targets
are reached through the case's jump list instead.
-}
collectGoDecider : Mono.Decider Mono.MonoChoice -> Dict Int MemberInfo -> Dict Int MemberInfo
collectGoDecider decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            collectGo e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            collectGoDecider failure (collectGoDecider success acc)

        Mono.FanOut _ edges fallback ->
            collectGoDecider fallback (List.foldl (\( _, d ) a -> collectGoDecider d a) acc (NE.toList edges))


{-| Files a closure as an instance in `buckets`, under the key of its parameter
types and its body's type, joining or starting a layout group.
-}
insertInstance : Maybe Mono.SpecId -> Mono.ClosureInfo -> Mono.MonoExpr -> Dict String (List LayoutGroup) -> Dict String (List LayoutGroup)
insertInstance emittedSpec closureInfo body buckets =
    let
        paramTypes =
            List.map Tuple.second closureInfo.params

        returnType =
            Mono.typeOf body

        inst =
            { lambdaId = closureInfo.lambdaId
            , captureTypes = List.map (\( _, e, _ ) -> Mono.typeOf e) closureInfo.captures
            , paramTypes = paramTypes
            , returnType = returnType
            , info = closureInfo
            , body = body
            , topLevelSpec = emittedSpec
            }
    in
    Dict.update (siteFingerprint paramTypes returnType)
        (\present -> Just (joinGroup inst (Maybe.withDefault [] present)))
        buckets


{-| Adds `inst` to the first group in `groups` with the same parameter and return
layout, or puts it in a new group of its own, last, as representative.

Joining a group marks it `multi` and, while `unanimous` and `fpUnanimous` both
hold, compares the instance's fingerprint with the representative's, computing
the representative's and keeping it in `repFp` the first time it is needed.
Lambda ids are unique in the graph, so a joining instance is never the
representative itself.

-}
joinGroup : Instance -> List LayoutGroup -> List LayoutGroup
joinGroup inst groups =
    case groups of
        [] ->
            [ { rep = inst
              , paramCount = List.length inst.paramTypes
              , unanimous = True
              , charFree = not (List.any ((==) Mono.MChar) inst.captureTypes)
              , multi = False
              , fpUnanimous = True
              , repFp = Nothing
              , count = 1
              }
            ]

        g :: rest ->
            if sameSignatureLayout g.rep inst then
                let
                    uni1 =
                        g.unanimous && sameCaptureLayout g.rep inst

                    ( fpU1, repFp1 ) =
                        if not (uni1 && g.fpUnanimous) then
                            ( g.fpUnanimous, g.repFp )

                        else
                            let
                                rf =
                                    case g.repFp of
                                        Just f ->
                                            f

                                        Nothing ->
                                            fpOf g.rep
                            in
                            ( fpOf inst == rf, Just rf )
                in
                { g
                    | unanimous = uni1
                    , multi = True
                    , fpUnanimous = fpU1
                    , repFp = repFp1
                    , count = g.count + 1
                }
                    :: rest

            else
                g :: joinGroup inst rest


{-| Returns whether two instances' parameter and return types are the same apart
from arrow annotations.
-}
sameSignatureLayout : Instance -> Instance -> Bool
sameSignatureLayout a b =
    eqLayoutLists a.paramTypes b.paramTypes && Mono.eqLayout a.returnType b.returnType


{-| Returns whether two instances' capture types are the same apart from arrow
annotations.
-}
sameCaptureLayout : Instance -> Instance -> Bool
sameCaptureLayout a b =
    eqLayoutLists a.captureTypes b.captureTypes


{-| Returns whether two lists of types have the same length and are pairwise equal
apart from arrow annotations.
-}
eqLayoutLists : List Mono.MonoType -> List Mono.MonoType -> Bool
eqLayoutLists xs ys =
    case ( xs, ys ) of
        ( [], [] ) ->
            True

        ( x :: restX, y :: restY ) ->
            Mono.eqLayout x y && eqLayoutLists restX restY

        _ ->
            False


{-| Returns the member id a closure counts against, and whether that identity is
adopted.

The closure's `lssMember` is used when it has one, and its source lambda's id
otherwise. A closure with neither takes the member that the head annotation of
its own type names, when that annotation is an `LSet` of one member, and that
identity is adopted: the closure claims the member through its type without
being a copy of the member's code. Any other closure with neither id is not
indexed.

-}
instanceMember : Mono.ClosureInfo -> Mono.MonoType -> Maybe ( Int, Bool )
instanceMember closureInfo tipe =
    case closureInfo.lssMember of
        Just m ->
            Just ( m, False )

        Nothing ->
            case closureInfo.srcLambda of
                Just m ->
                    Just ( Id.toComparable m, False )

                Nothing ->
                    Maybe.map (\m -> ( m, True )) (Mono.singletonHeadMember tipe)



-- ============================================================================
-- ====== STAMPING ======
-- ============================================================================


{-| The state threaded through the walk: the closure kind numbers given out so
far, the statistics, and the tables the post-settle path and the census read.

`kindIds` gives each stamped member a `ClosureKindId` number, in the order
members are first stamped, and `nextKind` is the next number to give.
`hostGlobal` and `hostSpecId` name the node being walked, for the census.

-}
type alias StampCtx =
    { kindIds : Dict Int Int
    , nextKind : Int
    , stats : AbiCloningStats
    , origins : Dict Int Mono.MemberOrigin -- the graph's lssMemberOrigins
    , specsByGlobal : Dict String (List ( Int, Mono.MonoType )) -- each global's (SpecId, type) pairs
    , hostGlobal : String -- the global owning the node walked; "?" off census
    , hostSpecId : Int
    , specNodes : Array.Array (Maybe Mono.MonoNode) -- the graph's nodes, by SpecId
    , specGlobals : Array.Array (Maybe ( Mono.Global, Mono.MonoType )) -- the registry's reverse mapping
    , memberKinds : Dict Int String -- the graph's lssMemberKinds
    , srcIndex : Dict Int (List (Maybe Int)) -- empty off census; see collectSrcIndex
    , census : Bool
    , report : Bool -- fill the six report tallies of `AbiCloningStats`
    , forwarders : Dict ( Name, Name, Name ) (List ( Mono.SpecId, List Mono.MonoType, Mono.MonoType )) -- see kernelForwarders
    , charOk : Bool -- a template callee may bind a Char (plans/eco-span-06 D1.5); False at ordinary sites
    }


{-| Stamps every call through a closure value whose target it can prove, as the
module docstring describes, and returns the new graph with the statistics.
`census` turns on the tallies in `AbiCloningStats.instQual`, and `report` the
per-member and per-shape tallies the LSS report prints (`declineByMember`
through `varSiteShapes`); neither changes a stamping decision.

The graph is returned unchanged, with every count zero, when it has no closure,
no member listed in `lssBlockedMembers` and no entry in `lssMemberOrigins`.
Otherwise every node is walked, and a node with no singleton site is returned
as it was.

-}
abiCloningPass : Bool -> Bool -> Mono.MonoGraph -> ( Mono.MonoGraph, AbiCloningStats )
abiCloningPass census report ((Mono.MonoGraph record) as graph) =
    let
        -- Members the graph lists as blocked replace whatever the walk found.
        index =
            Dict.foldl
                (\m () acc -> Dict.insert m { blocked = True, blockedBy = Nothing, buckets = Dict.empty } acc)
                (collectInstances graph)
                record.lssBlockedMembers
    in
    if Dict.isEmpty index && Dict.isEmpty record.lssMemberOrigins then
        -- Post-settle rewriting reads the origins, not the index, so an
        -- empty index alone is no reason to stop.
        ( graph, emptyStats )

    else
        let
            stats0 =
                { emptyStats
                    | multiInstanceGroups = countMultiInstanceGroups index
                    , instQual =
                        { byHost = Dict.empty
                        , flatStamped = 0
                        , shape = Dict.empty
                        , niGuard = Dict.empty
                        , absentL =
                            if census then
                                indexSummary index

                            else
                                Dict.empty
                        , multiSites = Dict.empty
                        }
                    , blockedMembers =
                        Dict.foldr
                            (\m mi acc ->
                                if mi.blocked then
                                    ( m, mi.blockedBy ) :: acc

                                else
                                    acc
                            )
                            []
                            index
                }

            -- Each global's specs, in descending SpecId order.
            specsByGlobal =
                Tuple.second
                    (Array.foldl
                        (\maybeEntry ( i, acc ) ->
                            case maybeEntry of
                                Just ( global, specType ) ->
                                    ( i + 1
                                    , Dict.update (Mono.toComparableGlobal global)
                                        (\v -> Just (( i, specType ) :: Maybe.withDefault [] v))
                                        acc
                                    )

                                Nothing ->
                                    ( i + 1, acc )
                        )
                        ( 0, Dict.empty )
                        record.registry.reverseMapping
                    )

            ( ( nodes1, _ ), finalCtx ) =
                Array.foldl
                    (\maybeNode ( ( accNodes, specId ), accCtx ) ->
                        case maybeNode of
                            Just node ->
                                let
                                    ( newNode, ctx1 ) =
                                        stampNode index
                                            { accCtx
                                                | hostGlobal =
                                                    if census then
                                                        hostGlobalAt record.registry.reverseMapping specId

                                                    else
                                                        "?"
                                                , hostSpecId = specId
                                            }
                                            node
                                in
                                ( ( Array.push (Just newNode) accNodes, specId + 1 ), ctx1 )

                            Nothing ->
                                ( ( Array.push Nothing accNodes, specId + 1 ), accCtx )
                    )
                    ( ( Array.empty, 0 )
                    , { kindIds = Dict.empty
                      , nextKind = 0
                      , stats = stats0
                      , origins = record.lssMemberOrigins
                      , specsByGlobal = specsByGlobal
                      , census = census
                      , report = report
                      , hostGlobal = "?"
                      , hostSpecId = -1
                      , specNodes = record.nodes
                      , specGlobals = record.registry.reverseMapping
                      , memberKinds = record.lssMemberKinds
                      , forwarders = kernelForwarders record.nodes
                      , charOk = False
                      , srcIndex =
                            if census then
                                collectSrcIndex record.nodes

                            else
                                Dict.empty
                      }
                    )
                    record.nodes
        in
        let
            ( listStamps, listOutcomes ) =
                listCallbackStamps index finalCtx graph

            finalStats =
                finalCtx.stats
        in
        ( Mono.MonoGraph { record | nodes = nodes1, listCallbacks = listStamps }
        , { finalStats | templateCallbacks = Dict.foldl (\k n acc -> Dict.update k (\v -> Just (Maybe.withDefault 0 v + n)) acc) finalStats.templateCallbacks listOutcomes }
        )


{-| The `callbackStamp` of the function parameter of each specialization of an elm/core `List` function
that code generation compiles to a template op with a callback (plans/eco-span-05-list.md), when its
type's lambda set proves the callback, keyed by SpecId: what `callbackStampFor` gives for the parameter,
applied to as many arguments as the template applies it to. Lambda-set specialization often makes the
call in the body direct and the inliner then pastes the callee in, which leaves no call for
`Compiler.MonoOpt.ListTemplate` to read the callee from, so the parameter's type is read instead.
A kernel member (`(+)`, `(::)`) resolves through `postSettleKernel` like any other site. Also returns the
census tally of every such parameter by `List.<function>|<outcome>` (`callbackOutcome`).
-}
listCallbackStamps : Dict Int MemberInfo -> StampCtx -> Mono.MonoGraph -> ( Dict Int Mono.CallbackStamp, Dict String Int )
listCallbackStamps index ctx ((Mono.MonoGraph record) as graph) =
    let
        label comb =
            "List."
                ++ (case comb of
                        ListCombinators.Map ->
                            "map"

                        ListCombinators.IndexedMap ->
                            "indexedMap"

                        ListCombinators.Filter ->
                            "filter"

                        ListCombinators.FilterMap ->
                            "filterMap"

                        ListCombinators.Foldl ->
                            "foldl"

                        ListCombinators.Foldr ->
                            "foldr"

                        ListCombinators.Any ->
                            "any"

                        ListCombinators.All ->
                            "all"

                        _ ->
                            "other"
                   )

        tally key counts =
            Dict.update key (\v -> Just (Maybe.withDefault 0 v + 1)) counts

        appArity comb =
            case comb of
                ListCombinators.Map ->
                    Just 1

                ListCombinators.IndexedMap ->
                    Just 2

                ListCombinators.Filter ->
                    Just 1

                ListCombinators.FilterMap ->
                    Just 1

                ListCombinators.Foldl ->
                    Just 2

                ListCombinators.Foldr ->
                    Just 2

                ListCombinators.Any ->
                    Just 1

                ListCombinators.All ->
                    Just 1

                _ ->
                    Nothing

        firstParam node =
            case node of
                Mono.MonoDefine (Mono.MonoClosure info _ _) _ ->
                    List.head info.params

                Mono.MonoTailFunc params _ _ ->
                    List.head params

                _ ->
                    Nothing

    in
    Dict.foldl
        (\specId comb ( acc, counts ) ->
            case ( appArity comb, Array.get specId record.nodes ) of
                ( Just arity, Just (Just node) ) ->
                    case firstParam node of
                        Just ( fName, fType ) ->
                            let
                                callback =
                                    Mono.MonoVarLocal fName fType

                                outcome =
                                    callbackOutcome index ctx callback arity
                            in
                            case callbackStampFor index ctx callback arity of
                                Just stamp ->
                                    ( Dict.insert specId stamp acc, tally (label comb ++ "|" ++ outcome) counts )

                                Nothing ->
                                    ( acc, tally (label comb ++ "|" ++ outcome) counts )

                        Nothing ->
                            ( acc, counts )

                _ ->
                    ( acc, counts )
        )
        ( Dict.empty, Dict.empty )
        (ListCombinators.recognize graph)


{-| The specializations whose node is a closure that only calls a kernel function on its own parameters,
in order (what global optimization makes of a definition that is a kernel function), with their
parameter and return types, keyed by the kernel's prefix, home and name.
-}
kernelForwarders : Array.Array (Maybe Mono.MonoNode) -> Dict ( Name, Name, Name ) (List ( Mono.SpecId, List Mono.MonoType, Mono.MonoType ))
kernelForwarders nodes =
    Tuple.second
        (Array.foldl
            (\maybeNode ( specId, acc ) ->
                ( specId + 1
                , case maybeNode of
                    Just (Mono.MonoDefine (Mono.MonoClosure info (Mono.MonoCall _ (Mono.MonoVarKernel _ prefix home name _) args ret _) _) _) ->
                        if args == List.map (\( n, pt ) -> Mono.MonoVarLocal n pt) info.params && List.isEmpty info.captures then
                            Dict.update ( prefix, home, name ) (\v -> Just (( specId, List.map Tuple.second info.params, ret ) :: Maybe.withDefault [] v)) acc

                        else
                            acc

                    _ ->
                        acc
                )
            )
            ( 0, Dict.empty )
            nodes
        )


{-| Returns the comparable key of the global that SpecId `specId` specializes, or
`"?"` when the registry has no entry for it.
-}
hostGlobalAt : Array.Array (Maybe ( Mono.Global, Mono.MonoType )) -> Int -> String
hostGlobalAt reverseMapping specId =
    case Array.get specId reverseMapping of
        Just (Just ( global, _ )) ->
            Mono.toComparableGlobal global

        _ ->
            "?"


{-| Counts the layout groups in the index that hold two or more distinct lambda
ids.
-}
countMultiInstanceGroups : Dict Int MemberInfo -> Int
countMultiInstanceGroups index =
    Dict.foldl
        (\_ mi acc ->
            Dict.foldl
                (\_ groups acc2 ->
                    List.foldl
                        (\g a ->
                            if g.multi then
                                a + 1

                            else
                                a
                        )
                        acc2
                        groups
                )
                acc
                mi.buckets
        )
        0
        index


{-| Stamps the calls in a node's expression. Nodes that hold no expression are
returned unchanged.
-}
stampNode : Dict Int MemberInfo -> StampCtx -> Mono.MonoNode -> ( Mono.MonoNode, StampCtx )
stampNode index ctx node =
    case node of
        Mono.MonoDefine expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree index ctx expr
            in
            ( Mono.MonoDefine newExpr tipe, ctx1 )

        Mono.MonoTailFunc params expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree index ctx expr
            in
            ( Mono.MonoTailFunc params newExpr tipe, ctx1 )

        Mono.MonoPortIncoming expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree index ctx expr
            in
            ( Mono.MonoPortIncoming newExpr tipe, ctx1 )

        Mono.MonoPortOutgoing expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree index ctx expr
            in
            ( Mono.MonoPortOutgoing newExpr tipe, ctx1 )

        other ->
            ( other, ctx )


{-| Stamps the calls in one expression tree, or returns the tree unchanged, without
rebuilding it, when it contains no singleton site.
-}
stampExprTree : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
stampExprTree index ctx expr =
    if scanExpr index expr then
        goExpr index ctx expr

    else
        ( expr, ctx )


{-| Returns whether `expr` contains a call whose callee type has an `LSet` of
exactly one member as its head annotation. `index` is not read.
-}
scanExpr : Dict Int MemberInfo -> Mono.MonoExpr -> Bool
scanExpr index expr =
    case expr of
        Mono.MonoCall _ func args _ _ ->
            -- A singleton argument may be a template kernel's callback (`stampCallbackArg`).
            isSingletonHead func || List.any isSingletonHead args || scanExpr index func || List.any (scanExpr index) args

        Mono.MonoClosure info body _ ->
            List.any (\( _, e, _ ) -> scanExpr index e) info.captures || scanExpr index body

        Mono.MonoTailCall _ args _ ->
            List.any (\( _, e ) -> scanExpr index e) args

        Mono.MonoIf branches final _ ->
            List.any (\( c, t ) -> scanExpr index c || scanExpr index t) branches || scanExpr index final

        Mono.MonoLet def body _ ->
            scanDef index def || scanExpr index body

        Mono.MonoDestruct _ inner _ ->
            scanExpr index inner

        Mono.MonoCase _ _ decider jumps _ ->
            scanDecider index decider || List.any (\( _, e ) -> scanExpr index e) jumps

        Mono.MonoList _ items _ ->
            List.any (scanExpr index) items

        Mono.MonoRecordCreate fields _ ->
            List.any (\( _, e ) -> scanExpr index e) fields

        Mono.MonoRecordAccess inner _ _ ->
            scanExpr index inner

        Mono.MonoRecordUpdate record updates _ ->
            scanExpr index record || List.any (\( _, e ) -> scanExpr index e) updates

        Mono.MonoTupleCreate _ elements _ ->
            List.any (scanExpr index) (Mono.tupleToList elements)

        Mono.MonoLiteral _ _ ->
            False

        Mono.MonoVarLocal _ _ ->
            False

        Mono.MonoVarGlobal _ _ _ ->
            False

        Mono.MonoVarKernel _ _ _ _ _ ->
            False

        Mono.MonoUnit ->
            False

        Mono.MonoAccessorValue _ _ _ ->
            False


{-| Returns whether the head annotation of `func`'s type is an `LSet` of exactly
one member.
-}
isSingletonHead : Mono.MonoExpr -> Bool
isSingletonHead func =
    case Mono.headAnno (Mono.typeOf func) of
        Mono.LSet [ _ ] ->
            True

        _ ->
            False


{-| Returns whether a let definition's expression contains a singleton site.
-}
scanDef : Dict Int MemberInfo -> Mono.MonoDef -> Bool
scanDef index def =
    case def of
        Mono.MonoDef _ e ->
            scanExpr index e

        Mono.MonoTailDef _ _ e ->
            scanExpr index e


{-| Returns whether a decision tree's inline leaves contain a singleton site.
-}
scanDecider : Dict Int MemberInfo -> Mono.Decider Mono.MonoChoice -> Bool
scanDecider index decider =
    case decider of
        Mono.Leaf choice ->
            scanChoice index choice

        Mono.Chain _ success failure ->
            scanDecider index success || scanDecider index failure

        Mono.FanOut _ edges fallback ->
            List.any (\( _, d ) -> scanDecider index d) (NE.toList edges) || scanDecider index fallback


{-| Returns whether a decision-tree leaf's inline expression contains a singleton
site; a jump does not.
-}
scanChoice : Dict Int MemberInfo -> Mono.MonoChoice -> Bool
scanChoice index choice =
    case choice of
        Mono.Inline e ->
            scanExpr index e

        Mono.Jump _ ->
            False


{-| Stamps every call in `expr`, stamping a call's callee and arguments before the
call itself and threading the context left to right.
-}
goExpr : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
goExpr index ctx expr =
    case expr of
        Mono.MonoCall region func args resultType callInfo ->
            let
                ( newFunc, ctx1 ) =
                    goExpr index ctx func

                ( newArgs, ctx2 ) =
                    goList index ctx1 args
                ( stamped, ctx3 ) =
                    stampCall index ctx2 region newFunc newArgs resultType callInfo
            in
            stampCallbackArg index ctx3 stamped

        Mono.MonoClosure info body closureType ->
            let
                ( newCaptures, ctx1 ) =
                    goCaptures index ctx info.captures

                ( newBody, ctx2 ) =
                    goExpr index ctx1 body
            in
            ( Mono.MonoClosure { info | captures = newCaptures } newBody closureType, ctx2 )

        Mono.MonoTailCall name args resultType ->
            let
                ( newArgs, ctx1 ) =
                    goNamedList index ctx args
            in
            ( Mono.MonoTailCall name newArgs resultType, ctx1 )

        Mono.MonoIf branches final resultType ->
            let
                ( newBranches, ctx1 ) =
                    goBranches index ctx branches

                ( newFinal, ctx2 ) =
                    goExpr index ctx1 final
            in
            ( Mono.MonoIf newBranches newFinal resultType, ctx2 )

        Mono.MonoLet def body resultType ->
            let
                ( newDef, ctx1 ) =
                    goDef index ctx def

                ( newBody, ctx2 ) =
                    goExpr index ctx1 body
            in
            ( Mono.MonoLet newDef newBody resultType, ctx2 )

        Mono.MonoDestruct path inner resultType ->
            let
                ( newInner, ctx1 ) =
                    goExpr index ctx inner
            in
            ( Mono.MonoDestruct path newInner resultType, ctx1 )

        Mono.MonoCase label scrutinee decider jumps resultType ->
            let
                ( newDecider, ctx1 ) =
                    goDecider index ctx decider

                ( newJumps, ctx2 ) =
                    goJumps index ctx1 jumps
            in
            ( Mono.MonoCase label scrutinee newDecider newJumps resultType, ctx2 )

        Mono.MonoList region items resultType ->
            let
                ( newItems, ctx1 ) =
                    goList index ctx items
            in
            ( Mono.MonoList region newItems resultType, ctx1 )

        Mono.MonoRecordCreate fields resultType ->
            let
                ( newFields, ctx1 ) =
                    goNamedList index ctx fields
            in
            ( Mono.MonoRecordCreate newFields resultType, ctx1 )

        Mono.MonoRecordAccess inner field resultType ->
            let
                ( newInner, ctx1 ) =
                    goExpr index ctx inner
            in
            ( Mono.MonoRecordAccess newInner field resultType, ctx1 )

        Mono.MonoRecordUpdate record updates resultType ->
            let
                ( newRecord, ctx1 ) =
                    goExpr index ctx record

                ( newUpdates, ctx2 ) =
                    goNamedList index ctx1 updates
            in
            ( Mono.MonoRecordUpdate newRecord newUpdates resultType, ctx2 )

        Mono.MonoTupleCreate region elements resultType ->
            let
                ( newElements, ctx1 ) =
                    Mono.tupleMapAccum (\e c -> goExpr index c e) ctx elements
            in
            ( Mono.MonoTupleCreate region newElements resultType, ctx1 )

        Mono.MonoLiteral _ _ ->
            ( expr, ctx )

        Mono.MonoVarLocal _ _ ->
            ( expr, ctx )

        Mono.MonoVarGlobal _ _ _ ->
            ( expr, ctx )

        Mono.MonoVarKernel _ _ _ _ _ ->
            ( expr, ctx )

        Mono.MonoUnit ->
            ( expr, ctx )

        Mono.MonoAccessorValue _ _ _ ->
            ( expr, ctx )


{-| Stamps the calls in each expression of a list, in order.
-}
goList : Dict Int MemberInfo -> StampCtx -> List Mono.MonoExpr -> ( List Mono.MonoExpr, StampCtx )
goList index ctx items =
    case items of
        [] ->
            ( [], ctx )

        e :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e

                ( rest1, ctx2 ) =
                    goList index ctx1 rest
            in
            ( e1 :: rest1, ctx2 )


{-| Stamps the calls in each named expression of a list, in order.
-}
goNamedList : Dict Int MemberInfo -> StampCtx -> List ( a, Mono.MonoExpr ) -> ( List ( a, Mono.MonoExpr ), StampCtx )
goNamedList index ctx items =
    case items of
        [] ->
            ( [], ctx )

        ( n, e ) :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e

                ( rest1, ctx2 ) =
                    goNamedList index ctx1 rest
            in
            ( ( n, e1 ) :: rest1, ctx2 )


{-| Stamps the calls in each capture expression of a closure, in order.
-}
goCaptures : Dict Int MemberInfo -> StampCtx -> List ( a, Mono.MonoExpr, b ) -> ( List ( a, Mono.MonoExpr, b ), StampCtx )
goCaptures index ctx items =
    case items of
        [] ->
            ( [], ctx )

        ( n, e, t ) :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e

                ( rest1, ctx2 ) =
                    goCaptures index ctx1 rest
            in
            ( ( n, e1, t ) :: rest1, ctx2 )


{-| Stamps the calls in each condition and branch of an `if`, in order.
-}
goBranches : Dict Int MemberInfo -> StampCtx -> List ( Mono.MonoExpr, Mono.MonoExpr ) -> ( List ( Mono.MonoExpr, Mono.MonoExpr ), StampCtx )
goBranches index ctx branches =
    case branches of
        [] ->
            ( [], ctx )

        ( c, t ) :: rest ->
            let
                ( c1, ctx1 ) =
                    goExpr index ctx c

                ( t1, ctx2 ) =
                    goExpr index ctx1 t

                ( rest1, ctx3 ) =
                    goBranches index ctx2 rest
            in
            ( ( c1, t1 ) :: rest1, ctx3 )


{-| Stamps the calls in a case's jump bodies, in order.
-}
goJumps : Dict Int MemberInfo -> StampCtx -> List ( Int, Mono.MonoExpr ) -> ( List ( Int, Mono.MonoExpr ), StampCtx )
goJumps =
    goNamedList


{-| Stamps the calls in a let definition's expression.
-}
goDef : Dict Int MemberInfo -> StampCtx -> Mono.MonoDef -> ( Mono.MonoDef, StampCtx )
goDef index ctx def =
    case def of
        Mono.MonoDef name e ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e
            in
            ( Mono.MonoDef name e1, ctx1 )

        Mono.MonoTailDef name params e ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e
            in
            ( Mono.MonoTailDef name params e1, ctx1 )


{-| Stamps the calls in a decision tree's inline leaves.
-}
goDecider : Dict Int MemberInfo -> StampCtx -> Mono.Decider Mono.MonoChoice -> ( Mono.Decider Mono.MonoChoice, StampCtx )
goDecider index ctx decider =
    case decider of
        Mono.Leaf choice ->
            let
                ( c1, ctx1 ) =
                    goChoice index ctx choice
            in
            ( Mono.Leaf c1, ctx1 )

        Mono.Chain testChain success failure ->
            let
                ( s1, ctx1 ) =
                    goDecider index ctx success

                ( f1, ctx2 ) =
                    goDecider index ctx1 failure
            in
            ( Mono.Chain testChain s1 f1, ctx2 )

        Mono.FanOut path edges fallback ->
            let
                ( edges1, ctx1 ) =
                    goNonemptyEdges index ctx edges

                ( fb1, ctx2 ) =
                    goDecider index ctx1 fallback
            in
            ( Mono.FanOut path edges1 fb1, ctx2 )


{-| Stamps the calls in each subtree of a fan-out, in order.
-}
goNonemptyEdges : Dict Int MemberInfo -> StampCtx -> NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ) -> ( NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ), StampCtx )
goNonemptyEdges index ctx (NE.Nonempty ( t, d ) rest) =
    let
        ( d1, ctx1 ) =
            goDecider index ctx d

        ( rest1, ctx2 ) =
            goEdges index ctx1 rest
    in
    ( NE.Nonempty ( t, d1 ) rest1, ctx2 )


{-| Stamps the calls in each subtree of a list of fan-out edges, in order.
-}
goEdges : Dict Int MemberInfo -> StampCtx -> List ( a, Mono.Decider Mono.MonoChoice ) -> ( List ( a, Mono.Decider Mono.MonoChoice ), StampCtx )
goEdges index ctx edges =
    case edges of
        [] ->
            ( [], ctx )

        ( t, d ) :: rest ->
            let
                ( d1, ctx1 ) =
                    goDecider index ctx d

                ( rest1, ctx2 ) =
                    goEdges index ctx1 rest
            in
            ( ( t, d1 ) :: rest1, ctx2 )


{-| Stamps the calls in a decision-tree leaf's inline expression.
-}
goChoice : Dict Int MemberInfo -> StampCtx -> Mono.MonoChoice -> ( Mono.MonoChoice, StampCtx )
goChoice index ctx choice =
    case choice of
        Mono.Inline e ->
            let
                ( e1, ctx1 ) =
                    goExpr index ctx e
            in
            ( Mono.Inline e1, ctx1 )

        Mono.Jump _ ->
            ( choice, ctx )


{-| Decides one call whose callee and arguments are already stamped, returning the
call, stamped, rewritten or unchanged, and the updated context.

The head annotation of the callee's type picks the path. For an `LSet` of one
member that is in the index, `resolveRepresentative` decides, and a stamp names
the chosen instance; a declined call keeps its `CallInfo` and the decline is
counted against its reason and its member. For an `LSet` of one member that is
not in the index, `postSettleTarget` decides: `PsStamp` replaces the callee by
a `MonoVarGlobal` of the chosen specialization, keeping the arguments and the
`CallInfo`; `PsStampPap` stamps the call with the global's specialization; and
every other outcome leaves the call as it was and counts it in
`declinedNoInstance`. Any other annotation leaves the call as it was and is
only counted.

-}
stampCall : Dict Int MemberInfo -> StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ( Mono.MonoExpr, StampCtx )
stampCall index ctx region func args resultType callInfo =
    case Mono.typeOf func of
        Mono.MFunction (Mono.LSet [ m ]) fargs fret ->
            stampSingletonCall index ctx region func args resultType callInfo m (List.map Hash.value fargs) (Hash.value fret)

        calleeType ->
            stampUnresolvedCall index ctx region func args resultType callInfo (Mono.headAnno calleeType)


{-| For a call of one of the kernels that call back into Elm and have a
callback op, the position of the callback among the arguments, the number of
arguments the kernel applies it to, and the kernel's own argument count.
JsArray: `map` (callback first, 1 of 2), `indexedMap` (first, 2 of 3),
`initialize` (last, 1 of 3), `foldl` and `foldr` (first, 2 of 3), reached
directly or, as in `Array.elm`, through an `Elm.JsArray` alias. String
(plans/eco-span-04): `foldl` and `foldr` (first, 2 of 3), `any`, `all`, `map`
and `filter` (first, 1 of 2). elm/parser: `isSubChar` (first, 1 of 3).
-}
templateKernel : StampCtx -> Mono.MonoExpr -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
templateKernel ctx func =
    let
        named =
            case func of
                Mono.MonoVarKernel _ _ home n _ ->
                    Just ( home, n )

                Mono.MonoVarGlobal _ specId _ ->
                    case Array.get specId ctx.specGlobals |> Maybe.andThen identity of
                        Just ( Mono.Global (ModuleName.Canonical _ "Elm.JsArray") n, _ ) ->
                            Just ( "JsArray", n )

                        Just ( Mono.Global (ModuleName.Canonical pkg "List") n, _ ) ->
                            if pkg == Pkg.core then
                                Just ( "List", n )

                            else
                                Nothing

                        _ ->
                            Nothing

                _ ->
                    Nothing
    in
    case named of
        Just ( "JsArray", n ) ->
            jsArrayTemplate n

        Just ( "String", n ) ->
            stringTemplate n

        Just ( "Parser", "isSubChar" ) ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 3 }

        Just ( "List", n ) ->
            listTemplate n

        _ ->
            Nothing


{-| The callback position and arities of the List kernels that are template ops (plans/eco-span-05-list.md):
`map2` to `map5`, and `sortWith` (plans/eco-span-06 D3).
-}
listTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
listTemplate name =
    case name of
        "map2" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "map3" ->
            Just { callbackIndex = 0, appArity = 3, kernelArity = 4 }

        "map4" ->
            Just { callbackIndex = 0, appArity = 4, kernelArity = 5 }

        "map5" ->
            Just { callbackIndex = 0, appArity = 5, kernelArity = 6 }

        "sortWith" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 2 }

        _ ->
            Nothing


{-| The callback position and arities of the String kernels that are callback
ops (plans/eco-span-04-string.md P4).
-}
stringTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
stringTemplate name =
    case name of
        "foldl" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "foldr" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "any" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "all" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "map" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "filter" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        _ ->
            Nothing


{-| The callback position and arities of the JsArray kernels that are callback
ops (plans/eco-span-03 D3).
-}
jsArrayTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
jsArrayTemplate name =
    case Just name of
        Just "map" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        Just "indexedMap" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        Just "initialize" ->
            Just { callbackIndex = 2, appArity = 1, kernelArity = 3 }

        Just "foldl" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        Just "foldr" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        _ ->
            Nothing


{-| Sets `callbackStamp` on `expr` when it is a saturated call of a JsArray
template kernel (`templateKernel`) whose callback argument can only be one
piece of code (plans/eco-span-03 D3). The callback's type must have a singleton
outermost set `{m}`. With instances of `m`, the stamp is the instance
`resolveRepresentative` picks for a call of the kernel's application arity,
under the same decline rules as a call site (blocked member, `Char` capture,
capture or fingerprint disagreement); only a `Stamp` or `StampFlat` is used,
since the template calls the instance with all of its parameters. Without instances, a global
function or constructor that `postSettleTarget` resolves to one specialization
is used. Anything else leaves `expr` as it was.
-}
stampCallbackArg : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
stampCallbackArg index ctx expr =
    case expr of
        Mono.MonoCall region func args resultType callInfo ->
            case templateKernel ctx func of
                Just k ->
                    if List.length args /= k.kernelArity then
                        ( expr, ctx )

                    else
                        case List.drop k.callbackIndex args |> List.head of
                            Just callback ->
                                let
                                    stamp =
                                        callbackStampFor index ctx callback k.appArity

                                    stats =
                                        ctx.stats

                                    stats1 =
                                        case stamp of
                                            Just (Mono.CallbackLambda _ _ _) ->
                                                { stats | callbackStamped = stats.callbackStamped + 1 }

                                            Just (Mono.CallbackSpec _) ->
                                                { stats | callbackSpec = stats.callbackSpec + 1 }

                                            Just (Mono.CallbackPap _ _) ->
                                                { stats | callbackSpec = stats.callbackSpec + 1 }

                                            Nothing ->
                                                { stats | callbackDeclined = stats.callbackDeclined + 1 }

                                    key =
                                        templateLabel ctx func ++ "|" ++ callbackOutcome index ctx callback k.appArity
                                in
                                ( Mono.MonoCall region func args resultType { callInfo | callbackStamp = stamp }
                                , { ctx | stats = { stats1 | templateCallbacks = bumpDictStr key stats1.templateCallbacks } }
                                )

                            Nothing ->
                                ( expr, ctx )

                Nothing ->
                    ( expr, ctx )

        _ ->
            ( expr, ctx )


{-| The `callbackStamp` for `callback`, applied to `appArity` arguments by a
template kernel, as `stampCallbackArg` describes, or `Nothing`.
-}
callbackStampFor : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> Int -> Maybe Mono.CallbackStamp
callbackStampFor index ctx callback appArity =
    case directCallbackStamp ctx callback appArity of
        Just stamp ->
            Just stamp

        Nothing ->
            callbackStampByType index ctx callback appArity


{-| The stamp of a callback written as a global, a kernel or a partial
application of one rather than passed through a variable (`String.foldr (::)` in
`String.toList`, `List.map2 (+)`, `List.map2 (add3 1)`): the global's
specialization when it takes exactly `appArity` parameters, the kernel's
forwarder (`kernelForwarders`) at the reference's type flattened to `appArity`
parameters (plans/eco-span-06 D1.1), or a `CallbackPap` of either (D1.4).
-}
directCallbackStamp : StampCtx -> Mono.MonoExpr -> Int -> Maybe Mono.CallbackStamp
directCallbackStamp ctx callback appArity =
    case callback of
        Mono.MonoVarGlobal _ specId _ ->
            if specArity ctx specId == Just appArity then
                Just (Mono.CallbackSpec specId)

            else
                Nothing

        Mono.MonoVarKernel _ prefix home name t ->
            Maybe.map Mono.CallbackSpec (forwarderAt ctx ( prefix, home, name ) appArity t)

        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) bound _ _ ->
            case specFunctionRow specId ctx of
                Just ( params, _ ) ->
                    papStamp ctx specId (List.take (List.length bound) params) appArity

                Nothing ->
                    Nothing

        Mono.MonoCall _ (Mono.MonoVarKernel _ prefix home name t) bound _ _ ->
            case forwarderAt ctx ( prefix, home, name ) (List.length bound + appArity) t of
                Just specId ->
                    Maybe.andThen (\( params, _ ) -> papStamp ctx specId (List.take (List.length bound) params) appArity)
                        (specFunctionRow specId ctx)

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| The forwarder (`kernelForwarders`) of kernel `key` at the kernel type `t`
flattened to `arity` parameters, the smallest SpecId when several match.
-}
forwarderAt : StampCtx -> ( Name, Name, Name ) -> Int -> Mono.MonoType -> Maybe Mono.SpecId
forwarderAt ctx key arity t =
    case peelStages arity t of
        Just ( fargs, fret ) ->
            Dict.get key ctx.forwarders
                |> Maybe.withDefault []
                |> List.filter (\( _, params, ret ) -> eqLayoutLists params fargs && Mono.eqLayout ret fret)
                |> List.map (\( specId, _, _ ) -> specId)
                |> List.minimum

        Nothing ->
            Nothing


{-| `callbackStampFor` for a callback passed through a variable: from the lambda
set of its type, as `stampCall` decides an ordinary call.
-}
callbackStampByType : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> Int -> Maybe Mono.CallbackStamp
callbackStampByType index ctx callback appArity =
    case Mono.typeOf callback of
        (Mono.MFunction (Mono.LSet [ m ]) fargs fret) as calleeType ->
            case Dict.get m index of
                Just memberInfo ->
                    let
                        lambda inst =
                            Just (Mono.CallbackLambda inst.lambdaId inst.topLevelSpec inst.captureTypes)
                    in
                    case resolveRepresentative calleeType (List.map Hash.value fargs) (Hash.value fret) appArity (allowCharCaptures memberInfo) of
                        Stamp inst ->
                            lambda inst

                        StampFlat inst ->
                            lambda inst

                        _ ->
                            Nothing

                Nothing ->
                    case postSettleTarget m callback (List.length fargs) appArity { ctx | charOk = True } of
                        PsStamp specId _ ->
                            -- The template calls it with `appArity` arguments, so its node must take
                            -- exactly those: a global defined by an `if` on two lambdas moves into a
                            -- CAF, and its specialization takes one argument and applies the closure.
                            if specArity ctx specId == Just appArity then
                                Just (Mono.CallbackSpec specId)

                            else
                                Nothing

                        PsStampPap target ->
                            papStamp ctx target.specId target.captureTypes appArity

                        _ ->
                            Nothing

        _ ->
            Nothing


{-| The number of parameters of specialization `specId` when its node is callable
(`specFunctionRow`).
-}
specArity : StampCtx -> Mono.SpecId -> Maybe Int
specArity ctx specId =
    Maybe.map (Tuple.first >> List.length) (specFunctionRow specId ctx)


{-| A `CallbackPap` of specialization `specId` with arguments of types `bound` already
applied, when the specialization takes exactly those and the `appArity` the
template passes (plans/eco-span-06 D1.4). The template reads the bound arguments
from the closure's values, where a partial application of a global, which
captures nothing of its own, holds exactly them, in order.
-}
papStamp : StampCtx -> Mono.SpecId -> List Mono.MonoType -> Int -> Maybe Mono.CallbackStamp
papStamp ctx specId bound appArity =
    if specArity ctx specId == Just (List.length bound + appArity) then
        Just (Mono.CallbackPap specId bound)

    else
        Nothing


{-| `memberInfo` with every group marked Char-free: template callees read their
captures with `eco.project.closure`, which handles a Char, so the Char gate of
ordinary fast calls (`emitFastClosureCall`'s capture load) does not apply to
them (plans/eco-span-06 D1.5).
-}
allowCharCaptures : MemberInfo -> MemberInfo
allowCharCaptures memberInfo =
    { memberInfo | buckets = Dict.map (\_ groups -> List.map (\g -> { g | charFree = True }) groups) memberInfo.buckets }


{-| The census outcome of a template callback (plans/eco-span-06 phase 0): `direct`,
`lambda`, `spec` or `pap` when `callbackStampFor` names a callee, otherwise why not. A singleton
member with an instance gives `lambda:<decline>`; one without gives what
`postSettleTarget` decided (`noSpec`, `ambiguous`, `spec:arity` or `pap:arity`
for a specialization of the wrong arity, or `reasonKey` of its reason); a lambda set of
`n` members gives `multi:<n>`, and any other annotation `open`.
-}
callbackOutcome : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> Int -> String
callbackOutcome index ctx callback appArity =
    case ( directCallbackStamp ctx callback appArity, Mono.typeOf callback ) of
        ( Just _, _ ) ->
            "direct"

        ( Nothing, calleeTy ) ->
            callbackOutcomeByType index ctx callback calleeTy appArity


callbackOutcomeByType : Dict Int MemberInfo -> StampCtx -> Mono.MonoExpr -> Mono.MonoType -> Int -> String
callbackOutcomeByType index ctx callback calleeTy appArity =
    case calleeTy of
        (Mono.MFunction (Mono.LSet [ m ]) fargs fret) as calleeType ->
            case Dict.get m index of
                Just memberInfo ->
                    case resolveRepresentative calleeType (List.map Hash.value fargs) (Hash.value fret) appArity (allowCharCaptures memberInfo) of
                        Stamp _ ->
                            "lambda"

                        StampFlat _ ->
                            "lambda"

                        StampPap _ _ ->
                            "lambda:pap"

                        StampStaged _ ->
                            "lambda:staged"

                        Decline why _ ->
                            "lambda:" ++ why

                Nothing ->
                    case postSettleTarget m callback (List.length fargs) appArity { ctx | charOk = True } of
                        PsStamp specId _ ->
                            if Maybe.map (Tuple.first >> List.length) (specFunctionRow specId ctx) == Just appArity then
                                "spec"

                            else
                                "spec:arity"

                        PsStampPap target ->
                            if papStamp ctx target.specId target.captureTypes appArity == Nothing then
                                "pap:arity"

                            else
                                "pap"

                        PsNoSpec ->
                            "noSpec"

                        PsAmbiguous _ ->
                            "ambiguous"

                        PsNotCandidate why ->
                            reasonKey why

        Mono.MFunction (Mono.LSet ms) _ _ ->
            "multi:" ++ String.fromInt (List.length ms)

        Mono.MFunction _ _ _ ->
            "open"

        _ ->
            "notFunction"


{-| A `postSettleTarget` reason without its per-site detail: `papChar` for
`g1absentp|papChar|k=1|site=1->1`, `g3over` for `g3over|2->3|unpeelable`.
-}
reasonKey : String -> String
reasonKey why =
    case String.split "|" why of
        "g1absentp" :: verdict :: _ ->
            verdict

        first :: _ ->
            first

        [] ->
            why


{-| The name of a template kernel for the census: `JsArray.map`, `String.foldl`,
`Parser.isSubChar`, `List.map2`.
-}
templateLabel : StampCtx -> Mono.MonoExpr -> String
templateLabel ctx func =
    case func of
        Mono.MonoVarKernel _ _ home n _ ->
            home ++ "." ++ n

        Mono.MonoVarGlobal _ specId _ ->
            case Array.get specId ctx.specGlobals |> Maybe.andThen identity of
                Just ( Mono.Global (ModuleName.Canonical _ "Elm.JsArray") n, _ ) ->
                    "JsArray." ++ n

                Just ( Mono.Global (ModuleName.Canonical _ home) n, _ ) ->
                    home ++ "." ++ n

                _ ->
                    "?"

        _ ->
            "?"


{-| The two census lines of plans/eco-span-06 phase 0: `[template-callee]`, every
template callback by template and outcome, and `[callsite-decline]`, the singleton
call sites `postSettleTarget` turned away, by reason.
-}
renderCallbackCensus : AbiCloningStats -> String
renderCallbackCensus stats =
    let
        byCount d =
            Dict.toList d
                |> List.sortBy (\( k, c ) -> ( negate c, k ))
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "
    in
    "[template-callee] "
        ++ byCount stats.templateCallbacks
        ++ "\n[callsite-decline] "
        ++ byCount stats.siteDeclines


{-| Decides a call whose callee type's outermost arrow, from `fargs` to `fret`,
is annotated with the singleton set of member `m`, as `stampCall` describes.
-}
stampSingletonCall : Dict Int MemberInfo -> StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Int -> List Mono.MonoType -> Mono.MonoType -> ( Mono.MonoExpr, StampCtx )
stampSingletonCall index ctx region func args resultType callInfo m fargs fret =
    case Dict.get m index of
        Just memberInfo ->
            case resolveRepresentative (Mono.typeOf func) fargs fret (List.length args) memberInfo of
                Stamp inst ->
                    let
                        ( kindId, ctx1 ) =
                            kindIdFor m ctx

                        stamped =
                            { callInfo
                                | closureKind = Just (Mono.Known (Mono.ClosureKindId kindId))
                                , captureAbi =
                                    Just
                                        { captureTypes = inst.captureTypes
                                        , paramTypes = inst.paramTypes
                                        , returnType = inst.returnType
                                        }
                                , fastEvaluator = Just inst.lambdaId
                                , fastEvaluatorSpec = inst.topLevelSpec
                            }

                        stats1 =
                            ctx1.stats
                    in
                    ( Mono.MonoCall region func args resultType stamped
                    , bumpHost "stamped"
                        { ctx1
                            | stats =
                                { stats1
                                    | dispatchUpgraded = stats1.dispatchUpgraded + 1
                                }
                        }
                    )

                StampFlat inst ->
                    let
                        ( kindIdF, ctxF ) =
                            kindIdFor m ctx

                        statsF =
                            ctxF.stats

                        iqF =
                            statsF.instQual
                    in
                    ( Mono.MonoCall region
                        func
                        args
                        resultType
                        { callInfo
                            | closureKind = Just (Mono.Known (Mono.ClosureKindId kindIdF))
                            , captureAbi =
                                Just
                                    { captureTypes = inst.captureTypes
                                    , paramTypes = inst.paramTypes
                                    , returnType = inst.returnType
                                    }
                            , fastEvaluator = Just inst.lambdaId
                            , fastEvaluatorSpec = inst.topLevelSpec
                        }
                    , bumpHost "stampedFlat"
                        { ctxF
                            | stats =
                                { statsF
                                    | dispatchUpgraded = statsF.dispatchUpgraded + 1
                                    , instQual = { iqF | flatStamped = iqF.flatStamped + 1 }
                                }
                        }
                    )

                StampPap inst k ->
                    let
                        ( kindId, ctx1 ) =
                            kindIdFor m ctx

                        stamped =
                            { callInfo
                                | closureKind = Just (Mono.Known (Mono.ClosureKindId kindId))
                                , captureAbi =
                                    Just
                                        { captureTypes = inst.captureTypes ++ List.take k inst.paramTypes
                                        , paramTypes = List.drop k inst.paramTypes
                                        , returnType = inst.returnType
                                        }
                                , fastEvaluator = Just inst.lambdaId
                                , fastEvaluatorSpec = inst.topLevelSpec
                                , fastPapPrefix = Just k
                            }

                        stats1 =
                            ctx1.stats
                    in
                    ( Mono.MonoCall region func args resultType stamped
                    , { ctx1 | stats = { stats1 | stampedPapPrefix = stats1.stampedPapPrefix + 1 } }
                    )

                StampStaged inst ->
                    let
                        ( kindId, ctx1 ) =
                            kindIdFor m ctx

                        stamped =
                            { callInfo
                                | closureKind = Just (Mono.Known (Mono.ClosureKindId kindId))
                                , captureAbi =
                                    Just
                                        { captureTypes = inst.captureTypes
                                        , paramTypes = inst.paramTypes
                                        , returnType = inst.returnType
                                        }
                                , fastEvaluator = Just inst.lambdaId
                                , fastEvaluatorSpec = inst.topLevelSpec
                            }

                        stats1 =
                            ctx1.stats
                    in
                    ( Mono.MonoCall region func args resultType stamped
                    , { ctx1 | stats = { stats1 | stampedStaged = stats1.stampedStaged + 1 } }
                    )

                Decline reason bump ->
                    let
                        ctxB =
                            bumpShape (Mono.typeOf func) fargs (List.length args) reason (bumpHost reason (bump ctx))

                        statsB =
                            ctxB.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , noteSite m
                        reason
                        (if ctxB.report then
                            { ctxB
                                | stats =
                                    { statsB
                                        | declineByMember = bumpDict m statsB.declineByMember
                                        , memberReps = Dict.insert m (memberRepsOf memberInfo) statsB.memberReps
                                    }
                            }

                         else
                            ctxB
                        )
                    )

        Nothing ->
            case postSettleTarget m func (List.length fargs) (List.length args) ctx of
                PsStamp specId isCtor ->
                    let
                        stats1 =
                            ctx.stats

                        stats2 =
                            if isCtor then
                                let
                                    dp1 =
                                        stats1.devirtPost
                                in
                                { stats1 | devirtPost = { dp1 | ctor = dp1.ctor + 1 } }

                            else
                                let
                                    dp1 =
                                        stats1.devirtPost
                                in
                                { stats1 | devirtPost = { dp1 | fn = dp1.fn + 1 } }
                    in
                    ( Mono.MonoCall region
                        (Mono.MonoVarGlobal region specId (Mono.typeOf func))
                        args
                        resultType
                        callInfo
                    , { ctx | stats = stats2 }
                    )

                PsNoSpec ->
                    let
                        statsN =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpHost "noInstanceNoSpec"
                        (bumpNoInstance
                            (let
                                dpN =
                                    statsN.devirtPost
                             in
                             { ctx | stats = { statsN | devirtPost = { dpN | noSpec = dpN.noSpec + 1 } } }
                            )
                        )
                    )

                PsAmbiguous n ->
                    let
                        statsA =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpHost ("noInstanceAmbiguous|" ++ String.fromInt n)
                        (bumpNoInstance
                            (let
                                dpA =
                                    statsA.devirtPost
                             in
                             { ctx | stats = { statsA | devirtPost = { dpA | ambiguous = dpA.ambiguous + 1 } } }
                            )
                        )
                    )

                PsStampPap target ->
                    -- The callee expression is kept as it is: the
                    -- bound arguments are read back out of it.
                    let
                        ( kindId, ctx1 ) =
                            kindIdFor m ctx

                        stamped =
                            { callInfo
                                | closureKind = Just (Mono.Known (Mono.ClosureKindId kindId))
                                , captureAbi =
                                    Just
                                        { captureTypes = target.captureTypes
                                        , paramTypes = target.paramTypes
                                        , returnType = target.returnType
                                        }
                                , fastEvaluator = Just target.sentinel
                                , fastEvaluatorSpec = Just target.specId
                                , fastPapPrefix = Just target.k
                            }

                        stats1 =
                            ctx1.stats
                    in
                    ( Mono.MonoCall region func args resultType stamped
                    , bumpHost "stampedPapGlobal"
                        { ctx1 | stats = { stats1 | stampedPapGlobal = stats1.stampedPapGlobal + 1 } }
                    )

                PsNotCandidate why ->
                    let
                        statsD =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpAbsentL why
                        m
                        func
                        (List.length args)
                        (bumpNiGuard why
                            (bumpHost "noInstance"
                                (bumpNoInstance { ctx | stats = { statsD | siteDeclines = bumpDictStr (reasonKey why) statsD.siteDeclines } })
                            )
                        )
                    )


{-| Counts a call whose callee type's head annotation `anno` is anything but a
singleton set, as `stampCall` describes, and leaves the call as it was. A
callee type that is not a function has the head annotation `Mono.topLegacy`.
-}
stampUnresolvedCall : Dict Int MemberInfo -> StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Mono.LambdaSetAnno -> ( Mono.MonoExpr, StampCtx )
stampUnresolvedCall index ctx region func args resultType callInfo anno =
    case anno of
        Mono.LSet ms ->
            -- Any set but a singleton, including an empty one.
            let
                stats0 =
                    ctx.stats

                statsMembers =
                    if not ctx.report then
                        stats0

                    else
                        List.foldl
                            (\mid acc ->
                                { acc
                                    | multiSetMembers = bumpDict mid acc.multiSetMembers
                                    , memberReps =
                                        case Dict.get mid index of
                                            Just mi ->
                                                Dict.insert mid (memberRepsOf mi) acc.memberReps

                                            Nothing ->
                                                acc.memberReps
                                }
                            )
                            { stats0 | multiSetSiteHist = bumpDict (List.length ms) stats0.multiSetSiteHist }
                            ms

                statsSites =
                    noteMultiSite ctx.memberKinds ctx.census ms statsMembers
            in
            ( Mono.MonoCall region func args resultType callInfo
            , bumpHost ("multi" ++ String.fromInt (List.length ms)) { ctx | stats = statsSites }
            )

        Mono.LTop _ ->
            let
                stats0 =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , if ctx.report then
                { ctx | stats = { stats0 | topSiteShapes = bumpDictStr (calleeShape func) stats0.topSiteShapes } }

              else
                ctx
            )

        Mono.LPartial _ ->
            -- A lower bound: members it does not list may flow here too.
            let
                stats0p =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , let
                dp0 =
                    stats0p.devirtPost
              in
              { ctx | stats = { stats0p | devirtPost = { dp0 | partialDeclined = dp0.partialDeclined + 1 } } }
            )

        Mono.LVar _ ->
            let
                stats0 =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , if ctx.report then
                { ctx | stats = { stats0 | varSiteShapes = bumpDictStr (calleeShape func) stats0.varSiteShapes } }

              else
                ctx
            )


{-| Records, on census, a declined call that supplies more arguments than its
callee type's first stage, `fargs`, takes, in the `shape` tally, keyed
`<firstStage>-><argCount>|exact|<reason>` when `peelStages` lands exactly on
the argument count and with `miss` in place of `exact` when it does not.
-}
bumpShape : Mono.MonoType -> List Mono.MonoType -> Int -> String -> StampCtx -> StampCtx
bumpShape calleeType fargs argCount reason ctx =
    if not ctx.census || argCount <= List.length fargs then
        ctx

    else
        let
            key =
                String.fromInt (List.length fargs)
                    ++ "->"
                    ++ String.fromInt argCount
                    ++ "|"
                    ++ (case peelStages argCount calleeType of
                            Just _ ->
                                "exact"

                            Nothing ->
                                "miss"
                       )
                    ++ "|"
                    ++ reason

            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | shape = bumpDictStr key iq.shape } } }


{-| Records, on census, a site whose member is not in the index: a `T|` row
(`noteSite`) and, when `why` is `g1absentl`, five rows in the `absentL` tally. They
are `M|` with the member id, `S|` with the callee's form and the argument
count, `H|` with the host, its SpecId and the callee's form, `K|` with the
shape of the member's interned key, and `R|` with how many closures made from
the member's source lambda carry this member, another member, or none.
-}
bumpAbsentL : String -> Int -> Mono.MonoExpr -> Int -> StampCtx -> StampCtx
bumpAbsentL why m func argCount ctx0 =
    let
        ctx =
            noteSite m ("ni:" ++ why) ctx0
    in
    if not ctx.census || why /= "g1absentl" then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual

            shape =
                calleeShape func

            key =
                Maybe.withDefault "?" (Dict.get m ctx.memberKinds)

            ( keyShape, raw ) =
                case String.split "|" key of
                    "l" :: r :: rest ->
                        ( "l|R|"
                            ++ (case rest of
                                    q :: _ ->
                                        if String.all Char.isDigit q then
                                            "spec"

                                        else
                                            "layout"

                                    [] ->
                                        "?"
                               )
                            ++ (if List.any (String.startsWith "#") rest then
                                    "|inst"

                                else
                                    ""
                               )
                        , String.toInt r
                        )

                    _ ->
                        ( key, Nothing )

            sourceRow =
                case raw of
                    Nothing ->
                        "noRaw"

                    Just r ->
                        case Dict.get r ctx.srcIndex of
                            Nothing ->
                                "closures=0"

                            Just members ->
                                let
                                    eq =
                                        List.length (List.filter (\x -> x == Just m) members)

                                    none =
                                        List.length (List.filter (\x -> x == Nothing) members)
                                in
                                "closures="
                                    ++ String.fromInt (List.length members)
                                    ++ "|sameMember="
                                    ++ String.fromInt eq
                                    ++ "|otherMember="
                                    ++ String.fromInt (List.length members - eq - none)
                                    ++ "|noMember="
                                    ++ String.fromInt none

            d1 =
                bumpDictStr ("M|" ++ String.fromInt m) iq.absentL

            d2 =
                bumpDictStr ("S|" ++ shape ++ "|" ++ String.fromInt argCount) d1

            d3 =
                bumpDictStr ("H|" ++ ctx.hostGlobal ++ "|" ++ String.fromInt ctx.hostSpecId ++ "|" ++ shape) d2

            d4 =
                bumpDictStr ("K|" ++ keyShape) d3

            d5 =
                bumpDictStr ("R|" ++ sourceRow) d4
        in
        { ctx | stats = { st | instQual = { iq | absentL = d5 } } }


{-| Records, on census, one `T|<host>|<specId>|<member>|<outcome>` row in the
`absentL` tally.
-}
noteSite : Int -> String -> StampCtx -> StampCtx
noteSite m outcome ctx =
    if not ctx.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx
            | stats =
                { st
                    | instQual =
                        { iq
                            | absentL =
                                bumpDictStr
                                    ("T|" ++ ctx.hostGlobal ++ "|" ++ String.fromInt ctx.hostSpecId ++ "|" ++ String.fromInt m ++ "|" ++ outcome)
                                    iq.absentL
                        }
                }
        }


{-| Returns one `I|<member>|<representative uids>|n=<instances>` row per indexed
member, with `|blocked` added for a blocked member.
-}
indexSummary : Dict Int MemberInfo -> Dict String Int
indexSummary index =
    Dict.foldl
        (\m mi acc ->
            let
                uids =
                    memberRepsOf mi
                        |> List.map (\(Mono.AnonymousLambda _ uid) -> String.fromInt uid)
                        |> String.join ","

                n =
                    Dict.foldl (\_ groups a -> List.foldl (\g b -> b + g.count) a groups) 0 mi.buckets
            in
            Dict.insert
                ("I|"
                    ++ String.fromInt m
                    ++ "|"
                    ++ uids
                    ++ "|n="
                    ++ String.fromInt n
                    ++ (if mi.blocked then
                            "|blocked"

                        else
                            ""
                       )
                )
                1
                acc
        )
        Dict.empty
        index


{-| Returns, for every closure in the graph that has a source lambda, its
`lssMember`, filed under that source lambda's id, whether or not the closure is
indexed.
-}
collectSrcIndex : Array.Array (Maybe Mono.MonoNode) -> Dict Int (List (Maybe Int))
collectSrcIndex nodes =
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
                    List.foldl (\e a -> MonoTraverse.foldExprAccFirst noteSrc a e) acc (nodeExprs node)

                Nothing ->
                    acc
        )
        Dict.empty
        nodes


{-| Files one closure's `lssMember` under its source lambda's id, and ignores any
other expression.
-}
noteSrc : Dict Int (List (Maybe Int)) -> Mono.MonoExpr -> Dict Int (List (Maybe Int))
noteSrc acc expr =
    case expr of
        Mono.MonoClosure info _ _ ->
            case info.srcLambda of
                Just src ->
                    Dict.update (Id.toComparable src) (\v -> Just (info.lssMember :: Maybe.withDefault [] v)) acc

                Nothing ->
                    acc

        _ ->
            acc


{-| Records, on census, a site without an instance as `<host>|<why>` in the
`niGuard` tally, where `why` is the reason `postSettleTarget` gave.
-}
bumpNiGuard : String -> StampCtx -> StampCtx
bumpNiGuard why ctx =
    if not ctx.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | niGuard = bumpDictStr (ctx.hostGlobal ++ "|" ++ why) iq.niGuard } } }


{-| Records, on census, one site's outcome as `<host>|<outcome>` in the `byHost`
tally.
-}
bumpHost : String -> StampCtx -> StampCtx
bumpHost outcome ctx =
    if not ctx.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | byHost = bumpDictStr (ctx.hostGlobal ++ "|" ++ outcome) iq.byHost } } }


{-| Adds one to the count at `k`, starting from zero.
-}
bumpDict : Int -> Dict Int Int -> Dict Int Int
bumpDict k d =
    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d


{-| Adds one to the count at `k`, starting from zero.
-}
bumpDictStr : String -> Dict String Int -> Dict String Int
bumpDictStr k d =
    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d


{-| Records, on census, a site whose set has other than one member in the
`multiSites` tally, keyed `<size>|<kinds>|<n>id|<identities>`: the number of
members, their distinct kind letters, and how many distinct code objects they
name followed by those names (`memberIdentityOf`).

When `memberKinds` is empty a single `DISARMED` row is counted instead, because
without the interned keys every member would look like a distinct code object.

-}
noteMultiSite : Dict Int String -> Bool -> List Int -> AbiCloningStats -> AbiCloningStats
noteMultiSite memberKinds censusOn ms stats =
    if not censusOn then
        stats

    else if Dict.isEmpty memberKinds then
        let
            iq =
                stats.instQual
        in
        { stats | instQual = { iq | multiSites = bumpDictStr "DISARMED|set ECO_REPORT_LSS=1 too" iq.multiSites } }

    else
        let
            idents =
                distinctSorted (List.map (memberIdentityOf memberKinds) ms)

            kinds =
                String.concat (distinctSorted (List.map (memberKindOf memberKinds) ms))

            key =
                String.fromInt (List.length ms)
                    ++ "|"
                    ++ kinds
                    ++ "|"
                    ++ String.fromInt (List.length idents)
                    ++ "id|"
                    ++ String.join "," idents

            iq =
                stats.instQual
        in
        { stats | instQual = { iq | multiSites = bumpDictStr key iq.multiSites } }


{-| Returns the kind letter that begins a member's interned key, or `"?"` when the
key is not known.
-}
memberKindOf : Dict Int String -> Int -> String
memberKindOf memberKinds mid =
    case Dict.get mid memberKinds of
        Just k ->
            String.left 1 k

        Nothing ->
            "?"


{-| Returns the second `|`-separated field of a member's interned key, which names
the code object, so that `g|G|...` and `p|G|...` both give `G`. A key with one
field is returned whole, and a member with no key gives `"?"` followed by its
id.
-}
memberIdentityOf : Dict Int String -> Int -> String
memberIdentityOf memberKinds mid =
    case Dict.get mid memberKinds of
        Just k ->
            case String.split "|" k of
                _ :: ident :: _ ->
                    ident

                _ ->
                    k

        Nothing ->
            "?" ++ String.fromInt mid


{-| Returns the distinct strings of `xs` in ascending order.
-}
distinctSorted : List String -> List String
distinctSorted xs =
    Dict.keys (List.foldl (\x d -> Dict.insert x () d) Dict.empty xs)


{-| Returns the representative lambda id of each of a member's layout groups.
-}
memberRepsOf : MemberInfo -> List Mono.LambdaId
memberRepsOf mi =
    Dict.foldl
        (\_ groups acc -> List.foldl (\g a -> g.rep.lambdaId :: a) acc groups)
        []
        mi.buckets


{-| Returns a short name for the form of a callee expression, used in census keys:
`local`, `recordAccess`, `callResult`, `global`, `kernel`, `closureLiteral`,
`case`, `if`, `let`, or `other`.
-}
calleeShape : Mono.MonoExpr -> String
calleeShape f =
    case f of
        Mono.MonoVarLocal _ _ ->
            "local"

        Mono.MonoRecordAccess _ _ _ ->
            "recordAccess"

        Mono.MonoCall _ _ _ _ _ ->
            "callResult"

        Mono.MonoVarGlobal _ _ _ ->
            "global"

        Mono.MonoVarKernel _ _ _ _ _ ->
            "kernel"

        Mono.MonoClosure _ _ _ ->
            "closureLiteral"

        Mono.MonoCase _ _ _ _ _ ->
            "case"

        Mono.MonoIf _ _ _ ->
            "if"

        Mono.MonoLet _ _ _ ->
            "let"

        _ ->
            "other"


{-| The verdict for a singleton site whose member has instances: which instance to
stamp and how, or why not.

`Stamp` is a site that supplies exactly the arguments its callee type's first
stage takes, where a group has that parameter and return layout.

`StampFlat` is a site that supplies more arguments than its callee type's first
stage, where the curried type flattened to that many parameters matches a
group. Its stamp is the same as `Stamp`'s.

`StampStaged` is a site that supplies more arguments than its callee type's
first stage, where only that first stage matches a group. Its stamp is the same
as `Stamp`'s, so the call supplies more arguments than the stamp's `captureAbi`
lists.

`StampPap` carries an instance and a count `k`: the callee value is that
instance partially applied to `k` arguments.

`Decline` carries the reason, which the census keys use, and the function that
counts the decline.

-}
type Resolution
    = Stamp Instance
    | StampPap Instance Int
    | StampStaged Instance
    | StampFlat Instance
    | Decline String (StampCtx -> StampCtx)


{-| Chooses the stamp for a call with `argCount` arguments to a member through a
callee of type `calleeType`, whose outermost arrow takes `fargs` to `fret`, or
declines.

A blocked member declines. Otherwise `argCount` is compared with the number of
parameters the outermost arrow takes. Fewer decline. Exactly that many look for the
group with the same parameter and return layout, and failing that for a
partial application (`resolvePapSuffix`). More look first for a group matching
the type flattened to `argCount` parameters (`flattenedResolution`), then for
one matching the first stage alone (`resolveStagedFirstStage`).

A matching group is stamped only when its representative has no `Char` capture,
its capture types agree and its fingerprints agree, and each failure is a
decline of its own, checked in that order.

-}
resolveRepresentative : Mono.MonoType -> List Mono.MonoType -> Mono.MonoType -> Int -> MemberInfo -> Resolution
resolveRepresentative calleeType fargs fret argCount memberInfo =
    if memberInfo.blocked then
        Decline "blocked" bumpBlocked

    else if argCount < List.length fargs then
        Decline "arityUnder" bumpShapeArityUnder

    else if argCount > List.length fargs then
        -- A curried callee type may be applied flat: try it
        -- peeled to the argument count first.
        case flattenedResolution argCount calleeType memberInfo of
            Just resolution ->
                resolution

            Nothing ->
                resolveStagedFirstStage fargs fret memberInfo

    else
        -- Every group whose representative matches the site exactly is filed
        -- in the site's own bucket: `eqLayout` implies equal
        -- `shallowLayoutKey`s (tests/Compiler/IR/MonoTest.elm), so equal
        -- `siteFingerprint`s. Scanning every bucket in key order therefore finds
        -- the same first match as scanning the site's bucket, without building
        -- the site's key; it is built only on a miss, to count it.
        case resolveInGroups fargs fret argCount (List.concat (Dict.values memberInfo.buckets)) of
            Just resolution ->
                resolution

            Nothing ->
                if Dict.member (siteFingerprint fargs fret) memberInfo.buckets then
                    resolvePapSuffix fargs fret argCount memberInfo bumpShapeLayout

                else
                    resolvePapSuffix fargs fret argCount memberInfo bumpShapeBucketMiss


{-| Returns the verdict for the first group in `groups` whose representative has
exactly the site's parameter and return layout, or `Nothing` when none has.
-}
resolveInGroups : List Mono.MonoType -> Mono.MonoType -> Int -> List LayoutGroup -> Maybe Resolution
resolveInGroups fargs fret argCount groups =
    case groups of
        [] ->
            Nothing

        g :: rest ->
            if g.paramCount == argCount && eqLayoutLists g.rep.paramTypes fargs && Mono.eqLayout g.rep.returnType fret then
                Just
                    (if not g.charFree then
                        Decline "char" bumpShapeChar

                     else if not g.unanimous then
                        Decline "abiMismatch" bumpAbiMismatch

                     else if g.fpUnanimous then
                        Stamp g.rep

                     else
                        Decline "bodyMismatch" bumpBodyMismatch
                    )

            else
                resolveInGroups fargs fret argCount rest


{-| Chooses a stamp for a call supplying more arguments than its callee type's
first stage, from a group matching that first stage, `fargs` to `fret`. It
declines as `arityOver` when no group matches.
-}
resolveStagedFirstStage : List Mono.MonoType -> Mono.MonoType -> MemberInfo -> Resolution
resolveStagedFirstStage fargs fret memberInfo =
    case Dict.get (siteFingerprint fargs fret) memberInfo.buckets of
        Nothing ->
            Decline "arityOver" bumpShapeArityOver

        Just groups ->
            stagedScan fargs fret groups


{-| Returns the verdict for the first group in `groups` matching `fargs` and
`fret`, with the same checks as `resolveInGroups`, or an `arityOver` decline.
-}
stagedScan : List Mono.MonoType -> Mono.MonoType -> List LayoutGroup -> Resolution
stagedScan fargs fret groups =
    case groups of
        [] ->
            Decline "arityOver" bumpShapeArityOver

        g :: rest ->
            if g.paramCount == List.length fargs && eqLayoutLists g.rep.paramTypes fargs && Mono.eqLayout g.rep.returnType fret then
                if not g.charFree then
                    Decline "char" bumpShapeChar

                else if not g.unanimous then
                    Decline "abiMismatch" bumpAbiMismatch

                else if g.fpUnanimous then
                    StampStaged g.rep

                else
                    Decline "bodyMismatch" bumpBodyMismatch

            else
                stagedScan fargs fret rest


{-| Flattens a curried function type until exactly `want` parameters have been
collected, and returns them with the type that remains after them.

The parameters are taken a whole stage at a time, so the result is `Nothing`
when a stage would take the count past `want`, and also when the type stops
being a function first. The annotations of the arrows flattened away are
dropped.

-}
peelStages : Int -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelStages want ty =
    peelGo want 0 [] ty


{-| Continues `peelStages` with `have` parameters collected so far, held in `acc`
one list per stage, in reverse.
-}
peelGo : Int -> Int -> List (List (Hashed Mono.MonoType)) -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelGo want have acc ty =
    case ty of
        Mono.MFunction _ params ret ->
            let
                have1 =
                    have + List.length params

                acc1 =
                    params :: acc
            in
            if have1 == want then
                Just ( List.map Hash.value (List.concat (List.reverse acc1)), Hash.value ret )

            else if have1 > want then
                Nothing

            else
                peelGo want have1 acc1 (Hash.value ret)

        _ ->
            Nothing


{-| Chooses a stamp for a call supplying more arguments than its callee type's
first stage, by flattening the callee type to `argCount` parameters, or returns
`Nothing` when the type does not flatten to exactly that count or no group has
that layout.

Unlike the exact path it never looks for a partial application: its stamp says
the call supplies every parameter the instance takes.

-}
flattenedResolution : Int -> Mono.MonoType -> MemberInfo -> Maybe Resolution
flattenedResolution argCount calleeType memberInfo =
    case peelStages argCount calleeType of
        Nothing ->
            Nothing

        Just ( flatArgs, flatRet ) ->
            case Dict.get (siteFingerprint flatArgs flatRet) memberInfo.buckets of
                Nothing ->
                    Nothing

                Just groups ->
                    flattenedScan argCount flatArgs flatRet groups


{-| Returns the verdict for the first group in `groups` matching the flattened
parameters and return, with the same checks as `resolveInGroups`, or `Nothing`
when no group matches.
-}
flattenedScan : Int -> List Mono.MonoType -> Mono.MonoType -> List LayoutGroup -> Maybe Resolution
flattenedScan argCount flatArgs flatRet groups =
    case groups of
        [] ->
            Nothing

        g :: rest ->
            if g.paramCount == argCount && eqLayoutLists g.rep.paramTypes flatArgs && Mono.eqLayout g.rep.returnType flatRet then
                Just
                    (if not g.charFree then
                        Decline "char" bumpShapeChar

                     else if not g.unanimous then
                        Decline "abiMismatch" bumpAbiMismatch

                     else if g.fpUnanimous then
                        StampFlat g.rep

                     else
                        Decline "bodyMismatch" bumpBodyMismatch
                    )

            else
                flattenedScan argCount flatArgs flatRet rest


{-| Looks for a group whose instance, partially applied to `k` arguments for some
`k` of at least one, takes the site's parameters and return: the parameters
after its first `k` match `fargs` and its return matches `fret`. All of the
member's groups are searched, in bucket-key order. `noMatch` counts the decline
when none matches.
-}
resolvePapSuffix : List Mono.MonoType -> Mono.MonoType -> Int -> MemberInfo -> (StampCtx -> StampCtx) -> Resolution
resolvePapSuffix fargs fret argCount memberInfo noMatch =
    papScan fargs fret argCount (List.concat (Dict.values memberInfo.buckets)) noMatch


{-| Returns the verdict for the first group in `groups` with a matching partial
application. Besides the checks `resolveInGroups` makes, none of the first `k`
parameter types may be `Char`, since a stamp lists them among the capture
types.
-}
papScan : List Mono.MonoType -> Mono.MonoType -> Int -> List LayoutGroup -> (StampCtx -> StampCtx) -> Resolution
papScan fargs fret argCount groups noMatch =
    case groups of
        [] ->
            Decline "bucketOrLayoutMiss" noMatch

        g :: rest ->
            let
                k =
                    g.paramCount - argCount
            in
            if k >= 1 && eqLayoutLists (List.drop k g.rep.paramTypes) fargs && Mono.eqLayout g.rep.returnType fret then
                if not g.charFree || List.any ((==) Mono.MChar) (List.take k g.rep.paramTypes) then
                    -- The first k parameters sit in capture slots.
                    Decline "char" bumpShapeChar

                else if not g.unanimous then
                    Decline "abiMismatch" bumpAbiMismatch

                else if g.fpUnanimous then
                    StampPap g.rep k

                else
                    Decline "bodyMismatch" bumpBodyMismatch

            else
                papScan fargs fret argCount rest noMatch


{-| Returns the `ClosureKindId` number of member `m`, giving it the next unused
one on first use, and records a `stamp` row for the site on census.
-}
kindIdFor : Int -> StampCtx -> ( Int, StampCtx )
kindIdFor m ctx0 =
    let
        ctx =
            noteSite m "stamp" ctx0
    in
    case Dict.get m ctx.kindIds of
        Just kid ->
            ( kid, ctx )

        Nothing ->
            ( ctx.nextKind
            , { ctx | kindIds = Dict.insert m ctx.nextKind ctx.kindIds, nextKind = ctx.nextKind + 1 }
            )


{-| Counts one site declined because its member is blocked.
-}
bumpBlocked : StampCtx -> StampCtx
bumpBlocked ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedBlocked = stats.declinedBlocked + 1 } }


{-| The verdict for a singleton site whose member has no instance in the index.

`PsStamp` names the specialization the call is rewritten to call directly, and
says whether the target is a constructor.

`PsNoSpec` is a site that passed every check but where no specialization of the
target has the callee's layout.

`PsAmbiguous` is a site where no single specialization can be chosen, and
carries how many have the callee's layout.

`PsNotCandidate` carries the census key of the check that turned the site away.

`PsStampPap` is a partial application of a global, to be stamped as
`PapTarget` describes.

-}
type PostSettleOutcome
    = PsStamp Mono.SpecId Bool
    | PsNoSpec
    | PsAmbiguous Int
    | PsNotCandidate String
    | PsStampPap PapTarget


{-| Everything a stamp for a partial application of a global needs: the one
matching specialization, the number `k` of arguments the partial application
holds, and the specialization's parameter types split at `k`, the first `k` as
`captureTypes` since a global captures nothing of its own.

`sentinel` fills `fastEvaluator`, since a specialization has no lambda id of its
own. It is `AnonymousLambda home (negate specId - 1)`, with `home` the global's
module, so it is negative and differs from one specialization to another. The
stamp names the specialization in `fastEvaluatorSpec`.

-}
type alias PapTarget =
    { specId : Mono.SpecId
    , k : Int
    , captureTypes : List Mono.MonoType
    , paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , sentinel : Mono.LambdaId
    }


{-| Decides a singleton site whose member `m` has no instance, from the origin the
graph records for the member. `firstStage` is the number of parameters of the
callee type's outermost arrow.

A member with no recorded origin is turned away, with the first letter of its
interned key in the reason. A partial application of a global goes to
`papResolve`. A global function or a constructor is a candidate only when the
callee is a local variable, and `postSettleArity` then checks the argument
count. Kernels, accessors, and any other callee expression are turned away.

-}
postSettleTarget : Int -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleTarget m func firstStage argCount ctx =
    case Dict.get m ctx.origins of
        Nothing ->
            PsNotCandidate ("g1absent" ++ Maybe.withDefault "?" (Maybe.map (String.left 1) (Dict.get m ctx.memberKinds)))

        Just (Mono.OriginPap home name k) ->
            case papResolve home name k func firstStage argCount ctx of
                Ok target ->
                    PsStampPap target

                Err key ->
                    PsNotCandidate key

        Just (Mono.OriginGlobal home name) ->
            postSettleLocal (Mono.Global home name) False func firstStage argCount ctx

        Just (Mono.OriginCtor home name) ->
            postSettleLocal (Mono.Global home name) True func firstStage argCount ctx

        Just (Mono.OriginKernel prefix home name) ->
            postSettleKernel ( prefix, home, name ) func argCount ctx

        Just (Mono.OriginAccessor field) ->
            postSettleLocal (Mono.Accessor field) False func firstStage argCount ctx


{-| Decides a site whose member is the kernel `key` (prefix, home, name), called
through a local variable with `argCount` arguments (plans/eco-span-06 D1.1): the
specialization whose closure only forwards its parameters to that kernel
(`kernelForwarders`), at the callee type flattened to `argCount` parameters.
Every such specialization at that layout computes the same function, so the
smallest SpecId is taken. A kernel with no forwarder at the layout is turned away
as `g1kernelNoFwd`, a type that does not flatten to `argCount` parameters (an
under-applied call) as `g1kernelUnpeelable`.
-}
postSettleKernel : ( Name, Name, Name ) -> Mono.MonoExpr -> Int -> StampCtx -> PostSettleOutcome
postSettleKernel key func argCount ctx =
    case func of
        Mono.MonoVarLocal _ calleeType ->
            case peelStages argCount calleeType of
                Just ( fargs, fret ) ->
                    case
                        Dict.get key ctx.forwarders
                            |> Maybe.withDefault []
                            |> List.filter (\( _, params, ret ) -> eqLayoutLists params fargs && Mono.eqLayout ret fret)
                            |> List.map (\( specId, _, _ ) -> specId)
                            |> List.minimum
                    of
                        Just specId ->
                            PsStamp specId False

                        Nothing ->
                            PsNotCandidate "g1kernelNoFwd"

                Nothing ->
                    PsNotCandidate "g1kernelUnpeelable"

        _ ->
            PsNotCandidate ("g2" ++ calleeShape func)


{-| Decides a site whose member is the global function or constructor `target`
(`isCtor` says which): a candidate only when the callee is a local variable,
whose argument count `postSettleArity` then checks.
-}
postSettleLocal : Mono.Global -> Bool -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleLocal target isCtor func firstStage argCount ctx =
    case func of
        Mono.MonoVarLocal _ calleeType ->
            postSettleArity target isCtor calleeType firstStage argCount ctx

        _ ->
            PsNotCandidate ("g2" ++ calleeShape func)


{-| Decides a site whose member is the global `name` of module `home` partially
applied to `k` arguments: the stamp target when every check passes, and
otherwise the census key of the check that failed.

The callee must be a local variable, and its type must flatten to exactly
`argCount` parameters (`peelStages`). The specializations of the global that
match are those whose node is callable (`specFunctionRow`), whose parameter
count is `k` plus the site's, and whose parameters after the first `k` and
return match the site's apart from arrow annotations. Exactly one must match: two
specializations of one global can share a layout, so picking one of several
would be a guess. Its first `k` parameters must not include `Char`.

The key is `g1absentp|<verdict>|k=<k>|site=<firstStage>-><argCount>`, where
`firstStage` is the number of parameters of the callee type's outermost arrow,
except for a callee that is not a local variable, keyed
`g1absentp|papCallee-<form>`.

-}
papResolve : ModuleName.Canonical -> Name -> Int -> Mono.MonoExpr -> Int -> Int -> StampCtx -> Result String PapTarget
papResolve home name k func firstStage argCount ctx =
    let
        no reason =
            Err ("g1absentp|" ++ reason ++ "|k=" ++ String.fromInt k ++ "|site=" ++ String.fromInt firstStage ++ "->" ++ String.fromInt argCount)
    in
    case func of
        Mono.MonoVarLocal _ calleeType ->
            case peelStages argCount calleeType of
                Nothing ->
                    no "unpeelable"

                Just ( fargs, fret ) ->
                    let
                        specs =
                            Dict.get (Mono.toComparableGlobal (Mono.Global home name)) ctx.specsByGlobal
                                |> Maybe.withDefault []

                        ( matches, nonFn ) =
                            List.foldr
                                (\( specId, _ ) ( accM, accN ) ->
                                    case specFunctionRow specId ctx of
                                        Just ( params, ret ) ->
                                            if
                                                (List.length params == k + List.length fargs)
                                                    && eqLayoutLists (List.drop k params) fargs
                                                    && Mono.eqLayout ret fret
                                            then
                                                ( ( specId, params, ret ) :: accM, accN )

                                            else
                                                ( accM, accN )

                                        Nothing ->
                                            ( accM, True )
                                )
                                ( [], False )
                                specs
                    in
                    case matches of
                        [ ( specId, params, ret ) ] ->
                            if not ctx.charOk && List.any ((==) Mono.MChar) (List.take k params) then
                                no "papChar"

                            else
                                Ok
                                    { specId = specId
                                    , k = k
                                    , captureTypes = List.take k params
                                    , paramTypes = List.drop k params
                                    , returnType = ret
                                    , sentinel = Mono.AnonymousLambda home (negate specId - 1)
                                    }

                        [] ->
                            if List.isEmpty specs then
                                no "papNoSpec"

                            else if nonFn then
                                no "papNonFn"

                            else
                                no "papShapeMiss"

                        _ ->
                            no "papAmbiguous"

        _ ->
            Err ("g1absentp|papCallee-" ++ calleeShape func)


{-| Returns the parameter types and return type of a specialization whose node is
callable: a definition whose expression is a closure, a tail function, or a
constructor, whose parameters are its fields. Returns `Nothing` for any other
node and for a SpecId with no node.
-}
specFunctionRow : Mono.SpecId -> StampCtx -> Maybe ( List Mono.MonoType, Mono.MonoType )
specFunctionRow specId ctx =
    case Array.get specId ctx.specNodes of
        Just (Just (Mono.MonoDefine (Mono.MonoClosure info body _) _)) ->
            Just ( List.map Tuple.second info.params, Mono.typeOf body )

        Just (Just (Mono.MonoTailFunc params body _)) ->
            Just ( List.map Tuple.second params, Mono.typeOf body )

        Just (Just (Mono.MonoCtor _ shape ty)) ->
            -- A constructor's parameters are its fields.
            Just ( shape.fieldTypes, Tuple.second (Mono.decomposeFunctionType ty) )

        _ ->
            Nothing


{-| Checks that a call through a local variable of type `calleeType` with
`argCount` arguments supplies the whole function, and if so picks the
specialization of `target` to call (`matchSpec`).

The call qualifies when `argCount` equals `firstStage`, the number of
parameters of the outermost arrow, which must be at least one, or is greater and the type
flattens to exactly `argCount` parameters. Either way the specialization is
matched against the unflattened callee type. Any other site is turned away as
`g3over` or `g3under`.

-}
postSettleArity : Mono.Global -> Bool -> Mono.MonoType -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleArity target isCtor calleeType firstStage argCount ctx =
    if firstStage >= 1 && firstStage == argCount then
        matchSpec target isCtor calleeType ctx

    else if argCount > firstStage then
        case peelStages argCount calleeType of
            Just _ ->
                matchSpec target isCtor calleeType ctx

            Nothing ->
                PsNotCandidate
                    ("g3over|"
                        ++ String.fromInt firstStage
                        ++ "->"
                        ++ String.fromInt argCount
                        ++ "|unpeelable"
                    )

    else
        PsNotCandidate ("g3under|" ++ String.fromInt firstStage ++ "->" ++ String.fromInt argCount)


{-| Picks the specialization of `target` to call: the only one whose type equals
`calleeType`, or failing that the only one equal to it apart from arrow
annotations.

Returns `PsNoSpec` when none matches even by layout, and `PsAmbiguous` when
neither rule gives exactly one. Two specializations of one global with the same
layout can compute different functions, so a choice among several is never
made.

-}
matchSpec : Mono.Global -> Bool -> Mono.MonoType -> StampCtx -> PostSettleOutcome
matchSpec target isCtor calleeType ctx =
    let
        ( layoutMatches, exactMatches ) =
            List.foldr
                (\(( _, specType ) as e) ( accL, accE ) ->
                    if Mono.eqLayout specType calleeType then
                        ( e :: accL
                        , if specType == calleeType then
                            e :: accE

                          else
                            accE
                        )

                    else
                        ( accL, accE )
                )
                ( [], [] )
                (Dict.get (Mono.toComparableGlobal target) ctx.specsByGlobal
                    |> Maybe.withDefault []
                )
    in
    case ( exactMatches, layoutMatches ) of
        ( [ ( specId, _ ) ], _ ) ->
            PsStamp specId isCtor

        ( [], [ ( specId, _ ) ] ) ->
            PsStamp specId isCtor

        ( [], [] ) ->
            PsNoSpec

        ( _, many ) ->
            PsAmbiguous (List.length many)


{-| Counts one singleton site whose member is not in the index and which was
neither rewritten nor stamped.
-}
bumpNoInstance : StampCtx -> StampCtx
bumpNoInstance ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedNoInstance = stats.declinedNoInstance + 1 } }


{-| Counts one decline in `declinedShape` and, through `sub`, in one of its
sub-reasons, so the sub-reasons add up to `declinedShape`.
-}
bumpShapeWith : (AbiCloningStats -> AbiCloningStats) -> StampCtx -> StampCtx
bumpShapeWith sub ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = sub { stats | declinedShape = stats.declinedShape + 1 } }


{-| The counter for a call that supplies fewer arguments than its callee type's
first stage takes.
-}
bumpShapeArityUnder : StampCtx -> StampCtx
bumpShapeArityUnder =
    bumpShapeWith
        (\st ->
            { st
                | declinedShapeArity = st.declinedShapeArity + 1
                , declinedShapeArityUnder = st.declinedShapeArityUnder + 1
            }
        )


{-| The counter for a call that supplies more arguments than its callee type's
first stage takes, where no group matches.
-}
bumpShapeArityOver : StampCtx -> StampCtx
bumpShapeArityOver =
    bumpShapeWith
        (\st ->
            { st
                | declinedShapeArity = st.declinedShapeArity + 1
                , declinedShapeArityOver = st.declinedShapeArityOver + 1
            }
        )


{-| The counter for a call whose parameter and return layout has no bucket and no
partial application matches.
-}
bumpShapeBucketMiss : StampCtx -> StampCtx
bumpShapeBucketMiss =
    bumpShapeWith (\st -> { st | declinedShapeBucketMiss = st.declinedShapeBucketMiss + 1 })


{-| The counter for a call whose bucket has no group with its layout and no partial
application matches.
-}
bumpShapeLayout : StampCtx -> StampCtx
bumpShapeLayout =
    bumpShapeWith (\st -> { st | declinedShapeLayout = st.declinedShapeLayout + 1 })


{-| The counter for a call whose matching group has a `Char` capture, or whose
partial application holds a `Char` argument.
-}
bumpShapeChar : StampCtx -> StampCtx
bumpShapeChar =
    bumpShapeWith (\st -> { st | declinedShapeChar = st.declinedShapeChar + 1 })


{-| Counts one site declined because its group's capture types disagree.
-}
bumpAbiMismatch : StampCtx -> StampCtx
bumpAbiMismatch ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedAbiMismatch = stats.declinedAbiMismatch + 1 } }


{-| Counts one site declined because its group's fingerprints disagree.
-}
bumpBodyMismatch : StampCtx -> StampCtx
bumpBodyMismatch ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedBodyMismatch = stats.declinedBodyMismatch + 1 } }



-- ============================================================================
-- ====== FINGERPRINT ======
-- ============================================================================


{-| Returns the fingerprint of an instance (`instanceFingerprint`).
-}
fpOf : Instance -> Fingerprint
fpOf inst =
    instanceFingerprint inst.info inst.body


{-| A rendering of a closure, from its header and body, that two closures share
when one is a copy of the other's code (`instanceFingerprint`). Two
fingerprints are compared with `==`.

`text` is the rendering with each type left out and `fpTypeMark` in its place.
`types` holds those types, last first, each as its `Mono.specKeyType`
representative, so no type is written out as text. Two fingerprints are equal
exactly when their texts would be equal with each mark replaced by its type's
`Mono.toComparableMonoType` string, except in two cases. The string writes the
field names and field types of a record one after the other, so two record
types can share it (see `Mono.specKeyType`); here they differ. And string and character
literals are written without quotes, so a literal whose characters look like
the rest of the text, or include `fpTypeMark`, could make two texts with types
written out equal and these not, or the other way round.

-}
type alias Fingerprint =
    { text : String
    , types : List (Hashed Mono.MonoType)
    }


{-| Returns the fingerprint of a closure, from its header and body.

Source regions are left out. Local names, and the lambda ids of the closure and
of the closures inside it, are replaced by numbers in order of first appearance,
so copies that differ only in freshly chosen names and ids render alike. Types
are held as their `Mono.specKeyType` representatives, so the fingerprint
conflates whatever `Mono.toComparableMonoType` conflates (for example
`LPartial` and `LSet`), apart from the record case described on `Fingerprint`.

Some things are not rendered at all: the closure's own type (the types of
closures inside it are), the home module of lambda ids and the
`fastEvaluatorSpec` of each `CallInfo`. A lambda id that a `CallInfo` refers to
and that has not been numbered yet is written as `x` followed by its uid.
String and character literals are written without quotes.

-}
instanceFingerprint : Mono.ClosureInfo -> Mono.MonoExpr -> Fingerprint
instanceFingerprint info body =
    let
        ( frags, types, _ ) =
            fpClosureParts info body ( [], [], { lamMap = Dict.empty, nextLam = 0, nameMap = Dict.empty, nextName = 0 } )
    in
    { text = String.concat (List.reverse frags), types = types }


{-| Appends a local name as its number, numbering it on first appearance.
-}
fpName : String -> FpState -> FpState
fpName name ( acc, types, ctx ) =
    case Dict.get name ctx.nameMap of
        Just pos ->
            ( ("n" ++ String.fromInt pos) :: acc, types, ctx )

        Nothing ->
            ( ("n" ++ String.fromInt ctx.nextName) :: acc
            , types
            , { ctx | nameMap = Dict.insert name ctx.nextName ctx.nameMap, nextName = ctx.nextName + 1 }
            )


{-| The numbering built up while a fingerprint is rendered: the numbers given so
far to lambda ids and to local names, and the next of each to give.
-}
type alias FpCtx =
    { lamMap : Dict Int Int -- lambda uid to its number
    , nextLam : Int
    , nameMap : Dict String Int -- local name to its number
    , nextName : Int
    }


{-| A fingerprint being built: its text fragments so far and its types so far,
each newest first, and the numbering.
-}
type alias FpState =
    ( List String, List (Hashed Mono.MonoType), FpCtx )


{-| Appends a fragment of text.
-}
fpStr : String -> FpState -> FpState
fpStr s ( acc, types, ctx ) =
    ( s :: acc, types, ctx )


{-| Appends a type: `fpTypeMark` to the text, and the type's `Mono.specKeyType`
representative to the types. `Mono.hashChild` of a composite the smart
constructors built is a view of it, so a type that is its own representative
costs no copy and no walk beyond `Mono.specKeyType`'s check.
-}
fpTy : Mono.MonoType -> FpState -> FpState
fpTy t ( acc, types, ctx ) =
    ( fpTypeMark :: acc, Mono.hashChild (Mono.specKeyType t) :: types, ctx )


{-| The text that stands for a type in a fingerprint's `text`.
-}
fpTypeMark : String
fpTypeMark =
    "\u{0001}"


{-| Appends the lambda id of a closure being rendered as the next number, and
records the number for `fpLamRef`. Lambda ids are unique in the graph, so a
rendered body holds each closure once and every closure gets a new number.
-}
fpLam : Mono.LambdaId -> FpState -> FpState
fpLam (Mono.AnonymousLambda _ uid) ( acc, types, ctx ) =
    ( ("l" ++ String.fromInt ctx.nextLam) :: acc
    , types
    , { ctx | lamMap = Dict.insert uid ctx.nextLam ctx.lamMap, nextLam = ctx.nextLam + 1 }
    )


{-| Appends a lambda id that a `CallInfo` refers to: its number when it has one,
and otherwise `x` followed by its raw uid.
-}
fpLamRef : Mono.LambdaId -> FpState -> FpState
fpLamRef (Mono.AnonymousLambda _ uid) (( _, _, ctx ) as st) =
    case Dict.get uid ctx.lamMap of
        Just pos ->
            fpStr ("l" ++ String.fromInt pos) st

        Nothing ->
            fpStr ("x" ++ String.fromInt uid) st


{-| Appends a closure's lambda id, source lambda, member, captures, parameters,
closure kind, capture ABI and body. Its type is not included.
-}
fpClosureParts : Mono.ClosureInfo -> Mono.MonoExpr -> FpState -> FpState
fpClosureParts info body st =
    st
        |> fpStr "Clo("
        |> fpLam info.lambdaId
        |> fpStr ";src="
        |> fpStr
            (case info.srcLambda of
                Just sl ->
                    String.fromInt (Id.toComparable sl)

                Nothing ->
                    "-"
            )
        |> fpStr (";mem=" ++ fpMaybeInt info.lssMember ++ ";caps=[")
        |> fpCaps info.captures
        |> fpStr "];params=["
        |> fpParams info.params
        |> fpStr ("];ck=" ++ fpClosureKind info.closureKind ++ ";cabi=")
        |> fpCaptureAbi info.captureAbi
        |> fpStr ";"
        |> fpExpr body
        |> fpStr ")"


{-| Appends each capture's name, its flag and its expression.
-}
fpCaps : List ( String, Mono.MonoExpr, Bool ) -> FpState -> FpState
fpCaps caps st =
    List.foldl
        (\( n, e, b ) a ->
            a
                |> fpName n
                |> fpStr
                    (if b then
                        "!"

                     else
                        "="
                    )
                |> fpExpr e
                |> fpStr ","
        )
        st
        caps


{-| Appends each parameter's name and type.
-}
fpParams : List ( String, Mono.MonoType ) -> FpState -> FpState
fpParams params st =
    List.foldl (\( n, t ) a -> a |> fpName n |> fpStr ":" |> fpTy t |> fpStr ",") st params


{-| Renders an optional number, with `-` for `Nothing`.
-}
fpMaybeInt : Maybe Int -> String
fpMaybeInt m =
    case m of
        Just i ->
            String.fromInt i

        Nothing ->
            "-"


{-| Renders a closure kind, with `-` for `Nothing`.
-}
fpClosureKind : Mono.MaybeClosureKind -> String
fpClosureKind mck =
    case mck of
        Just (Mono.Known (Mono.ClosureKindId k)) ->
            "K" ++ String.fromInt k

        Nothing ->
            "-"


{-| Appends a capture ABI's capture, parameter and return types, or `-` for
`Nothing`.
-}
fpCaptureAbi : Maybe Mono.CaptureABI -> FpState -> FpState
fpCaptureAbi mabi st =
    case mabi of
        Nothing ->
            fpStr "-" st

        Just abi ->
            st
                |> fpStr "{c="
                |> fpTys abi.captureTypes
                |> fpStr ";p="
                |> fpTys abi.paramTypes
                |> fpStr ";r="
                |> fpTy abi.returnType
                |> fpStr "}"


{-| Appends each type of a list.
-}
fpTys : List Mono.MonoType -> FpState -> FpState
fpTys ts st =
    List.foldl (\t a -> a |> fpTy t |> fpStr ",") st ts


{-| Renders a list of numbers, separated by commas.
-}
fpInts : List Int -> String
fpInts xs =
    String.join "," (List.map String.fromInt xs)


{-| Appends every field of a `CallInfo` except `fastEvaluatorSpec` and the advisory
`setArity`.
-}
fpCallInfo : Mono.CallInfo -> FpState -> FpState
fpCallInfo ci st =
    st
        |> fpStr
            ((case ci.callModel of
                Mono.FlattenedExternal ->
                    "FE"

                Mono.StageCurried ->
                    "SC"
             )
                ++ "|sa="
                ++ fpInts ci.stageArities
                ++ (if ci.isSingleStageSaturated then
                        "|s1"

                    else
                        "|s0"
                   )
                ++ "|ir="
                ++ String.fromInt ci.initialRemaining
                ++ "|ra="
                ++ fpInts ci.remainingStageArities
                ++ "|ck="
                ++ fpClosureKind ci.closureKind
                ++ "|ca="
            )
        |> fpCaptureAbi ci.captureAbi
        |> fpStr "|fe="
        |> (\a ->
                case ci.fastEvaluator of
                    Just lid ->
                        fpLamRef lid a

                    Nothing ->
                        fpStr "-" a
           )
        |> fpStr
            ("|pp="
                ++ fpMaybeInt ci.fastPapPrefix
                ++ "|"
                ++ (case ci.callKind of
                        Mono.CallDirectKnownSegmentation ->
                            "KS"

                        Mono.CallDirectFlat ->
                            "DF"

                        Mono.CallGenericApply ->
                            "GA"

                        Mono.CallSegmentationUnknown ->
                            "SU"
                   )
                ++ "|rt="
            )
        |> fpTy ci.evaluatorReturnType
        -- The pre-erasure type a `Debug` call prints: after `EraseWrappers` it is
        -- the only difference between `Debug.toString` at `String` and at an
        -- erased `Box String`, whose closures must not be interchanged.
        |> (\a ->
                case ci.printType of
                    Just pt ->
                        a |> fpStr "|pt=" |> fpTy pt

                    Nothing ->
                        a
           )
        -- The callback a template kernel call calls directly (plans/eco-span-03 D3).
        |> (\a ->
                case ci.callbackStamp of
                    Just (Mono.CallbackLambda lid spec caps) ->
                        List.foldl fpTy (a |> fpStr ("|cb" ++ fpMaybeInt spec ++ "=") |> fpLamRef lid) caps

                    Just (Mono.CallbackSpec specId) ->
                        a |> fpStr ("|cbs=" ++ String.fromInt specId)

                    Just (Mono.CallbackPap specId bound) ->
                        List.foldl fpTy (a |> fpStr ("|cbp=" ++ String.fromInt specId ++ ":")) bound

                    Nothing ->
                        a
           )


{-| Appends an expression, with the type of each node that has one, leaving out
regions.
-}
fpExpr : Mono.MonoExpr -> FpState -> FpState
fpExpr expr st =
    case expr of
        Mono.MonoLiteral lit t ->
            st |> fpStr ("Li(" ++ fpLit lit ++ "):") |> fpTy t

        Mono.MonoVarLocal name t ->
            st |> fpStr "VL(" |> fpName name |> fpStr "):" |> fpTy t

        Mono.MonoVarGlobal _ specId t ->
            st |> fpStr ("VG(" ++ String.fromInt specId ++ "):") |> fpTy t

        Mono.MonoVarKernel _ prefix home name t ->
            st |> fpStr ("VK(" ++ prefix ++ "." ++ home ++ "." ++ name ++ "):") |> fpTy t

        Mono.MonoList _ items t ->
            st |> fpStr "Ls[" |> fpExprs items |> fpStr "]:" |> fpTy t

        Mono.MonoClosure info body t ->
            st |> fpClosureParts info body |> fpStr ":" |> fpTy t

        Mono.MonoCall _ func args t callInfo ->
            st
                |> fpStr "Ca("
                |> fpExpr func
                |> fpStr ",["
                |> fpExprs args
                |> fpStr "];ci="
                |> fpCallInfo callInfo
                |> fpStr "):"
                |> fpTy t

        Mono.MonoTailCall name args t ->
            st
                |> fpStr "TC("
                |> fpName name
                |> fpStr ",["
                |> (\a -> List.foldl (\( n, e ) acc -> acc |> fpName n |> fpStr "=" |> fpExpr e |> fpStr ",") a args)
                |> fpStr "]):"
                |> fpTy t

        Mono.MonoIf branches final t ->
            st
                |> fpStr "If(["
                |> (\a -> List.foldl (\( c, b ) acc -> acc |> fpExpr c |> fpStr "->" |> fpExpr b |> fpStr ";") a branches)
                |> fpStr "],"
                |> fpExpr final
                |> fpStr "):"
                |> fpTy t

        Mono.MonoLet def body t ->
            st |> fpStr "Le(" |> fpDef def |> fpStr "," |> fpExpr body |> fpStr "):" |> fpTy t

        Mono.MonoDestruct dtor body t ->
            st |> fpStr "De(" |> fpDtor dtor |> fpStr "," |> fpExpr body |> fpStr "):" |> fpTy t

        Mono.MonoCase n1 n2 decider jumps t ->
            st
                |> fpStr "Cs("
                |> fpName n1
                |> fpStr ","
                |> fpName n2
                |> fpStr ","
                |> fpDecider decider
                |> fpStr ",j=["
                |> (\a -> List.foldl (\( i, e ) acc -> acc |> fpStr (String.fromInt i ++ "=") |> fpExpr e |> fpStr ",") a jumps)
                |> fpStr "]):"
                |> fpTy t

        Mono.MonoRecordCreate fields t ->
            st |> fpStr "Rc[" |> fpNamedExprs fields |> fpStr "]:" |> fpTy t

        Mono.MonoRecordAccess record name t ->
            st |> fpStr "Ra(" |> fpExpr record |> fpStr ("." ++ name ++ "):") |> fpTy t

        Mono.MonoRecordUpdate record updates t ->
            st |> fpStr "Ru(" |> fpExpr record |> fpStr ",[" |> fpNamedExprs updates |> fpStr "]):" |> fpTy t

        Mono.MonoTupleCreate _ items t ->
            st |> fpStr "Tu[" |> fpExprs (Mono.tupleToList items) |> fpStr "]:" |> fpTy t

        Mono.MonoUnit ->
            fpStr "U" st

        Mono.MonoAccessorValue _ name t ->
            st |> fpStr ("Av(" ++ name ++ "):") |> fpTy t


{-| Appends each expression of a list.
-}
fpExprs : List Mono.MonoExpr -> FpState -> FpState
fpExprs items st =
    List.foldl (\e a -> a |> fpExpr e |> fpStr ",") st items


{-| Appends each field name, as written, and its expression.
-}
fpNamedExprs : List ( String, Mono.MonoExpr ) -> FpState -> FpState
fpNamedExprs fields st =
    List.foldl (\( n, e ) a -> a |> fpStr (n ++ "=") |> fpExpr e |> fpStr ",") st fields


{-| Renders a literal behind a one-letter tag. Strings and characters are written
as they are, without quotes.
-}
fpLit : Mono.Literal -> String
fpLit lit =
    case lit of
        Mono.LBool b ->
            if b then
                "BT"

            else
                "BF"

        Mono.LInt i ->
            "I" ++ String.fromInt i

        Mono.LFloat f ->
            "F" ++ String.fromFloat f

        Mono.LChar c ->
            "C" ++ c

        Mono.LStr s ->
            "S" ++ s


{-| Appends a let definition: its name, a tail definition's parameters, and its
expression.
-}
fpDef : Mono.MonoDef -> FpState -> FpState
fpDef def st =
    case def of
        Mono.MonoDef name e ->
            st |> fpName name |> fpStr "=" |> fpExpr e

        Mono.MonoTailDef name params e ->
            st |> fpName name |> fpStr "([" |> fpParams params |> fpStr "])=" |> fpExpr e


{-| Appends a destructuring binding: the name it binds, the path it reads, and its
type.
-}
fpDtor : Mono.MonoDestructor -> FpState -> FpState
fpDtor (Mono.MonoDestructor name path t) st =
    st |> fpName name |> fpStr "<-" |> fpPath path |> fpStr ":" |> fpTy t


{-| Appends a destructuring path.
-}
fpPath : Mono.MonoPath -> FpState -> FpState
fpPath path st =
    case path of
        Mono.MonoIndex i ck t sub ->
            st |> fpStr ("Ix" ++ String.fromInt i ++ fpContainer ck ++ ":") |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoField name t sub ->
            st |> fpStr ("Fd" ++ name ++ ":") |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoUnbox t sub ->
            st |> fpStr "Ub:" |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoRoot name t ->
            st |> fpStr "Rt" |> fpName name |> fpStr ":" |> fpTy t


{-| Renders a container kind.
-}
fpContainer : Mono.ContainerKind -> String
fpContainer ck =
    case ck of
        Mono.ListContainer ->
            "@L"

        Mono.Tuple2Container ->
            "@2"

        Mono.Tuple3Container ->
            "@3"

        Mono.CustomContainer n ->
            "@C" ++ n


{-| Appends a decision tree, rendering its tests with `DT.testToComparable`.
-}
fpDecider : Mono.Decider Mono.MonoChoice -> FpState -> FpState
fpDecider decider st =
    case decider of
        Mono.Leaf choice ->
            st |> fpStr "Lf(" |> fpChoice choice |> fpStr ")"

        Mono.Chain tests success failure ->
            st
                |> fpStr "Ch(["
                |> (\a -> List.foldl (\( p, t ) acc -> acc |> fpDtPath p |> fpStr ("?" ++ DT.testToComparable t ++ ";")) a (NE.toList tests))
                |> fpStr "],"
                |> fpDecider success
                |> fpStr ","
                |> fpDecider failure
                |> fpStr ")"

        Mono.FanOut path edges fallback ->
            st
                |> fpStr "Fo("
                |> fpDtPath path
                |> fpStr ",["
                |> (\a -> List.foldl (\( t, d ) acc -> acc |> fpStr (DT.testToComparable (DT.fromFanTest t) ++ "->") |> fpDecider d |> fpStr ";") a (NE.toList edges))
                |> fpStr "],"
                |> fpDecider fallback
                |> fpStr ")"


{-| Appends a decision-tree leaf: an inline expression or a jump number.
-}
fpChoice : Mono.MonoChoice -> FpState -> FpState
fpChoice choice st =
    case choice of
        Mono.Inline e ->
            st |> fpStr "In(" |> fpExpr e |> fpStr ")"

        Mono.Jump j ->
            fpStr ("Jm" ++ String.fromInt j) st


{-| Appends a decision-tree path.
-}
fpDtPath : Mono.MonoDtPath -> FpState -> FpState
fpDtPath path st =
    case path of
        Mono.DtRoot name t ->
            st |> fpStr "dR" |> fpName name |> fpStr ":" |> fpTy t

        Mono.DtIndex i ck t sub ->
            st |> fpStr ("dI" ++ String.fromInt i ++ fpContainer ck ++ ":") |> fpTy t |> fpStr "." |> fpDtPath sub

        Mono.DtUnbox t sub ->
            st |> fpStr "dU:" |> fpTy t |> fpStr "." |> fpDtPath sub

