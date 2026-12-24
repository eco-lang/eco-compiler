module Compiler.Monomorphize.Solver.Engine exposing
    ( S, Step, Failure(..), WorkItem(..)
    , MonoKeys, MonoKeysRecord, MonoKeysCensus, disabledMonoKeys, recordFilingType
    , traverse, traverseNonempty, foldlS, liftIO
    , freshVar, enqueueSpec, scheduleReferenced
    , StaleLog, StaleDemand, emptyStaleLog, recordDemand, LoopWrite(..), recordWrite, familyNumber
    , ReadGuard, withGuard, noteRead, unionFact, targetFact, kernelFact, kernelText, ifaceNodeOf, ifaceNodeOfId, linkedNodeOf, unionOf, classOf, classesFor, kernelAliasesOf
    , freshStore, resetItem, arraySetGrowing
    , mvarIdKey, pointKey
    , GlobalRef, globalIdOf, globalRef, mintGlobalId, nodeOf, nodeOfMono, nodeOfId, nodeGlobals, annotationOf, annotationOfId, lssSignatureOf, putLssSignature
    , AliasKey, AliasVerdict(..), ArrowFact, Env, GroundingStats, ItemAux, LayoutQualStats, LssMemberTable, LssSignature, LssStats, FamilyKey(..), KeyQualifier(..), MemberKey(..), MemberSource(..), MonoMemo, NumberInstance, NumberMultiEntry, QEntry(..), QPre(..), QShadowStats, SettledStats, SigFlowStats, SpecTally, bumpAppliedArrow, bumpArgFlowCensus, bumpArgFlowCensusBy, bumpCompletionJoin, bumpCompletionJoinNoop, bumpEdgeInstalled, bumpFlowDegraded, bumpKernelFactHit, bumpKernelLicensed, bumpTopMixedFlexSig, bumpWidenedByCf, bumpWidenedByKernel, bumpWidenedBySigSize, clearResidualReads, clearedAux, consS, consDeepS, crashFailure, emptyItemAux, emptyLssStats, emptyMemberTable, emptyMonoMemo, groundSetMembers, groundStandaloneMemberIdFor, insertVar, markDirty, rootTieKey, internMemberKey, isLocalMultiTarget, isScalarVar, kernelMemberIdFor, annoToken, lambdaInstanceMemberId, layoutQualKey, localInstanceTagFor, localVarInfo, lookupCallMemo, lookupSchemeMono, lookupVar, markFlexCtorSpec, memberIdFor, memberKeyToString, memberTokens, parseCaptureSig, printCaptureSig, CaptureSigEntry, SigToken(..), SigMember(..), membersClass, memoizedSignatureTrivial, mixTag, qualifiedRawKey, notePendingFailure, numberMultiRootType, papMemberIdFor, papMemberKey, putAliasVerdict, putCallMemo, putSchemeMono, recordLocalInstance, recordMuTied, widenConsumed, recordNumberInstance, recordSpecWidenedKey, renderCaptureSig, renderFailure, restoredAux, scoped, specIdsForGlobal, specWidenedKeyOf, srcLambdaKey, standaloneMemberGlobal, standaloneMemberIdFor, standaloneMemberKernel, trivialSignature, withCaptureSig, withLocalMulti, withNumberMulti, withScratchStore
    )

{-| The state the solver-based monomorphizer threads through all of its work,
and the primitives over that state which the other `Compiler.MonoSolver`
modules share.

Monomorphization turns a polymorphic program into one in which every function
is used at one concrete type. The solver engine does it one _work item_ at a
time. A work item is one specialization, or _spec_: one global definition at
one concrete `MonoType`, named by a `SpecId`. Translating a work item loads the
definition's types into a union-find _point store_ (an `IO.State` from
`Compiler.Type.State.IO`), unifies them with the demanded type, and reads the
results back as `MonoType`s. Each work item starts with a fresh store, and every
store numbers its Points from 0, so a Point means nothing outside the store that
minted it.

That fact divides `S` in two. The run-global fields live for the whole run: the
worklist, the specialization registry, the translated nodes,
the lambda-set signatures and member table, the classification memos and the
hash-cons table `intern`. The per-item fields are replaced by `resetItem`
before each work item: the store, `memo` (MVarId to Point), `revMemo` (Point to
the first MVarId that minted it), the local variable environment, the
multi-instance stacks and `itemAux`. The `itemAux` fields that `clearedAux`
empties are _store-scoped_: `withScratchStore` runs a step against a separate
store, so it clears those fields on the way in and restores them on the way out.
`lssRootAnn` also holds a Point but is carried across the swap unchanged.

`Step a` is `S -> ( a, S )`: plain state passing, with no failure channel. A
broken internal invariant aborts the process through `crashFailure`. A spec watchdog trip in `enqueueSpec` is instead
recorded in `ItemAux.pendingFailure`, for the driver in
`Compiler.Monomorphize.Solver.Monomorphize` to report once the item finishes. The few
combinators kept (`traverse`, `traverseNonempty`, `foldlS`, `scoped`,
`withScratchStore`, `liftIO`) take the state directly, and callers write their
sequencing as explicit `case ... of ( a, s1 )` chains: a function whose results
are tuple literals can have its multi-result return promoted by the native
backend (`Backend.buildSretPromoted`), and one written as a combinator chain
cannot.

**Lambda-set specialization (LSS).** With `env.lss.enabled` on, every function
type carries a _lambda set_: the function values that can reach that position.
Each such value is a _member_, named by an integer _member id_. Member ids come
from one supply, `nextMemberId`, and one key table, `LssMemberTable.byKey`, so
minting a member is get-or-create on its key, a `MemberKey`. The key forms,
written as the strings `memberKeyToString` renders them, are:

  - `g|<global>`, a reference to a global function, and `c|<global>`, a
    constructor used as a value. These are _provisional_: when a set is read
    back at a concrete arrow, `groundSetMembers` rewrites them to _ground_
    members `g|<global>|<typeKey>`, one per global and instantiation layout.
  - `k|<home>.<name>`, a kernel function, and `a|<field>`, a record accessor.
  - `p|<global>|<n>`, a partial application of a global with `n` arguments
    supplied. It is never grounded and never treated as the global itself,
    because a direct call to the global would drop the supplied arguments.
  - `l|<raw>|<qualifier>`, one instance of a source lambda, where `raw` is the
    lambda's id from `AssignMVarIds` and the qualifier names the spec it was
    translated in (see `lambdaInstanceMemberId`). A definition's root lambda
    uses its global's `g|<global>|<qualifier>` key instead, so that it is the
    same member a grounded reference to the global gives.

The supply is seeded above the source lambda ids, so a raw lambda id and an
interned id never collide. A raw lambda id is used un-interned in signatures,
and wherever LSS is off or no spec is being translated.

Much of the file is census: `LssStats` and its sub-records, and the `bump*`
functions, which count events for the LSS report (`lss.report`). Some count
only when the report is on, and their docstrings say so; the others count
always. Two fields of `LssStats` are also read by the engine (see `LssStats`).

@docs S, Step, Failure, WorkItem
@docs traverse, traverseNonempty, foldlS, liftIO
@docs freshVar, enqueueSpec, scheduleReferenced
@docs StaleLog, StaleDemand, emptyStaleLog, recordDemand, LoopWrite, recordWrite, familyNumber
@docs ReadGuard, withGuard, noteRead, unionFact, targetFact, kernelFact, kernelText, ifaceNodeOf, ifaceNodeOfId, linkedNodeOf, unionOf, classOf, classesFor, kernelAliasesOf
@docs freshStore, resetItem, arraySetGrowing
@docs mvarIdKey, pointKey
@docs GlobalRef, globalIdOf, globalRef, mintGlobalId, nodeOf, nodeOfMono, nodeOfId, nodeGlobals, annotationOf, annotationOfId, lssSignatureOf, putLssSignature
@docs AliasKey, AliasVerdict, ArrowFact, Env, GroundingStats, ItemAux, LayoutQualStats, LssMemberTable, LssSignature, LssStats, FamilyKey, KeyQualifier, MemberKey, MemberSource, MonoMemo, NumberInstance, NumberMultiEntry, QEntry, QPre, QShadowStats, SettledStats, SigFlowStats, SpecTally, bumpAppliedArrow, bumpArgFlowCensus, bumpArgFlowCensusBy, bumpCompletionJoin, bumpCompletionJoinNoop, bumpEdgeInstalled, bumpFlowDegraded, bumpKernelFactHit, bumpKernelLicensed, bumpTopMixedFlexSig, bumpWidenedByCf, bumpWidenedByKernel, bumpWidenedBySigSize, clearResidualReads, clearedAux, consS, consDeepS, crashFailure, emptyItemAux, emptyLssStats, emptyMemberTable, emptyMonoMemo, groundSetMembers, groundStandaloneMemberIdFor, insertVar, markDirty, rootTieKey, internMemberKey, isLocalMultiTarget, isScalarVar, kernelMemberIdFor, annoToken, lambdaInstanceMemberId, layoutQualKey, localInstanceTagFor, localVarInfo, lookupCallMemo, lookupSchemeMono, lookupVar, markFlexCtorSpec, memberIdFor, memberKeyToString, memberTokens, parseCaptureSig, printCaptureSig, CaptureSigEntry, SigToken, SigMember, membersClass, memoizedSignatureTrivial, mixTag, qualifiedRawKey, notePendingFailure, numberMultiRootType, papMemberIdFor, papMemberKey, putAliasVerdict, putCallMemo, putSchemeMono, recordLocalInstance, recordMuTied, widenConsumed, recordNumberInstance, recordSpecWidenedKey, renderCaptureSig, renderFailure, restoredAux, scoped, specIdsForGlobal, specWidenedKeyOf, srcLambdaKey, standaloneMemberGlobal, standaloneMemberIdFor, standaloneMemberKernel, trivialSignature, withCaptureSig, withLocalMulti, withNumberMulti, withScratchStore

-}

import Array exposing (Array)
import Bitwise
import Compiler.Config as Config
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Intern as Intern exposing (Intern)
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.Solver.GlobalIds as GlobalIds exposing (GlobalIds)
import Compiler.Type.State.IO as IO
import Compiler.Type.Type as Type
import Compiler.Type.UnionFind as UF
import Data.BitSet as BitSet exposing (BitSet)
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict as CoreDict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import System.Crash as Crash



-- ====== STATE ======


{-| What the stale-demand check of `Compiler.Monomorphize.Solver.StaleCheck`
(`test.staleCheck`) records of the run; empty and untouched when `on` is
`False`. `cur` holds the demands (target spec, demanded type) of the item being translated;
`last` the demands of each spec's latest finished translation; `serialOf` that translation's
serial; `all` every demand ever made, newest first (root demands have `from` -1);
`actuals` every node type each spec's translations produced, newest first, and
`ins` every stored type they started from. `grew` lists the joins that made a
scheduled spec dirty. `reads` holds the facts the item being translated has read
beside those its definition names (`noteRead`), in every one of its passes, and
`readsOf` those of each spec's latest finished translation; `edgesOf` is the
references of each finished node, as `scheduleReferenced` was given them. The
rest are counts.

`facts` keeps, with `on` or without it, only what the state file needs of each
finished item (`Compiler.Monomorphize.Solver.SpecState`): `readsOf` and `writes`.
-}
type alias StaleLog =
    { on : Bool
    , facts : Bool
    , cur : List ( Int, Mono.MonoType )
    , last : CoreDict.Dict Int (List ( Int, Mono.MonoType ))
    , serialOf : CoreDict.Dict Int Int
    , all : List StaleDemand
    , actuals : CoreDict.Dict Int (List Mono.MonoType)
    , serial : Int
    , checked : Int
    , uncovered : Int
    , uncoveredNoTarget : Int
    , uncoveredRetrans : Int
    , examples : List String
    , satDiscarded : Int
    , ins : CoreDict.Dict Int (List Mono.MonoType)
    , grew : List { target : Int, from : Int, old : Mono.MonoType, demand : Mono.MonoType, new : Mono.MonoType }
    , injectedSets : Int
    , curWrites : List LoopWrite
    , writes : CoreDict.Dict Int (List LoopWrite)
    , reads : CoreDict.Dict String ()
    , readsOf : CoreDict.Dict Int (List String)
    , edgesOf : CoreDict.Dict Int (List Int) -- the specs each finished node references, with repeats: what `scheduleReferenced` was given
    }


{-| A write a translation makes to a run-wide table that a step after the work
loop reads, other than its node, its registry entry and the members it interns:
a μ-tied member (`LssMemberTable.muTied`), a constructor spec demanded with an
unresolved arrow (`LssStats.flexCtorSpecs`), a port (`S.ports`). Logged by item
while the demand log is on (`Compiler.Monomorphize.Solver.LoopCheck`).
-}
type LoopWrite
    = WroteMuTied Int
    | WroteFlexCtor Int
    | WrotePort Mono.PortRegistration


{-| Logs a write of the current item, when its facts are kept
(`StaleLog.facts`).
-}
recordWrite : LoopWrite -> S -> S
recordWrite w s =
    if s.staleLog.facts then
        let
            l =
                s.staleLog
        in
        { s | staleLog = { l | curWrites = w :: l.curWrites } }

    else
        s


{-| One demand: the demanding spec (-1 for a root), the serial of its translation, the
demanded spec and type.
-}
type alias StaleDemand =
    { from : Int, serial : Int, target : Int, tipe : Mono.MonoType }


{-| An empty stale-demand log, recording when `on`.
-}
emptyStaleLog : Bool -> StaleLog
emptyStaleLog on =
    { on = on, facts = on, cur = [], last = CoreDict.empty, serialOf = CoreDict.empty, all = [], actuals = CoreDict.empty, serial = 0, checked = 0, uncovered = 0, uncoveredNoTarget = 0, uncoveredRetrans = 0, examples = [], satDiscarded = 0, ins = CoreDict.empty, grew = [], injectedSets = 0, curWrites = [], writes = CoreDict.empty, reads = CoreDict.empty, edgesOf = CoreDict.empty, readsOf = CoreDict.empty }




-- ====== READS OF THE PROGRAM ======


{-| What one spec's translation may read of the program beside its filing key:
the facts its record names (`Compiler.Monomorphize.Solver.ReadSet`,
plans/incremental-front-end-05-skip-global-phase.md, S1). Set in `Env.guard`
only while `LoopCheck.alone` translates a spec again (`test.loopCheck` bit 16).

Every read of a program table by a translation goes through a function of this
module, which with a guard set stops the compiler, naming the spec and the
read, when the record has no fact for it.

`nodes` are the definitions read whole: the spec's own, and what it links to.
`globals` are those of which it reads the annotation, the signature and what
`ifaceNodeOf` is for. `vars` and `lambdas` are the ids its record's hashes
cover; a type variable numbered from `firstFresh` on was made by the solver and
has no class.

-}
type alias ReadGuard =
    { spec : String
    , nodes : Dict String ()
    , globals : Dict String ()
    , kernels : Dict String ()
    , unions : Dict String ()
    , vars : Dict Int Int
    , lambdas : Dict Int Int
    , firstFresh : Int
    }


{-| The state with the reads of the program checked against `guard`, or with
no check.
-}
withGuard : Maybe ReadGuard -> S -> S
withGuard guard s =
    let
        env : Env
        env =
            s.env
    in
    { s | env = { env | guard = guard } }


{-| `value`, read from a program table; crashes when the guard has no fact for
the read.
-}
allowed : ReadGuard -> Bool -> String -> a -> a
allowed guard known what value =
    if known then
        value

    else
        crashFailure (EngineBug ("read set: the translation of " ++ guard.spec ++ " reads " ++ what ++ ", which its record does not name"))


{-| Notes, while facts are kept (`StaleLog.facts`), that the item being translated reads the
fact `fact`, which its definition does not name (`unionFact`, `targetFact`,
`kernelFact`).
-}
noteRead : String -> S -> S
noteRead fact s =
    if s.staleLog.facts && Bitwise.and s.env.test.inject 4 == 0 then
        let
            l : StaleLog
            l =
                s.staleLog
        in
        { s | staleLog = { l | reads = CoreDict.insert fact () l.reads } }

    else
        s


{-| The fact that is the declaration of a custom type, or that there is none.
-}
unionFact : ModuleName.Canonical -> String -> String
unionFact home name =
    "union " ++ BodyHash.globalName (TOpt.Global home name)


{-| The fact that is what a translation reads of a global that a lambda-set
member named: its annotation, its signature and its interface.
-}
targetFact : TOpt.Global -> String
targetFact g =
    "target " ++ BodyHash.globalName g


{-| The fact that is the arity a kernel's aliases declare.
-}
kernelFact : ( String, String, String ) -> String
kernelFact k =
    "karity " ++ kernelText k


{-| A kernel's name as the facts write it.
-}
kernelText : ( String, String, String ) -> String
kernelText ( prefix, home, name ) =
    prefix ++ "/" ++ home ++ "." ++ name


{-| Returns the declaration of a custom type, if there is one, and notes the
read.
-}
unionOf : ModuleName.Canonical -> String -> Step (Maybe Can.Union)
unionOf home name s =
    let
        union : Maybe Can.Union
        union =
            Analysis.lookupUnion s.env.globalTypeEnv home name
    in
    ( case s.env.guard of
        Nothing ->
            union

        Just guard ->
            allowed guard (CoreDict.member (unionFact home name) guard.unions) (unionFact home name) union
    , noteRead (unionFact home name) s
    )


{-| Returns the super class the type checker gave a type variable.
-}
classOf : TypeIds.MVarId -> Env -> Maybe Vars.SuperType
classOf mid env =
    let
        class : Maybe Vars.SuperType
        class =
            CoreDict.get (mvarIdKey mid) env.superStatic
    in
    case env.guard of
        Nothing ->
            class

        Just guard ->
            allowed guard (classKnown guard mid) ("the class of type variable " ++ String.fromInt (mvarIdKey mid)) class


classKnown : ReadGuard -> TypeIds.MVarId -> Bool
classKnown guard mid =
    mvarIdKey mid >= guard.firstFresh || CoreDict.member (mvarIdKey mid) guard.vars


{-| Returns the table of super classes, for a walk of `t` that looks up the
variables of `t` in it.
-}
classesFor : Can.Type TypeIds.MVarId -> Env -> Dict Int Vars.SuperType
classesFor t env =
    case env.guard of
        Nothing ->
            env.superStatic

        Just guard ->
            allowed guard (typeVarsKnown guard t) "the class of a type variable of a type it loads" env.superStatic


typeVarsKnown : ReadGuard -> Can.Type TypeIds.MVarId -> Bool
typeVarsKnown guard t =
    case t of
        Can.TVar mid ->
            classKnown guard mid

        Can.TLambda _ a b ->
            typeVarsKnown guard a && typeVarsKnown guard b

        Can.TType _ _ args ->
            List.all (typeVarsKnown guard) args

        Can.TRecord fields ext ->
            Maybe.withDefault True (Maybe.map (classKnown guard) ext)
                && List.all (\(Can.FieldType _ ft) -> typeVarsKnown guard ft) (CoreDict.values fields)

        Can.TUnit ->
            True

        Can.TTuple a b c ->
            typeVarsKnown guard a && typeVarsKnown guard b && Maybe.withDefault True (Maybe.map (typeVarsKnown guard) c)

        Can.TAlias _ _ args aliasType ->
            List.all (\( mid, at ) -> classKnown guard mid && typeVarsKnown guard at) args
                && typeVarsKnown guard
                    (case aliasType of
                        Can.Holey inner ->
                            inner

                        Can.Filled inner ->
                            inner
                    )


{-| Returns each alias of a kernel among the program's definitions, with the
arity it declares; `Nothing` for a kernel with no alias.
-}
kernelAliasesOf : ( String, String, String ) -> Env -> Maybe (List ( String, Int ))
kernelAliasesOf k env =
    let
        aliases : Maybe (List ( String, Int ))
        aliases =
            CoreDict.get k env.kernelAliasArities
    in
    case env.guard of
        Nothing ->
            aliases

        Just guard ->
            allowed guard (CoreDict.member (kernelText k) guard.kernels) (kernelFact k) aliases


{-| Records a demand for spec `target` at `tipe`: into the current item's list while a spec is
being translated, otherwise as a root demand.
-}
recordDemand : Int -> Mono.MonoType -> S -> S
recordDemand target tipe s =
    if s.staleLog.on then
        let
            l =
                s.staleLog
        in
        case s.itemAux.currentSpecId of
            Just _ ->
                { s | staleLog = { l | cur = ( target, tipe ) :: l.cur } }

            Nothing ->
                { s | staleLog = { l | all = { from = -1, serial = 0, target = target, tipe = tipe } :: l.all } }

    else
        s


{-| Gives every boxed variable occurrence of a type its own id, from `next` on
(`test.freshVars`).
-}
freshBoxedVars : Mono.MonoType -> TypeIds.MVarId -> ( Mono.MonoType, TypeIds.MVarId )
freshBoxedVars t next =
    let
        kids hs n =
            List.foldr
                (\h ( acc, m ) ->
                    case freshBoxedVars (Hash.value h) m of
                        ( x, m1 ) ->
                            ( x :: acc, m1 )
                )
                ( [], n )
                hs
    in
    case t of
        Mono.MVar _ Mono.CEcoValue ->
            ( Mono.MVar next Mono.CEcoValue, Id.succ next )

        Mono.MList x ->
            Tuple.mapFirst Mono.mList (freshBoxedVars (Hash.value x) next)

        Mono.MTuple xs ->
            case xs of
                Mono.T2 a b ->
                    case kids [ a, b ] next of
                        ( [ a1, b1 ], n ) ->
                            ( Mono.mTuple (Mono.T2 a1 b1), n )

                        _ ->
                            ( t, next )

                Mono.T3 a b c ->
                    case kids [ a, b, c ] next of
                        ( [ a1, b1, c1 ], n ) ->
                            ( Mono.mTuple (Mono.T3 a1 b1 c1), n )

                        _ ->
                            ( t, next )

        Mono.MRecord fs ->
            CoreDict.foldl
                (\k h ( acc, n ) ->
                    case freshBoxedVars (Hash.value h) n of
                        ( x, n1 ) ->
                            ( CoreDict.insert k x acc, n1 )
                )
                ( CoreDict.empty, next )
                fs
                |> Tuple.mapFirst Mono.mRecord

        Mono.MCustom h n args ->
            Tuple.mapFirst (Mono.mCustom h n) (kids args next)

        Mono.MFunction anno args r ->
            case kids args next of
                ( args1, n ) ->
                    Tuple.mapFirst (Mono.mFunction anno args1) (freshBoxedVars (Hash.value r) n)

        _ ->
            ( t, next )


{-| Records the join of demand `tipe` that made spec `target` dirty between `before` and `after`.
-}
recordGrowth : Int -> Mono.MonoType -> S -> S -> S
recordGrowth target tipe before after =
    if after.staleLog.on && after.lssStats.joinChanged > before.lssStats.joinChanged && BitSet.member target before.scheduled then
        case ( Registry.lookupSpecKey target before.registry, Registry.lookupSpecKey target after.registry ) of
            ( Just ( _, old ), Just ( _, new ) ) ->
                let
                    l =
                        after.staleLog
                in
                { after | staleLog = { l | grew = { target = target, from = Maybe.withDefault -1 after.itemAux.currentSpecId, old = old, demand = tipe, new = new } :: l.grew } }

            _ ->
                after

    else
        after


{-| A unit of pending work on the worklist: translate the spec named by this
`SpecId`.
-}
type WorkItem
    = SpecializeGlobal Mono.SpecId


{-| The specs created so far for one global under LSS: how many, for the
per-global spec budget, and their ids, newest first.
-}
type alias SpecTally =
    { count : Int
    , ids : List Int
    }


{-| The tally of a global with no specs.
-}
emptySpecTally : SpecTally
emptySpecTally =
    { count = 0, ids = [] }


{-| Returns the ids of the specs created for `global`, newest first. The list is
empty when LSS is off, because the tally is kept only by the LSS path of
`enqueueSpec`.
-}
specIdsForGlobal : Mono.Global -> S -> List Int
specIdsForGlobal global s =
    case GlobalIds.idOf global s.globalIds of
        Just id ->
            case Array.get id s.specCountByGlobal of
                Just (Just tally) ->
                    tally.ids

                _ ->
                    []

        Nothing ->
            []


{-| What a definition's body says about the lambda set of one arrow in its
annotation, as part of an `LssSignature`.

`rep` is the smallest arrow ordinal whose set the body unified with this one,
so two arrows with equal `rep` share one set (in `twice : (a -> a) -> a -> a`
both arrows are one function value). `members` are the member ids the body
itself puts in this arrow's set. `top` means the body forces the set to ⊤,
the set that may hold anything. `topKind` records the cause of that ⊤ and is
meaningful only when `top` is set. `sources` are ordinals whose sets flow into
this one: an inclusion, not an equality, which a caller installs as directed
edges in its own store.

-}
type alias ArrowFact =
    { rep : Int
    , members : List Int
    , top : Bool
    , topKind : Int
    , sources : List Int
    }


{-| A definition's lambda-set signature: the facts a caller applies to the
arrows of a fresh instantiation of the definition's annotation.

`arrows` is indexed by arrow ordinal, the position of the arrow's set slot in
the slot array that `Store.loadTypeWithArrows` or
`Store.loadTypeIsolatedWithArrows` mints for that same annotation. `trivial`
means every fact is the default one (`trivialSignature`). `residual` restates
the `members` of each arrow as pairs of the arrow's representative ordinal
(`rep`) and its member ids, for a
caller to apply as constraints against a fresh instantiation.

-}
type alias LssSignature =
    { arrows : Array ArrowFact
    , trivial : Bool
    , residual : List ( Int, List Int )
    }


{-| The run's LSS counters and histograms, printed by the LSS report.

Most of them are census only. Two are also read by the engine.
`flexCtorSpecs` holds the constructor specs demanded by a construction whose
translated argument carried an unresolved arrow, and the settle pass
`settleVarCtorRows` reads it. `joinRounds` counts the rounds, after the
worklist drains, that re-translate dirty specs, and the driver stops with an
error when it reaches its cap; `retranslations` counts the specs those rounds
re-translate. Both stay 0 without a spec budget (MONO\_040). `kernelMissHist` is filled only under `lss.report`.

-}
type alias LssStats =
    { setsZonked : Int
    , mergedSpecs : Int -- specs `mergeConvergedSpecs` merged into another
    , mergeBodiesDiffer : Int -- of those, the ones whose body differs from the kept one's once SpecIds are merged and closures renumbered (B6)
    , mergeTies : Int -- classes whose kept spec SpecIds had to decide (`Monomorphize.canonicalMergeRemap`), expected 0
    , flexCtorSpecs : CoreDict.Dict Int ()
    , joinRounds : Int
    , retranslations : Int
    , widenedBySize : Int
    , widenedByKernel : Int
    , widenedByBudget : Int
    , devirtDirect : Int -- indirect calls through a one-member set of a constructor or function global, rewritten to direct calls
    , devirtKernel : Int -- calls through a set whose one member is a kernel or a kernel alias, rewritten to direct kernel calls
    , sizeHist : CoreDict.Dict Int Int -- set size at read-back -> count
    , unqualifiedLambdaMints : Int -- lambda instances minted with LSS on and no spec being translated

    -- Why a one-kernel set was not turned into a direct kernel call
    , declinedKernelShape : Int -- the call site's type is not the kernel's expected shape
    , declinedKernelCNumber : Int -- an unresolved number variable remains at the site
    , declinedKernelEmission : Int
    , declinedKernelArity : Int -- the call's arity is not the one the kernel is listed with
    , kernelUnsolvedHist : CoreDict.Dict String Int -- licensed kernels whose check at an occurrence failed -> count
    , kernelMissHist : CoreDict.Dict String Int -- "home.name" of kernels not on the direct-call list -> call sites

    -- How set writes and registry joins went
    , setWriteSkip : Int
    , setWriteFlex : Int
    , setWriteTopJoin : Int
    , setWriteUnion : Int
    , joinIdenticalHit : Int -- registry hit with a demand identical to the stored type
    , joinNoop : Int -- registry hit whose join changed nothing
    , joinChanged : Int -- registry hit whose join widened the stored type
    , completionJoins : Int
    , completionJoinNoop : Int
    , widenedSizeHist : CoreDict.Dict Int Int -- size -> count of sets widened to top for exceeding `maxSetSize`
    , slotsMinted : Int
    , grounding : GroundingStats
    , sigStats : SigFlowStats
    , layoutQual : LayoutQualStats
    }


{-| Census counters for minting lambda-instance members (see
`lambdaInstanceMemberId`).

`mints` counts every qualified lambda mint, including a definition's root
lambda. `shared` counts mints whose id was first minted under a different spec.
`fallback` counts mints whose spec had no recorded widened key and so were
qualified by `SpecId`. `tieBypass` counts mints where the spec's demand already
carried the very id the key gives, so no μ-tie was recorded. `instApplied`
counts mints that carried an instance tag, `instCapped` the instance tags
refused at the `maxInstances` cap, and `instRootSkip` the tags refused because
the lambda is a definition's root lambda.

The capture counters (plans/lss-capture-qualified-members.md):
`capQualified` counts plain mints whose key carries a capture signature
(`captureSigFor`); `capOpaque` the free locals left out of a signature because
they are local-multi functions or have no `varEnv` entry; `capMissing` the
mints of a lambda with no `Env.lambdaFreeLocals` entry; `memoHit` the mints
answered from `LssMemberTable.firstMint`; and `sigDrift`, under `lss.report`
only, the memo hits whose freshly rendered key differs from the one the id was
minted under. `tieChoice` counts the work items whose demand carries two or
more member ids for one lambda key, where the μ-tie takes the one with the
least stable token, and `tieEqual` those choices in which two ids had that
token, so that the smaller id was taken. It must be 0 (MONO\_039).

-}
type alias LayoutQualStats =
    { mints : Int
    , shared : Int
    , fallback : Int
    , tieBypass : Int
    , instApplied : Int
    , instCapped : Int
    , instRootSkip : Int
    , capQualified : Int
    , capOpaque : Int
    , capMissing : Int
    , memoHit : Int
    , sigDrift : Int
    , tieChoice : Int
    , tieEqual : Int
    }


{-| Census counters for `groundSetMembers`: provisional members rewritten to
ground ones, and provisional members left as they were because the arrow being
read back still contained unresolved type variables.
-}
type alias GroundingStats =
    { grounded : Int
    , deferred : Int
    }


{-| Census counters about how lambda sets flow through signatures, kernel
boundaries and call arguments, plus the two nested census records
`QShadowStats` and `SettledStats`.

`widenedBySigSize`, `topMixedFlexSig` and `topMixedFlexDemand` are policy
counters, bumped whether or not the report is on: the first counts signature
arrows whose member list exceeded `maxSetSize` and became ⊤, the other two
count sets resolved to ⊤ because a source they drew from was never written.
The other counters, and the dictionaries, are filled only under `lss.report`
(`qShadow` and `qInfer` follow the census settings their writers check).
`kernelFactHits` counts kernel boundaries handled by a positional fact row and
`kernelLicensed` those passed through by a license. `multiSetsByArrow` maps an
arrow's `ArrowId` to the union of every set of two or more members read back
there, and `appliedArrows` counts how often each arrow was applied to an
argument. Both are keyed by `ArrowId` and survive `resetItem`, so they gather
across specs.

-}
type alias SigFlowStats =
    { widenedBySigSize : Int
    , widenedByCf : Int
    , kernelFactHits : Int
    , kernelLicensed : Int
    , edgesInstalled : Int
    , flowDegraded : Int -- container subtrees joined both ways, not directed, that could carry a set
    , multiSetsByArrow : CoreDict.Dict Int (List Int)
    , appliedArrows : CoreDict.Dict Int Int
    , topMixedFlexSig : Int
    , topMixedFlexDemand : Int
    , argFlowCensus : CoreDict.Dict String Int -- census key -> count
    , settled : SettledStats
    , qShadow : QShadowStats -- scored per specialized item; a divergence here is expected
    , qInfer : QShadowStats -- scored per signature-inference unit
    }


{-| A census that compares two ways of computing lambda sets, accumulated
across work items.

The store computes each set eagerly, joining members into a slot as they are
written. Alongside that, each write can be recorded as an inclusion constraint
(a `QEntry` in `ItemAux.qLog`), and at the end of an item the least solution of
those constraints is compared, slot class by slot class, with what the store
holds. A slot class is the set of slots the solver unified into one. `agree`
counts classes where the two answers are equal, and the `diverge*` counters
count the ways they differ. `unresolved` counts classes the store still holds
as unconstrained at the end of the item. `reaching` and `internal` split the
constrained classes by whether the definition's root type reaches them, and
are zero for an item without a root (`sigRoots` counts items with one).
`subMerged` and `subUnseen` classify the `divergeSub` classes by whether the
missing member appears elsewhere in the item's constraints. `divergeSamples`
holds a capped list of diverging classes for a person to read.

-}
type alias QShadowStats =
    { items : Int -- items with at least one recorded constraint
    , members : Int -- member constraints recorded
    , tops : Int -- top constraints recorded
    , edges : Int -- edge constraints recorded
    , classes : Int -- slot classes in the recorded constraints at item end
    , agree : Int -- classes where shadow == eager
    , divergeSuper : Int -- shadow ⊋ eager  (the constraint solution over-approximates: a missed absorb)
    , divergeSub : Int -- shadow ⊊ eager  (the constraint solution under-records: a write path not instrumented)
    , divergeTop : Int -- one side is ⊤ and the other is not
    , divergeOther : Int -- incomparable member sets
    , unresolved : Int -- classes still unconstrained at item end (no eager answer to compare)
    , edgeClasses : Int -- classes reached only through an edge, not by a direct member write
    , sigRoots : Int
    , reaching : Int
    , internal : Int
    , scratchDropped : Int -- constraints recorded inside a scratch store and dropped with it
    , subMerged : Int
    , subUnseen : Int
    , internAgree : Int -- `agree`, restricted to the `internal` classes
    , internDiverge : Int
    , divergeSamples : List String
    }


{-| A `QShadowStats` with every counter zero and no samples.
-}
emptyQShadowStats : QShadowStats
emptyQShadowStats =
    { items = 0, members = 0, tops = 0, edges = 0, classes = 0, agree = 0, divergeSuper = 0, divergeSub = 0, divergeTop = 0, divergeOther = 0, unresolved = 0, edgeClasses = 0, sigRoots = 0, reaching = 0, internal = 0, scratchDropped = 0, subMerged = 0, subUnseen = 0, internAgree = 0, internDiverge = 0, divergeSamples = [] }


{-| A census of the same set read-backs made during translation, repeated when
the item finishes, against the same store after every write in the item has
landed. It is filled only under `lss.report`.

`zonked` should equal the `setsZonked` counted during translation, less the
read-backs made inside scratch stores (`scratchDropped`), which cannot be
repeated because their store is gone. `causeTop` counts read-backs that are
still ⊤ and `causeVar` those that are still unresolved. `varArrows` and
`setArrows` count, per `ArrowId`, the read-backs that came out unresolved and
the ones that came out as a concrete set; they are empty unless arrow identity
is recorded (`ItemAux.arrowOfSlot`).

-}
type alias SettledStats =
    { items : Int -- items whose log was replayed
    , zonked : Int
    , hist : CoreDict.Dict Int Int -- set size at item end -> count
    , widenedBySize : Int
    , causeTop : Int
    , causeVar : Int
    , varArrows : CoreDict.Dict Int Int
    , setArrows : CoreDict.Dict Int Int
    , scratchDropped : Int
    }


{-| A `SettledStats` with every counter zero and every table empty.
-}
emptySettledStats : SettledStats
emptySettledStats =
    { items = 0, zonked = 0, hist = CoreDict.empty, widenedBySize = 0, causeTop = 0, causeVar = 0, varArrows = CoreDict.empty, setArrows = CoreDict.empty, scratchDropped = 0 }


{-| What a non-lambda member stands for, recorded in `LssMemberTable.sources`.

`SourceGlobal` is a global function or constructor. It is recorded for `g|`
and `c|` members, for ground `g|<global>|<typeKey>` members, and for a
definition's root lambda (see `lambdaInstanceMemberId`).

`SourceKernel` is a kernel function, as its prefix, home and name.

`SourcePap` is a partial application of a global with the given number of
arguments supplied. It is recorded only so that the member can be named; it is
not the global, and `standaloneMemberGlobal` gives no global for it.

-}
type MemberSource
    = SourceGlobal TOpt.Global
    | SourceKernel ( String, String, String )
    | SourcePap TOpt.Global Int


{-| The key a member is interned under in `LssMemberTable.byKey`, one
constructor per key form of the module docstring.

`KeyGlobal` is `g|<global>` and `KeyCtor` is `c|<global>`, the provisional
forms. `KeyGround` is `g|<global>|<qualifier>`, a ground member and a
definition's root lambda. `KeyKernel` is `k|<home>.<name>`, `KeyAccessor` is
`a|<field>`, and `KeyPap` is `p|<global>|<n>`. `KeyLambda` is a lambda
instance: its family key followed by its capture signature, `|c:<sig>`, when
the signature is not empty.

Two keys are one entry exactly when they are `==`, which is when their strings
(`memberKeyToString`) are equal, given that a type in a `KeyQualifier` is
built by `specWidenedKeyOf` (see `Mono.specKeyType` for the one theoretical
difference, in record types). Hashing a key reads the stored hash of its type
and builds no string.

-}
type MemberKey
    = KeyGlobal TOpt.Global
    | KeyCtor TOpt.Global
    | KeyGround TOpt.Global KeyQualifier
    | KeyKernel String String
    | KeyAccessor String
    | KeyPap TOpt.Global Int
    | KeyLambda FamilyKey String


{-| The family key of a lambda instance, `l|<raw>|<qualifier>`, followed by
`|#<tag>` when its instance tag is not 0 (`layoutQualKey`).
-}
type FamilyKey
    = FamilyKey Int KeyQualifier Int


{-| What qualifies a lambda or ground member by the spec or arrow it belongs
to: `QualType`, an annotation-widened type, as `specWidenedKeyOf` builds it;
or `QualSpecId`, the `SpecId` of a spec with no recorded widened key. A
rendered type never starts with a digit, so the two forms never shared a
string either.
-}
type KeyQualifier
    = QualType (Hashed Mono.MonoType)
    | QualSpecId Int


{-| Returns the key of an annotation-widened type, as it qualifies member keys:
the type normalized by `Mono.specKeyType`, as a `Hashed`. Equal keys are equal
`toComparableMonoType` strings of the type.
-}
specWidenedKeyOf : Mono.MonoType -> Hashed Mono.MonoType
specWidenedKeyOf widened =
    Mono.hashChild (Mono.specKeyType widened)


{-| Renders a member key as the string the key form stands for (see the
module docstring), for reports and the LSS census.
-}
memberKeyToString : MemberKey -> String
memberKeyToString key =
    case key of
        KeyGlobal g ->
            "g|" ++ TOpt.toComparableGlobal g

        KeyCtor g ->
            "c|" ++ TOpt.toComparableGlobal g

        KeyGround g qualifier ->
            "g|" ++ TOpt.toComparableGlobal g ++ "|" ++ keyQualifierToString qualifier

        KeyKernel home name ->
            "k|" ++ home ++ "." ++ name

        KeyAccessor field ->
            "a|" ++ field

        KeyPap g argCount ->
            "p|" ++ TOpt.toComparableGlobal g ++ "|" ++ String.fromInt argCount

        KeyLambda familyKey sig ->
            if sig == "" then
                familyKeyToString familyKey

            else
                familyKeyToString familyKey ++ "|c:" ++ sig


{-| Renders a family key as `l|<raw>|<qualifier>`, with `|#<tag>` appended when
the tag is not 0.
-}
familyKeyToString : FamilyKey -> String
familyKeyToString (FamilyKey raw qualifier instTag) =
    withInstTag instTag ("l|" ++ String.fromInt raw ++ "|" ++ keyQualifierToString qualifier)


{-| Renders a qualifier: the widened type's `toComparableMonoType` string, or
the `SpecId`.
-}
keyQualifierToString : KeyQualifier -> String
keyQualifierToString qualifier =
    case qualifier of
        QualType t ->
            Mono.toComparableMonoType (Hash.value t)

        QualSpecId specId ->
            String.fromInt specId


{-| The run's table of member keys and what is known about each member id.

`byKey` is the interning table: `MemberKey` to member id. Only `internMemberKey`
writes it, giving each new key a fresh id, so the table is injective and its
inversions (key by member id) do not depend on its fold order. `sources` says
what a non-lambda member stands for. `lambdaQualified` maps a qualified lambda
member to the lambda key it was minted from (the raw id, or the raw id mixed
with an instance tag) and the first spec that minted it; several specs can
share the id, so the spec is only the first. `muTied` holds the ids a μ-tie has
reused (see `lambdaInstanceMemberId`). `provisionalStandalone` holds exactly the
provisional `g|`/`c|` ids, with their global, and is what `groundSetMembers`
rewrites; ground ids are never in it. `specWidenedKeys` holds, at the index of
a `SpecId`, the key of its annotation-widened creation type (`specWidenedKeyOf`), recorded
once when the spec is created; a spec with none recorded is `Nothing` or past
the end. `rootLamOf` maps a raw lambda id to the global whose definition it is
the root lambda of; a lambda absent from it mints an `l|` key.

`firstMint` maps `( specId, lambda key )` to the id and key of that lambda
instance's first plain mint in that spec, so that every later mint of the
instance in the spec, at any mint site, in any saturation pass and in any
re-translation, returns the same id (see `lambdaMemberLayoutQualified`).
`familyOf` maps an `l|` member to the number of its _family key_, the key
`layoutQualKey` gives (the key without its capture signature), and `families`
interns family keys to those numbers in order of first use, `familyCount` being
the size of `families`; a capture signature names a captured lambda member by
its family number (`memberTokens`).

`internLog` and `familyLog` list the members and families interned since they
were last emptied, newest first, with their keys: `byKey` and `families` are
not cheap to invert, and `names.monoKeys` (`Compiler.Monomorphize.Solver.MonoKeys`)
reads the inversions at the end of every work item, so it drains the logs
there. Nothing else reads them; with the experiment off they only grow.

-}
type alias LssMemberTable =
    { byKey : Kv MemberKey Int
    , sources : Kv Int MemberSource
    , lambdaQualified : Kv Int ( Int, Int )
    , muTied : CoreDict.Dict Int ()
    , provisionalStandalone : Kv Int TOpt.Global
    , specWidenedKeys : Array (Maybe (Hashed Mono.MonoType))
    , rootLamOf : Kv Int TOpt.Global
    , firstMint : Kv ( Int, Int ) ( Int, MemberKey )
    , familyOf : Kv Int Int
    , families : Kv FamilyKey Int
    , familyCount : Int
    , internLog : List ( Int, MemberKey )
    , familyLog : List ( Int, FamilyKey )
    }


{-| The run's memos of type classifications that do not depend on the work
item, so they survive `resetItem`.

`schemeMono` holds the mono type of a callee whose type scheme has no type
variables, at the callee's global id (`S.globalIds`). `callMemo` holds, for a call
to a polymorphic callee at ground argument types, the callee's mono type, the
result's mono type and the `SpecId` it was enqueued as, keyed by a
`Mono.SpecKey`. `aliasMemo` holds what is known about an instantiation of a
type alias (see `AliasKey`).

-}
type alias MonoMemo =
    { schemeMono : Array (Maybe Mono.MonoType)
    , callMemo : Mono.SpecKeyMap ( Mono.MonoType, Mono.MonoType, Mono.SpecId )
    , aliasMemo : Kv AliasKey AliasVerdict
    }


{-| A `MonoMemo` with all three memo tables empty.
-}
emptyMonoMemo : MonoMemo
emptyMonoMemo =
    { schemeMono = Array.empty, callMemo = Mono.specKeyMapEmpty, aliasMemo = Kv.empty }


{-| The identity of one instantiation of a type alias, for `MonoMemo.aliasMemo`
and `ItemAux.groundLoads`.

An alias is defined once in its module, so its home, its name and its argument
types determine what it expands to. `args` holds the argument types only: the
ids paired with them in `Can.TAlias` are not part of the identity. The tables
are `Kv`s, so two keys are one entry exactly when they are `==`: the same home,
name and argument types.

-}
type alias AliasKey =
    { home : ModuleName.Canonical
    , name : String
    , args : List (Can.Type TypeIds.MVarId)
    }


{-| What the run has learned about one alias instantiation.

`AliasIneligible` means the instantiation is not memoised. `AliasGround`
carries its classification as a mono type, the interned copy from `S.intern`.

-}
type AliasVerdict
    = AliasIneligible
    | AliasGround Mono.MonoType


{-| Records a verdict for an alias instantiation in `MonoMemo.aliasMemo`,
replacing any earlier one. Entries are never removed.
-}
putAliasVerdict : AliasKey -> AliasVerdict -> S -> S
putAliasVerdict key v s =
    let
        m =
            s.monoMemo
    in
    { s | monoMemo = { m | aliasMemo = Kv.insert key v m.aliasMemo } }


{-| An `LssMemberTable` with no members registered.
-}
emptyMemberTable : LssMemberTable
emptyMemberTable =
    { byKey = Kv.empty, sources = Kv.empty, lambdaQualified = Kv.empty, muTied = CoreDict.empty, provisionalStandalone = Kv.empty, specWidenedKeys = Array.empty, rootLamOf = Kv.empty, firstMint = Kv.empty, familyOf = Kv.empty, families = Kv.empty, familyCount = 0, internLog = [], familyLog = [] }


{-| Adds a key and its member id to the interning table.
-}
insertMemberKey : MemberKey -> Int -> LssMemberTable -> LssMemberTable
insertMemberKey key mid t =
    { t | byKey = Kv.insert key mid t.byKey, internLog = ( mid, key ) :: t.internLog }


{-| Records that a member id stands for a global, replacing any earlier source.
-}
insertMemberGlobal : Int -> TOpt.Global -> LssMemberTable -> LssMemberTable
insertMemberGlobal mid g t =
    { t | sources = Kv.insert mid (SourceGlobal g) t.sources }


{-| Records that a member id stands for a kernel function, replacing any earlier
source.
-}
insertMemberKernel : Int -> ( String, String, String ) -> LssMemberTable -> LssMemberTable
insertMemberKernel mid k t =
    { t | sources = Kv.insert mid (SourceKernel k) t.sources }


{-| Marks a member id as a provisional member of the given global.
-}
insertMemberProvisional : Int -> TOpt.Global -> LssMemberTable -> LssMemberTable
insertMemberProvisional mid g t =
    { t | provisionalStandalone = Kv.insert mid g t.provisionalStandalone }


{-| An `LssStats` with every counter zero and every histogram empty.
-}
emptyLssStats : LssStats
emptyLssStats =
    { setsZonked = 0, mergedSpecs = 0, mergeBodiesDiffer = 0, mergeTies = 0, flexCtorSpecs = CoreDict.empty, joinRounds = 0, retranslations = 0, widenedBySize = 0, widenedByKernel = 0, widenedByBudget = 0, devirtDirect = 0, devirtKernel = 0, sizeHist = CoreDict.empty, unqualifiedLambdaMints = 0, declinedKernelShape = 0, declinedKernelCNumber = 0, declinedKernelEmission = 0, declinedKernelArity = 0, kernelUnsolvedHist = CoreDict.empty, kernelMissHist = CoreDict.empty, setWriteSkip = 0, setWriteFlex = 0, setWriteTopJoin = 0, setWriteUnion = 0, joinIdenticalHit = 0, joinNoop = 0, joinChanged = 0, completionJoins = 0, completionJoinNoop = 0, widenedSizeHist = CoreDict.empty, slotsMinted = 0, grounding = { grounded = 0, deferred = 0 }, sigStats = { widenedBySigSize = 0, widenedByCf = 0, kernelFactHits = 0, kernelLicensed = 0, edgesInstalled = 0, flowDegraded = 0, multiSetsByArrow = CoreDict.empty, appliedArrows = CoreDict.empty, topMixedFlexSig = 0, topMixedFlexDemand = 0, argFlowCensus = CoreDict.empty, settled = emptySettledStats, qShadow = emptyQShadowStats, qInfer = emptyQShadowStats }, layoutQual = { mints = 0, shared = 0, fallback = 0, tieBypass = 0, instApplied = 0, instCapped = 0, instRootSkip = 0, capQualified = 0, capOpaque = 0, capMissing = 0, memoHit = 0, sigDrift = 0, tieChoice = 0, tieEqual = 0 } }


{-| The signature that says nothing: no arrow facts, and trivial, so no
instantiation reads its arrows.
-}
trivialSignature : LssSignature
trivialSignature =
    { arrows = Array.empty
    , trivial = True
    , residual = []
    }


{-| Returns a source lambda's raw member id: its `SrcLambdaId` as an integer.
This is the id used for a lambda where no qualified id is minted (see
`lambdaInstanceMemberId`).
-}
srcLambdaKey : TypeIds.SrcLambdaId -> Int
srcLambdaKey =
    Id.toComparable


{-| Returns the instance tag for ordinal `ord` nested inside the enclosing tag
`tag`, so that the same ordinal inside two different enclosing instances gets
two different tags.

An instance tag of 0 means "not inside any instance". The `+ 1` keeps
`mixTag 0 ord` away from 0 for small ordinals, but the result is a hash and can
still be 0 by collision, in which case the instance is treated as untagged.

-}
mixTag : Int -> Int -> Int
mixTag tag ord =
    modBy 1073741789 (tag * 1000003 + ord + 1)


{-| Returns the instance tag under which instance `ord` of a let-bound
function is re-translated, given the enclosing tag in
`ItemAux.currentLocalInstance`.

A let-bound function used at several types is translated once per type, and
each translation is an _instance_ with an ordinal, 0 for the first. Lambdas
minted inside instance `ord` are tagged so that their member ids differ from
those of the other instances (see `lambdaInstanceMemberId`).

With LSS off the enclosing tag is returned unchanged. Ordinal 0 gets the
enclosing level's shared tag: 0 when the enclosing tag is 0, so a function with
one instance mints the same ids as if it had none, and `mixTag tag 0`
otherwise. Ordinal 0 must be composed under a non-zero tag because a lambda's
tag stands for the whole path of ordinals enclosing it: if a 0 after a
non-zero ordinal were dropped, (outer 0, inner 1) and (outer 1, inner 0) would
both get `mixTag 0 1`. Any other ordinal gets the enclosing tag composed with
`ord`, unless `stamp.maxInstances` is positive and `ord` is at or above it: then
the instance gets the shared tag and `instCapped` is counted. So a cap of `k`
gives at most `k` distinct tags per level, and a cap of 1 tags nothing.

-}
localInstanceTagFor : Int -> S -> ( Int, S )
localInstanceTagFor ord s =
    let
        cfg =
            s.env.lss.stamp

        outer =
            s.itemAux.currentLocalInstance

        -- The tag of this level's shared (ordinal-0 / capped) class.
        sharedTag =
            if outer == 0 then
                0

            else
                mixTag outer 0
    in
    if not s.env.lss.enabled then
        ( outer, s )

    else if ord == 0 then
        ( sharedTag, s )

    else if cfg.maxInstances > 0 && ord >= cfg.maxInstances then
        ( sharedTag, bumpInstanceQual (\lq -> { lq | instCapped = lq.instCapped + 1 }) s )

    else
        ( mixTag outer ord, s )


{-| Applies `f` to the `layoutQual` census counters.
-}
bumpInstanceQual : (LayoutQualStats -> LayoutQualStats) -> S -> S
bumpInstanceQual f s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | layoutQual = f stats.layoutQual } }


{-| Returns the instance tag for a mint of source lambda `raw`: the current
instance tag, or 0 when there is none or when `raw` is a definition's root
lambda.

A root lambda mints its global's ground key, which grounding also produces
from a plain reference to the global, and a reference carries no tag. A tag
would make the two ids differ, so it is refused and `instRootSkip` is counted.

-}
instanceQualTagFor : Int -> S -> ( Int, S )
instanceQualTagFor raw s =
    if s.itemAux.currentLocalInstance == 0 then
        ( 0, s )

    else if Kv.member raw s.lssMemberTable.rootLamOf then
        ( 0, bumpInstanceQual (\lq -> { lq | instRootSkip = lq.instRootSkip + 1 }) s )

    else
        ( s.itemAux.currentLocalInstance, s )


{-| Returns the key that names a lambda within one instance: the raw lambda id
when `instTag` is 0, otherwise the raw id mixed with the tag. It keys
`ItemAux.demandQualified` and the first component of
`LssMemberTable.lambdaQualified`.
-}
qualifiedRawKey : Int -> Int -> Int
qualifiedRawKey raw instTag =
    if instTag == 0 then
        raw

    else
        mixTag raw instTag


{-| Returns `key` with `|#<instTag>` appended, or `key` unchanged when
`instTag` is 0.
-}
withInstTag : Int -> String -> String
withInstTag instTag key =
    if instTag == 0 then
        key

    else
        key ++ "|#" ++ String.fromInt instTag


{-| Returns the member id for one instance of source lambda `lamId`, minted
while translating a spec.

One source lambda is translated once per spec of its enclosing definition, and
those copies can capture values of different layouts, so they must not all be
one member. With LSS on and a spec being translated
(`ItemAux.currentSpecId`), the id is interned under a key qualified by that
spec, as `lambdaMemberLayoutQualified` describes: by the spec's
annotation-widened creation key, so that specs differing only in lambda sets
the lambda does not capture share the id, by the instance tag when the lambda
is inside an instance of a let-bound function, and by its capture signature.
A definition's root lambda uses its global's `g|` key instead. One lambda
instance in one spec always gets one id, the id of its first mint there.

With LSS off the raw id (`srcLambdaKey`) is returned. With LSS on and no spec
being translated the raw id is returned too, and `unqualifiedLambdaMints` is
counted.

-}
lambdaInstanceMemberId : TypeIds.SrcLambdaId -> S -> ( Int, S )
lambdaInstanceMemberId lamId s0 =
    let
        raw =
            srcLambdaKey lamId
    in
    if not s0.env.lss.enabled then
        ( raw, s0 )

    else
        case s0.itemAux.currentSpecId of
            Just specId ->
                case instanceQualTagFor raw s0 of
                    ( instTag, s0i ) ->
                        lambdaInstanceMemberGo raw instTag specId s0i

            Nothing ->
                let
                    stats =
                        s0.lssStats
                in
                ( raw, { s0 | lssStats = { stats | unqualifiedLambdaMints = stats.unqualifiedLambdaMints + 1 } } )


{-| Returns the member id for lambda `raw` under instance tag `instTag` in spec
`specId`; it is `lambdaMemberLayoutQualified`.
-}
lambdaInstanceMemberGo : Int -> Int -> Int -> S -> ( Int, S )
lambdaInstanceMemberGo raw instTag specId s0 =
    lambdaMemberLayoutQualified raw instTag specId s0


{-| Returns the member id for lambda `raw`, under instance tag `instTag`,
minted while translating spec `specId`.

The key starts with the lambda's _family key_, `layoutQualKey`'s:
`l|<raw>|<widened key>` from the spec's annotation-widened creation key in
`specWidenedKeys`, or `l|<raw>|<specId>` when none was recorded, with the
instance tag appended when it is not 0. A lambda that is not a root lambda then
adds its _capture signature_ (`captureSigFor`, `withCaptureSig`): the lambda
sets of the function values its body uses without binding them, with a
captured lambda member named by its family. Two specs whose types differ only
in lambda sets that the lambda does not capture therefore give it one id, while
two copies of the lambda capturing functions with different sets get two ids,
and whatever receives them is specialized once for each
(plans/lss-capture-qualified-members.md). When `raw` is a definition's root
lambda (`rootLamOf`), the `l|<raw>` head of the family key is replaced by
`g|<global>`, so the id is the one grounding gives a reference to that global
at the same layout, and the id is recorded as a `SourceGlobal`.

The first plain mint of a lambda instance in a spec is recorded in
`LssMemberTable.firstMint`, and every later mint of that instance in that spec
returns the recorded id without rendering a signature again. Every mint site
(`classifyLambdaHead`, argument injection, a local-multi use, a recursive
self-reference) therefore gives the closure and the arrows it flows through one
id, whatever the variable environment held at each, and so does every
saturation pass and every re-translation of the spec.

Before minting, the spec's stored demand is consulted (`ItemAux.demandQualified`,
keyed by `qualifiedRawKey`). If the demand already carries an id for this
lambda and that id differs from the id this spec's mint gives (the recorded
first mint, or else the id the key has interned), the demand's id is returned
instead and recorded in `muTied`: this is the _μ-tie_. It stops a recursive
function whose specs keep feeding their own lambda back into their demand from
minting a new id, and so a new spec, at every step. A tie is never recorded as
a first mint, so a later re-translation ties afresh. When the demand's id is
the one the mint gives, nothing is recorded in `muTied` and the mint is counted
as a `tieBypass`. So one lambda in two same-layout specs can still get two ids,
when a demand carries a different one.

A definition's root lambda looks its tie up under `rootTieKey` instead, where
`Monomorphize.demandQualifiedFor` files the ground members of the spec's own
global that the demand carries, minted before or not. Whether the root lambda
is tied is then read from the demand alone, not from which specs were
translated earlier (LSS\_018, MONO\_039).

-}
lambdaMemberLayoutQualified : Int -> Int -> Int -> S -> ( Int, S )
lambdaMemberLayoutQualified raw instTag specId s0 =
    let
        qrk =
            qualifiedRawKey raw instTag

        tieKey =
            if isOwnRootLambda raw s0 then
                rootTieKey

            else
                qrk
    in
    case Kv.get ( specId, qrk ) s0.lssMemberTable.firstMint of
        Just ( mid, mintedKey ) ->
            case CoreDict.get tieKey s0.itemAux.demandQualified of
                Just tiedId ->
                    if tiedId == mid then
                        ( mid, bumpInstanceQual (\lq -> { lq | memoHit = lq.memoHit + 1, tieBypass = lq.tieBypass + 1 }) s0 )

                    else
                        ( tiedId, recordMuTied tiedId s0 )

                Nothing ->
                    ( mid, noteMemoHit raw instTag specId mintedKey s0 )

        Nothing ->
            case mintKeyFor raw instTag specId s0 of
                ( mk, s1 ) ->
                    case CoreDict.get tieKey s1.itemAux.demandQualified of
                        Just tiedId ->
                            if Kv.get mk.key s1.lssMemberTable.byKey == Just tiedId then
                                recordFirstMint mk qrk specId (mintLayoutQualifiedFold mk.foldedTo mk.key raw instTag specId mk.isFallback True s1)

                            else
                                ( tiedId, recordMuTied tiedId s1 )

                        Nothing ->
                            recordFirstMint mk qrk specId (mintLayoutQualifiedFold mk.foldedTo mk.key raw instTag specId mk.isFallback False s1)


{-| The key of `ItemAux.demandQualified` that the tie of the spec's own root
lambda is filed under. `qualifiedRawKey` gives no negative key.
-}
rootTieKey : Int
rootTieKey =
    -1


{-| Tells whether lambda `raw` is the root lambda of the global being
translated (`rootLamOf`, recorded before the lambda is minted).
-}
isOwnRootLambda : Int -> S -> Bool
isOwnRootLambda raw s =
    case ( Kv.get raw s.lssMemberTable.rootLamOf, s.currentGlobal ) of
        ( Just (TOpt.Global home name), Just (Mono.Global currentHome currentName) ) ->
            name == currentName && home == currentHome

        _ ->
            False


{-| The key a lambda instance mints under, as `mintKeyFor` builds it: `key` is
interned; `familyKey` is `layoutQualKey`'s key, without the capture signature;
`isFallback` says the spec had no widened key; `foldedTo` is the global whose
root lambda this is, whose `g|` key `key` then is; `sig` is the capture
signature, empty for a root lambda.
-}
type alias MintKey =
    { key : MemberKey
    , familyKey : FamilyKey
    , isFallback : Bool
    , foldedTo : Maybe TOpt.Global
    , sig : String
    }


{-| Returns the key lambda `raw` under instance tag `instTag` mints in spec
`specId`. A definition's root lambda (`rootLamOf`) has the `l|<raw>` head of
its family key replaced by `g|<global>`, so its id is the one grounding gives a
reference to that global at the same layout, and it gets no capture signature,
as it gets no instance tag (`instanceQualTagFor`). Any other lambda's key is its
family key with its capture signature appended (`withCaptureSig`).
-}
mintKeyFor : Int -> Int -> Int -> S -> ( MintKey, S )
mintKeyFor raw instTag specId s0 =
    let
        ( familyKey, isFallback ) =
            layoutQualKey s0.lssMemberTable.specWidenedKeys raw instTag specId
    in
    case Kv.get raw s0.lssMemberTable.rootLamOf of
        Just g ->
            let
                -- A root lambda's instance tag is always 0 (`instanceQualTagFor`), so its
                -- family key is `l|<raw>|<qualifier>` and the `g|` key keeps the qualifier.
                (FamilyKey _ qualifier _) =
                    familyKey
            in
            ( { key = KeyGround g qualifier
              , familyKey = familyKey
              , isFallback = isFallback
              , foldedTo = Just g
              , sig = ""
              }
            , s0
            )

        Nothing ->
            case captureSigFor raw s0 of
                ( sig, s1 ) ->
                    ( { key = withCaptureSig familyKey sig
                      , familyKey = familyKey
                      , isFallback = isFallback
                      , foldedTo = Nothing
                      , sig = sig
                      }
                    , s1
                    )


{-| Returns the number of a lambda family, giving it the next one if it has none.
-}
familyNumber : FamilyKey -> LssMemberTable -> ( Int, LssMemberTable )
familyNumber familyKey table =
    case Kv.get familyKey table.families of
        Just fam ->
            ( fam, table )

        Nothing ->
            let
                fam =
                    table.familyCount
            in
            ( fam
            , { table
                | families = Kv.insert familyKey fam table.families
                , familyCount = fam + 1
                , familyLog = ( fam, familyKey ) :: table.familyLog
              }
            )


{-| Records the plain mint `( mid, s )` of key `mk` as the first mint of lambda
key `qrk` in spec `specId` (`LssMemberTable.firstMint`). An `l|` member also has
its family recorded (`familyOf`), and a key with a capture signature is counted
as `capQualified`.
-}
recordFirstMint : MintKey -> Int -> Int -> ( Int, S ) -> ( Int, S )
recordFirstMint mk qrk specId ( mid, s ) =
    let
        table =
            s.lssMemberTable

        table1 =
            { table | firstMint = Kv.insert ( specId, qrk ) ( mid, mk.key ) table.firstMint }

        table2 =
            case mk.foldedTo of
                Just _ ->
                    table1

                Nothing ->
                    case familyNumber mk.familyKey table1 of
                        ( fam, t2 ) ->
                            { t2 | familyOf = Kv.insert mid fam t2.familyOf }

        s1 =
            { s | lssMemberTable = table2 }
    in
    if mk.sig == "" then
        ( mid, s1 )

    else
        ( mid, bumpInstanceQual (\lq -> { lq | capQualified = lq.capQualified + 1 }) s1 )


{-| Counts a mint answered from `firstMint` as `memoHit`. Under `lss.report` it
also renders the key afresh and counts `sigDrift` when the key differs from
`mintedKey`, the key the recorded id was minted under; the capture counters the
fresh rendering bumps are restored, so they count each instance once.
-}
noteMemoHit : Int -> Int -> Int -> MemberKey -> S -> S
noteMemoHit raw instTag specId mintedKey s0 =
    let
        s1 =
            bumpInstanceQual (\lq -> { lq | memoHit = lq.memoHit + 1 }) s0
    in
    if not s1.env.lss.report then
        s1

    else
        case mintKeyFor raw instTag specId s1 of
            ( mk, s2 ) ->
                let
                    lq1 =
                        s1.lssStats.layoutQual

                    restore lq =
                        { lq | capOpaque = lq1.capOpaque, capMissing = lq1.capMissing }
                in
                if mk.key == mintedKey then
                    bumpInstanceQual restore s2

                else
                    bumpInstanceQual (\lq -> restore { lq | sigDrift = lq.sigDrift + 1 }) s2


{-| Returns the member key of a lambda with family key `familyKey` and capture
signature `sig`. It is written `familyKey` followed by `|c:<sig>`, or
`familyKey` alone when `sig` is empty, so that a lambda that captures no
function value keeps the key it had before capture signatures. A family key
never contains `|c:` (it is `l|`, digits, a type rendering and an optional
`|#<tag>`), so a signed key never equals another lambda's family key.
-}
withCaptureSig : FamilyKey -> String -> MemberKey
withCaptureSig familyKey sig =
    KeyLambda familyKey sig


{-| Returns the capture signature of source lambda `raw`, from its free locals
in `Env.lambdaFreeLocals` and their types in the variable environment
(plans/lss-capture-qualified-members.md §3.2).

A free local that is a local-multi function, or has no `varEnv` entry, is
_opaque_: which instance or type it has is not known before the body is
translated, so it is left out and counted in `capOpaque`. A lambda with no
table entry gets the empty signature and is counted in `capMissing`. The rest
are rendered by `renderCaptureSig`.

-}
captureSigFor : Int -> S -> ( String, S )
captureSigFor raw s =
    case freeLocalsOf raw s.env of
        Nothing ->
            ( "", bumpInstanceQual (\lq -> { lq | capMissing = lq.capMissing + 1 }) s )

        Just names ->
            case captureEntries names s of
                ( pairs, opaque ) ->
                    ( renderCaptureSig s.lssMemberTable.familyOf pairs
                    , if opaque == 0 then
                        s

                      else
                        bumpInstanceQual (\lq -> { lq | capOpaque = lq.capOpaque + opaque }) s
                    )


{-| Returns the free locals of source lambda `raw`, if the table has it.
-}
freeLocalsOf : Int -> Env -> Maybe (List String)
freeLocalsOf raw env =
    let
        names : Maybe (List String)
        names =
            Array.get raw env.lambdaFreeLocals |> Maybe.andThen identity
    in
    case env.guard of
        Nothing ->
            names

        Just guard ->
            allowed guard (CoreDict.member raw guard.lambdas) ("the free locals of lambda " ++ String.fromInt raw) names


{-| Returns the free locals in `names` that have a type in the variable
environment and are not local-multi functions, each with that type, in the
order of `names`, and how many were left out.
-}
captureEntries : List String -> S -> ( List ( String, Mono.MonoType ), Int )
captureEntries names s =
    List.foldr
        (\name ( acc, opaque ) ->
            if List.any (\e -> e.defName == name) s.localMulti then
                ( acc, opaque + 1 )

            else
                case CoreDict.get name s.varEnv of
                    Just t ->
                        ( ( name, t ) :: acc, opaque )

                    Nothing ->
                        ( acc, opaque + 1 )
        )
        ( [], 0 )
        names


{-| Renders a capture signature from `( name, type )` pairs given in ascending
name order. A name whose type has no arrow is left out. Each other name gives
`name=` followed by the annotations of its type's arrows in
`Mono.arrowAnnosInOrder` order, each rendered by `annoToken` and joined with
`,`; the names are joined with `;`. No pair with an arrow gives the empty
string.
-}
renderCaptureSig : Kv Int Int -> List ( String, Mono.MonoType ) -> String
renderCaptureSig familyOf pairs =
    String.join ";"
        (List.filterMap
            (\( name, t ) ->
                case Mono.arrowAnnosInOrder t of
                    [] ->
                        Nothing

                    annos ->
                        Just (name ++ "=" ++ String.join "," (List.map (annoToken familyOf) annos))
            )
            pairs
        )


{-| Renders one arrow annotation for a capture signature: `[m1,m2]` for an
`LSet`, `~[m1,m2]` for an `LPartial`, and `?` for both `LTop` and `LVar`. A set
variable is numbered per zonk, so the same unknown could otherwise render two
ways, and neither ⊤ nor an unknown licenses a stamp. Members are rendered by
`memberTokens`.
-}
annoToken : Kv Int Int -> Mono.LambdaSetAnno -> String
annoToken familyOf anno =
    case anno of
        Mono.LSet ms ->
            "[" ++ memberTokens familyOf ms ++ "]"

        Mono.LPartial ms ->
            "~[" ++ memberTokens familyOf ms ++ "]"

        Mono.LTop _ ->
            "?"

        Mono.LVar _ ->
            "?"


{-| Renders the members of a set for a capture signature, sorted and without
duplicates, joined with `,`. A lambda member with a family in `familyOf` is
rendered `f<family>`, not by its own id; any other member by its id.

Naming a captured lambda by its family bounds a key's nesting at one level: a
lambda's key names the families of the lambdas it captures, never their
capture signatures. That is what keeps the set of keys finite, and so
monomorphization terminating, when recursion wraps lambdas inside lambdas that
alternate between recursion levels, which the μ-tie alone does not stop
(plans/lss-capture-qualified-members.md §3.2).

-}
memberTokens : Kv Int Int -> List Int -> String
memberTokens familyOf ms =
    String.join ","
        (sortedUnique
            (List.map
                (\m ->
                    case Kv.get m familyOf of
                        Just fam ->
                            "f" ++ String.fromInt fam

                        Nothing ->
                            String.fromInt m
                )
                ms
            )
        )


{-| One entry of a parsed capture signature (`parseCaptureSig`): a captured
local's name and the tokens of its arrows, in order.
-}
type alias CaptureSigEntry =
    ( String, List SigToken )


{-| One arrow's token in a capture signature: `?` (`SigUnknown`), or a set of
members, `[...]` (`SigSet False`) or `~[...]` (`SigSet True`), as `annoToken`
writes them.
-}
type SigToken
    = SigUnknown
    | SigSet Bool (List SigMember)


{-| One member in a capture signature's set: `f<family>` (`SigFamily`) or a
member id (`SigMember`), as `memberTokens` writes them.
-}
type SigMember
    = SigFamily Int
    | SigMember Int


{-| Parses a capture signature as `renderCaptureSig` writes it:
`name=tok,tok;name=tok`, where each `tok` is `?`, `[ms]` or `~[ms]` and `ms`
is `f<family>` or `<member id>` items joined by `,`. The empty string is the
empty signature. Returns `Nothing` for a string not of that form.
`printCaptureSig` writes a parsed signature back as the same string.

The stable names of NAME\_001 (`Compiler.Monomorphize.Solver.MemberNames`)
read a lambda member's signature through this, to name its members by their
keys instead of by their ids.

-}
parseCaptureSig : String -> Maybe (List CaptureSigEntry)
parseCaptureSig sig =
    if sig == "" then
        Just []

    else
        String.split ";" sig
            |> List.map parseSigEntry
            |> List.foldr (Maybe.map2 (::)) (Just [])


parseSigEntry : String -> Maybe CaptureSigEntry
parseSigEntry entry =
    case String.indexes "=" entry of
        i :: _ ->
            Maybe.map (\toks -> ( String.left i entry, toks ))
                (parseSigTokens (String.dropLeft (i + 1) entry) [])

        [] ->
            Nothing


parseSigTokens : String -> List SigToken -> Maybe (List SigToken)
parseSigTokens rest acc =
    let
        next tok after =
            if after == "" then
                Just (List.reverse (tok :: acc))

            else if String.startsWith "," after then
                parseSigTokens (String.dropLeft 1 after) (tok :: acc)

            else
                Nothing

        set partial body =
            case String.indexes "]" body of
                j :: _ ->
                    Maybe.andThen (\ms -> next (SigSet partial ms) (String.dropLeft (j + 1) body))
                        (parseSigMembers (String.left j body))

                [] ->
                    Nothing
    in
    if String.startsWith "?" rest then
        next SigUnknown (String.dropLeft 1 rest)

    else if String.startsWith "~[" rest then
        set True (String.dropLeft 2 rest)

    else if String.startsWith "[" rest then
        set False (String.dropLeft 1 rest)

    else
        Nothing


parseSigMembers : String -> Maybe (List SigMember)
parseSigMembers body =
    if body == "" then
        Just []

    else
        String.split "," body
            |> List.map
                (\item ->
                    if String.startsWith "f" item then
                        Maybe.map SigFamily (String.toInt (String.dropLeft 1 item))

                    else
                        Maybe.map SigMember (String.toInt item)
                )
            |> List.foldr (Maybe.map2 (::)) (Just [])


{-| Writes a parsed capture signature back in `renderCaptureSig`'s form, so
that `parseCaptureSig s |> Maybe.map printCaptureSig` is `Just s` for every
signature `renderCaptureSig` writes.
-}
printCaptureSig : List CaptureSigEntry -> String
printCaptureSig entries =
    String.join ";"
        (List.map
            (\( name, toks ) ->
                name
                    ++ "="
                    ++ String.join ","
                        (List.map
                            (\tok ->
                                case tok of
                                    SigUnknown ->
                                        "?"

                                    SigSet partial ms ->
                                        (if partial then
                                            "~["

                                         else
                                            "["
                                        )
                                            ++ String.join ","
                                                (List.map
                                                    (\m ->
                                                        case m of
                                                            SigFamily f ->
                                                                "f" ++ String.fromInt f

                                                            SigMember id ->
                                                                String.fromInt id
                                                    )
                                                    ms
                                                )
                                            ++ "]"
                            )
                            toks
                        )
            )
            entries
        )


{-| Returns `xs` sorted, with each string once.
-}
sortedUnique : List String -> List String
sortedUnique xs =
    List.foldr
        (\x acc ->
            case acc of
                y :: _ ->
                    if x == y then
                        acc

                    else
                        x :: acc

                [] ->
                    [ x ]
        )
        []
        (List.sort xs)


{-| Returns the family key of a lambda mint, and whether it fell back to the
`SpecId`.

Given the table of recorded widened keys, the family key for lambda `raw` in
spec `specId` is `l|<raw>|<widened key>` (`QualType`) when that spec has a
recorded key, and `l|<raw>|<specId>` (`QualSpecId`) with `True` when it has
none. A non-zero `instTag` is appended as `|#<instTag>`.

-}
layoutQualKey : Array (Maybe (Hashed Mono.MonoType)) -> Int -> Int -> Int -> ( FamilyKey, Bool )
layoutQualKey specWidenedKeys raw instTag specId =
    case Array.get specId specWidenedKeys |> Maybe.andThen identity of
        Just wkey ->
            ( FamilyKey raw (QualType wkey) instTag, False )

        Nothing ->
            ( FamilyKey raw (QualSpecId specId) instTag, True )


{-| Mints `key` as `mintLayoutQualified` does and, when the key is a root
lambda's (`foldedTo` is the global), records the id as a `SourceGlobal` of that
global unless it already has a source. The id is not marked provisional.
Under `lss.report`, each root-lambda mint is counted as `rootFold|folded`.
-}
mintLayoutQualifiedFold : Maybe TOpt.Global -> MemberKey -> Int -> Int -> Int -> Bool -> Bool -> S -> ( Int, S )
mintLayoutQualifiedFold foldedTo key raw instTag specId isFallback isTieBypass s0 =
    case mintLayoutQualified key raw instTag specId isFallback isTieBypass s0 of
        ( mid, s1 ) ->
            case foldedTo of
                Just g ->
                    if Kv.member mid s1.lssMemberTable.sources then
                        ( mid, bumpArgFlowCensus "rootFold|folded" s1 )

                    else
                        ( mid
                        , bumpArgFlowCensus "rootFold|folded"
                            { s1 | lssMemberTable = insertMemberGlobal mid g s1.lssMemberTable }
                        )

                Nothing ->
                    ( mid, s1 )


{-| Interns `key` and returns its id, recording in `lambdaQualified` the
lambda key and spec of the first mint of that id, and counting the mint in the
`layoutQual` census. `shared` is counted when the id's first mint was in a
different spec.
-}
mintLayoutQualified : MemberKey -> Int -> Int -> Int -> Bool -> Bool -> S -> ( Int, S )
mintLayoutQualified key raw instTag specId isFallback isTieBypass s0 =
    case memberIdFor key s0 of
        ( mid, s1 ) ->
            let
                sharedInc =
                    case Kv.get mid s1.lssMemberTable.lambdaQualified of
                        Just ( _, firstSpec ) ->
                            if firstSpec /= specId then
                                1

                            else
                                0

                        Nothing ->
                            0

                stats =
                    s1.lssStats

                lq =
                    stats.layoutQual

                s2 =
                    { s1
                        | lssStats =
                            { stats
                                | layoutQual =
                                    { lq
                                        | mints = lq.mints + 1
                                        , shared = lq.shared + sharedInc
                                    , fallback =
                                        lq.fallback
                                            + (if isFallback then
                                                1

                                               else
                                                0
                                              )
                                    , tieBypass =
                                        lq.tieBypass
                                            + (if isTieBypass then
                                                1

                                               else
                                                0
                                              )
                                    , instApplied =
                                        lq.instApplied
                                            + (if instTag /= 0 then
                                                1

                                               else
                                                0
                                              )
                                    }
                            }
                    }

                table =
                    s2.lssMemberTable
            in
            if Kv.member mid table.lambdaQualified then
                ( mid, s2 )

            else
                ( mid, { s2 | lssMemberTable = { table | lambdaQualified = Kv.insert mid ( qualifiedRawKey raw instTag, specId ) table.lambdaQualified } } )


{-| Records `wkey` as the annotation-widened creation key of spec `specId`, as
`specWidenedKeyOf` builds it from the widened creation type. It is called once
per spec, when the spec is created (a seed, or a new spec in
`enqueueSpecKeyed`).
-}
recordSpecWidenedKey : Int -> Hashed Mono.MonoType -> S -> S
recordSpecWidenedKey specId wkey s =
    let
        table =
            s.lssMemberTable
    in
    { s | lssMemberTable = { table | specWidenedKeys = arraySetGrowing specId (Just wkey) table.specWidenedKeys } }


{-| Adds a member id to the set of μ-tied ids, `LssMemberTable.muTied`.
-}
recordMuTied : Int -> S -> S
recordMuTied tiedId s0 =
    let
        s =
            recordWrite (WroteMuTied tiedId) s0

        table =
            s.lssMemberTable
    in
    if CoreDict.member tiedId table.muTied then
        s

    else
        { s | lssMemberTable = { table | muTied = CoreDict.insert tiedId () table.muTied } }


{-| Counts one kernel boundary that forced a lambda set to ⊤ in
`widenedByKernel`. A policy counter: it counts whether or not the report is on.
-}
bumpWidenedByKernel : S -> S
bumpWidenedByKernel s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | widenedByKernel = stats.widenedByKernel + 1 } }


{-| Counts one signature arrow whose member list exceeded `maxSetSize` and
became ⊤. A policy counter: it counts whether or not the report is on.
-}
bumpWidenedBySigSize : S -> S
bumpWidenedBySigSize s =
    let
        stats =
            s.lssStats

        sig =
            stats.sigStats
    in
    { s | lssStats = { stats | sigStats = { sig | widenedBySigSize = sig.widenedBySigSize + 1 } } }


{-| Counts, under `lss.report`, one lambda set forced to ⊤ while joining sets
along a signature's flow.
-}
bumpWidenedByCf : S -> S
bumpWidenedByCf s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats
        in
        { s | lssStats = { stats | sigStats = { sig | widenedByCf = sig.widenedByCf + 1 } } }

    else
        s


{-| Counts, under `lss.report`, one kernel boundary handled by a positional
row of kernel set facts.
-}
bumpKernelFactHit : S -> S
bumpKernelFactHit s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats
        in
        { s | lssStats = { stats | sigStats = { sig | kernelFactHits = sig.kernelFactHits + 1 } } }

    else
        s


{-| Counts, under `lss.report`, one directed inclusion edge installed between
two set slots.
-}
bumpEdgeInstalled : S -> S
bumpEdgeInstalled s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats
        in
        { s | lssStats = { stats | sigStats = { sig | edgesInstalled = sig.edgesInstalled + 1 } } }

    else
        s


{-| Counts, under `lss.report`, one container subtree that a directed walk
joined both ways instead, where the subtree can carry a lambda set.
-}
bumpFlowDegraded : S -> S
bumpFlowDegraded s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats
        in
        { s | lssStats = { stats | sigStats = { sig | flowDegraded = sig.flowDegraded + 1 } } }

    else
        s


{-| Counts, under `lss.report`, one kernel boundary passed through without
forcing ⊤ because the kernel is licensed as type-faithful.
-}
bumpKernelLicensed : S -> S
bumpKernelLicensed s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats
        in
        { s | lssStats = { stats | sigStats = { sig | kernelLicensed = sig.kernelLicensed + 1 } } }

    else
        s


{-| Counts one signature-side set that drew on a source never written and so
was resolved to ⊤ rather than to its known members. A policy counter: it counts
whether or not the report is on.
-}
bumpTopMixedFlexSig : S -> S
bumpTopMixedFlexSig s =
    let
        stats =
            s.lssStats

        sig =
            stats.sigStats
    in
    { s | lssStats = { stats | sigStats = { sig | topMixedFlexSig = sig.topMixedFlexSig + 1 } } }


{-| Records constructor spec `specId` in `LssStats.flexCtorSpecs`: a
construction whose translated argument carried an unresolved arrow demanded it.
Unlike the census counters this is recorded whether or not the report is on,
because the settle pass `settleVarCtorRows` reads it.
-}
markFlexCtorSpec : Int -> S -> S
markFlexCtorSpec specId s0 =
    let
        s =
            recordWrite (WroteFlexCtor specId) s0

        stats =
            s.lssStats
    in
    { s | lssStats = { stats | flexCtorSpecs = CoreDict.insert specId () stats.flexCtorSpecs } }


{-| Adds one, under `lss.report`, to the census row `key` of
`argFlowCensus`.
-}
bumpArgFlowCensus : String -> S -> S
bumpArgFlowCensus key s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats

            n =
                Maybe.withDefault 0 (CoreDict.get key sig.argFlowCensus)
        in
        { s | lssStats = { stats | sigStats = { sig | argFlowCensus = CoreDict.insert key (n + 1) sig.argFlowCensus } } }

    else
        s


{-| Adds `delta`, under `lss.report`, to the census row `key` of
`argFlowCensus`.
-}
bumpArgFlowCensusBy : String -> Int -> S -> S
bumpArgFlowCensusBy key delta s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats

            n =
                Maybe.withDefault 0 (CoreDict.get key sig.argFlowCensus)
        in
        { s | lssStats = { stats | sigStats = { sig | argFlowCensus = CoreDict.insert key (n + delta) sig.argFlowCensus } } }

    else
        s


{-| Counts, under `lss.report`, one application of the arrow with `ArrowId`
`aid` to an argument, in `appliedArrows`.
-}
bumpAppliedArrow : Int -> S -> S
bumpAppliedArrow aid s =
    if s.env.lss.report then
        let
            stats =
                s.lssStats

            sig =
                stats.sigStats

            n =
                Maybe.withDefault 0 (CoreDict.get aid sig.appliedArrows)
        in
        { s | lssStats = { stats | sigStats = { sig | appliedArrows = CoreDict.insert aid (n + 1) sig.appliedArrows } } }

    else
        s


{-| Tells whether the global's signature, if it has already been inferred, is
trivial; `Nothing` when it has not been inferred.

It only reads the memo, so a census can call it without causing inference.
Inferring a signature mints member ids from the shared supply, so a census
that did so would change the ids, and the output, of a run with the report on.

-}
memoizedSignatureTrivial : TOpt.Global -> S -> Maybe Bool
memoizedSignatureTrivial g s =
    case globalIdOf g s of
        Just id ->
            Maybe.map .trivial (lssSignatureOf id s)

        Nothing ->
            Nothing


{-| Returns the census class of a member id: `"gc"` for a `SourceGlobal`
member, `"k"` for a kernel, and `"l"` for anything else, which includes lambda
instances and partial applications.

Only census counters read it. Whether a member may become a direct call is
decided elsewhere, from `standaloneMemberGlobal`.

-}
memberClassOf : Int -> LssMemberTable -> String
memberClassOf mid table =
    case Kv.get mid table.sources of
        Just (SourceGlobal _) ->
            "gc"

        Just (SourceKernel _) ->
            "k"

        Just (SourcePap _ _) ->
            -- A partial application is not its global: classed with lambdas.
            "l"

        _ ->
            "l"


{-| Returns the census class of a member list: `"gc"` if any member is `"gc"`
(see `memberClassOf`), else `"k"` if any is a kernel, else `"none"` for an
empty list and `"l"` otherwise.
-}
membersClass : List Int -> LssMemberTable -> String
membersClass members table =
    if List.any (\m -> memberClassOf m table == "gc") members then
        "gc"

    else if List.any (\m -> memberClassOf m table == "k") members then
        "k"

    else if List.isEmpty members then
        "none"

    else
        "l"


{-| Records a failure that reaches the user as an error, a spec watchdog trip,
in `ItemAux.pendingFailure`, unless one is already recorded, which is kept.

The failure does not stop the current item: the spec that tripped the
watchdog is still scheduled, and the driver reads the failure after the item
finishes.

-}
notePendingFailure : Failure -> S -> S
notePendingFailure f s =
    let
        aux =
            s.itemAux
    in
    case aux.pendingFailure of
        Just _ ->
            s

        Nothing ->
            { s | itemAux = { aux | pendingFailure = Just f } }


{-| Counts the newly scheduled spec `specId` of `global` at `monoType`, records
which spec's node led to it (`specParent`), then checks it against the spec
watchdogs (`checkSpecWatchdogs`) and against polymorphic recursion
(`polymorphicRecursionFailure`), returning the first failure found.
-}
checkScheduledSpec : Mono.Global -> Mono.MonoType -> Mono.SpecId -> S -> ( Maybe Failure, S )
checkScheduledSpec global monoType specId s =
    let
        count =
            Maybe.withDefault 0 (Kv.get global s.scheduledByGlobal) + 1

        counted =
            { s | scheduledByGlobal = Kv.insert global count s.scheduledByGlobal }

        s1 =
            case s.itemAux.currentSpecId of
                Just parent ->
                    { counted | specParent = arraySetGrowing specId (Just parent) s.specParent }

                Nothing ->
                    counted
    in
    case checkSpecWatchdogs global monoType count s1 of
        Just failure ->
            ( Just failure, s1 )

        Nothing ->
            ( polymorphicRecursionFailure global monoType count s1, s1 )


{-| Returns a `LimitExceeded` failure when the spec of `global` at `monoType`
being scheduled shows polymorphic recursion whose types grow without end (F13).

The specs that led to this one are followed back through `specParent`, from
the spec just translated, collecting those of `global` itself. The failure
is reported when two of them, `T0` and `T1`, nest strictly with the new
type: `T0` is strictly embedded in `T1` and `T1` in `monoType`
(`strictlyContains`, lambda sets ignored), so that the type grew twice along
calls that lead back to `global`. A chain from a spec of `global` back to
`global` is a cycle of calls, and the calls' type arguments are fixed
expressions over the callers' type variables, so a cycle that made the type
strictly larger makes it larger again on every further turn: the program
needs infinitely many specs, which no limit could allow. Finite polymorphism
never nests like this. A global used at several unrelated types gets specs
whose creating chains do not pass through one another, and recursion at one
type requests a spec that already exists, which is never checked. Two nested
growths are required, rather than one, as a margin.

Without this check such a program reaches the breadth watchdog only after a
time that grows about cubically with the number of specs, which at the
default limits is no answer at all.

-}
polymorphicRecursionFailure : Mono.Global -> Mono.MonoType -> Int -> S -> Maybe Failure
polymorphicRecursionFailure global monoType count s =
    case s.itemAux.currentSpecId of
        Nothing ->
            Nothing

        Just current ->
            let
                newType =
                    Mono.widenSets monoType

                chain =
                    sameGlobalAncestors global s.registry s.specParent current 100000 []

                grows small big =
                    strictlyContains small big
            in
            case List.filter (\t1 -> grows t1 newType) chain of
                [] ->
                    Nothing

                t1s ->
                    if List.any (\t1 -> List.any (\t0 -> grows t0 t1) chain) t1s then
                        Just (LimitExceeded (polymorphicRecursionMessage global count))

                    else
                        Nothing


{-| Returns the lambda-set-widened types of the specs of `global` among `specId`
and its creators (`specParent`), nearest first, with at most `fuel` steps.
-}
sameGlobalAncestors : Mono.Global -> Mono.SpecializationRegistry -> Array (Maybe Mono.SpecId) -> Mono.SpecId -> Int -> List Mono.MonoType -> List Mono.MonoType
sameGlobalAncestors global reg parents specId fuel acc =
    if fuel <= 0 then
        List.reverse acc

    else
        let
            acc1 =
                case Registry.lookupSpecKey specId reg of
                    Just ( g, t ) ->
                        if g == global then
                            Mono.widenSets t :: acc

                        else
                            acc

                    Nothing ->
                        acc
        in
        case Array.get specId parents |> Maybe.andThen identity of
            Just parent ->
                sameGlobalAncestors global reg parents parent (fuel - 1) acc1

            Nothing ->
                List.reverse acc1


{-| Tells whether `small` is embedded in `big` and differs from it: `big` is
`small` with some of its parts replaced by larger types that contain them
(homeomorphic embedding). `List Int` is embedded in `List (List Int)`, and
`Int -> a -> Int` at `a = Int` in the same function type at `a = List Int`.
Types are compared with `sameShape`, so lambda sets and the ids of residual
type variables do not matter.
-}
strictlyContains : Mono.MonoType -> Mono.MonoType -> Bool
strictlyContains small big =
    not (sameShape small big) && embeds small big


{-| Tells whether `small` is homeomorphically embedded in `big`: equal to it,
embedded in one of its parts (diving), or of the same constructor with each
part embedded in the corresponding part (coupling).
-}
embeds : Mono.MonoType -> Mono.MonoType -> Bool
embeds small big =
    sameShape small big
        || couples small big
        || List.any (embeds small) (monoTypeChildren big)


{-| Tells whether two types are the same apart from lambda sets and the ids of
their type variables: each spec's residual variables are fresh, so a variable
matches any variable with the same constraint.
-}
sameShape : Mono.MonoType -> Mono.MonoType -> Bool
sameShape a b =
    let
        pairwise xs ys =
            List.length xs == List.length ys && List.all identity (List.map2 (\x y -> sameShape (Hash.value x) (Hash.value y)) xs ys)
    in
    case ( a, b ) of
        ( Mono.MVar _ c1, Mono.MVar _ c2 ) ->
            c1 == c2

        ( Mono.MList x, Mono.MList y ) ->
            sameShape (Hash.value x) (Hash.value y)

        ( Mono.MTuple xs, Mono.MTuple ys ) ->
            pairwise (Mono.tupleToList xs) (Mono.tupleToList ys)

        ( Mono.MRecord fa, Mono.MRecord fb ) ->
            CoreDict.keys fa == CoreDict.keys fb && pairwise (CoreDict.values fa) (CoreDict.values fb)

        ( Mono.MCustom h1 n1 xs, Mono.MCustom h2 n2 ys ) ->
            h1 == h2 && n1 == n2 && pairwise xs ys

        ( Mono.MFunction _ xs r1, Mono.MFunction _ ys r2 ) ->
            pairwise (xs ++ [ r1 ]) (ys ++ [ r2 ])

        _ ->
            a == b


{-| Tells whether two types have the same head constructor, with the same name
and number of parts, and each part of `small` is embedded in the matching part
of `big`.
-}
couples : Mono.MonoType -> Mono.MonoType -> Bool
couples small big =
    let
        pairwise xs ys =
            List.length xs == List.length ys && List.all identity (List.map2 (\x y -> embeds (Hash.value x) (Hash.value y)) xs ys)
    in
    case ( small, big ) of
        ( Mono.MList a, Mono.MList b ) ->
            embeds (Hash.value a) (Hash.value b)

        ( Mono.MTuple xs, Mono.MTuple ys ) ->
            pairwise (Mono.tupleToList xs) (Mono.tupleToList ys)

        ( Mono.MRecord fa, Mono.MRecord fb ) ->
            CoreDict.keys fa == CoreDict.keys fb && pairwise (CoreDict.values fa) (CoreDict.values fb)

        ( Mono.MCustom h1 n1 xs, Mono.MCustom h2 n2 ys ) ->
            h1 == h2 && n1 == n2 && pairwise xs ys

        ( Mono.MFunction _ xs r1, Mono.MFunction _ ys r2 ) ->
            pairwise (xs ++ [ r1 ]) (ys ++ [ r2 ])

        _ ->
            False


{-| Returns the immediate component types of a type.
-}
monoTypeChildren : Mono.MonoType -> List Mono.MonoType
monoTypeChildren t =
    case t of
        Mono.MList e ->
            [ Hash.value e ]

        Mono.MTuple es ->
            List.map Hash.value (Mono.tupleToList es)

        Mono.MRecord fields ->
            List.map Hash.value (CoreDict.values fields)

        Mono.MCustom _ _ args ->
            List.map Hash.value args

        Mono.MFunction _ args r ->
            List.map Hash.value (args ++ [ r ])

        _ ->
            []


{-| Builds the error message for polymorphic recursion found by
`polymorphicRecursionFailure`.
-}
polymorphicRecursionMessage : Mono.Global -> Int -> String
polymorphicRecursionMessage global count =
    "polymorphic recursion cannot be monomorphized: "
        ++ Registry.prettyGlobal global
        ++ "\n  it calls itself, directly or through other definitions, at ever larger types"
        ++ " (each turn of the recursion needs a new specialization; "
        ++ String.fromInt count
        ++ " created so far)."
        ++ "\n  Eco specializes every function for each type it is used at, so a program like this"
        ++ " has no finite set of specializations. Make the recursion use the same type at each call,"
        ++ " for example by wrapping the growing value in a custom type."


{-| Checks a newly created spec of `global` at `monoType` against the spec
watchdogs in `env.limits`, returning a `LimitExceeded` failure when one trips.

The breadth watchdog trips when more than `specBreadth` specs of the global have
been scheduled (`count`, the new one included); the size watchdog trips when `monoType` has
more than `specTypeNodes` nodes. A limit of 0 or less disables its check. The
watchdogs exist because polymorphic recursion through annotated mutually
recursive definitions is legal Elm and can demand ever larger types without
end. The message names the global being specialized when there is one.

-}
checkSpecWatchdogs : Mono.Global -> Mono.MonoType -> Int -> S -> Maybe Failure
checkSpecWatchdogs global monoType count s =
    let
        limits =
            s.env.limits

        -- A thunk, so the string is built only when a watchdog trips.
        context : () -> String
        context =
            \() ->
                case s.currentGlobal of
                    Just g ->
                        "\n  (reached while specializing " ++ Registry.prettyGlobal g ++ ")"

                    Nothing ->
                        ""
    in
    if limits.specBreadth > 0 && count > limits.specBreadth then
        Just (LimitExceeded (Registry.breadthLimitMessage global count limits.specBreadth ++ context ()))

    else if limits.specTypeNodes > 0 && not (Mono.typeNodesWithin limits.specTypeNodes monoType) then
        Just (LimitExceeded (Registry.typeNodesLimitMessage global limits.specTypeNodes ++ context ()))

    else
        Nothing


{-| The run's fixed inputs and settings, kept in `S.env` and never changed
after the initial state is built.

`currentModule` is the entry module, the home given to every anonymous lambda.
`globalIds` numbers the program's globals for the run (see
`Compiler.Monomorphize.Solver.GlobalIds`): the globals that have a node first,
in sorted order, so that a global's id is its index in `nodesById`, then the
globals that have only an annotation, also in sorted order. `annotationsById`
holds each global's annotation at its id, `Nothing` for a global with none.
Globals met later in the run are numbered in `S.globalIds`, which extends this
one and gives every global here the same id; `nodeOf` and `annotationOf` read
these tables, and a global numbered only later has neither.
`superStatic` holds the type checker's constraints on type variables
(`number`, `comparable` and so on). It is the only table of them: a `number`
that a work item's store learns is a fact of that spec and dies with the store
(MONO\_028). The `lambdaTotal`, `arrowTotal` and `stamp*`
counts are read only by the LSS report: they describe the source lambdas and
arrows that `AssignMVarIds` gave ids to. `limits` holds the spec watchdog limits.
`lambdaFreeLocals` holds, at the index of each source lambda's id
(`srcLambdaKey`), the sorted local names its body uses without binding them
(`Compiler.IR.Typed.FreeLocals.lambdaTable`), `Nothing` for an id with no
entry; it is empty with LSS off, and `captureSigFor` reads it. `lambdaHolders`
is `FreeLocals.lambdaHolders` of the program, which member tokens
(`MemberNames`) name a source lambda by. A translation reads it only to order
members of its own filing key by their tokens, which that key holds
(`Monomorphize.demandQualifiedFor`). `test` holds the checks and probes of
`Config.TestConfig`. `guard` is `Nothing` except in a check (`ReadGuard`).

-}
type alias Env =
    { globalIds : GlobalIds
    , nodesById : Array (TOpt.Node TypeIds.MVarId)
    , annotationsById : Array (Maybe (Can.Annotation TypeIds.MVarId))
    , globalTypeEnv : TypeEnv.GlobalTypeEnv
    , currentModule : ModuleName.Canonical
    , superStatic : Dict Int Vars.SuperType
    , lss : Config.LssConfig
    , lambdaTotal : Int
    , arrowTotal : Int
    , stampTypesAll : Int
    , stampTypesNone : Int
    , stampTypesPartial : Int
    , stampArrowsInNone : Int
    , stampArrowsUnstampedInPartial : Int
    , limits : Config.SpecLimits
    , lambdaFreeLocals : Array (Maybe (List String))
    , kernelAliasArities : Dict ( String, String, String ) (List ( String, Int )) -- kernel -> (alias, its declared arity) per kernel alias (MONO_037)
    , shuffleSeed : Int -- test.shuffle with test.shuffleSolver: not 0 takes work items in another order (Monomorphize.pickWork)
    , test : Config.TestConfig
    , lambdaHolders : CoreDict.Dict Int String -- source lambda id -> its content-derived name
    , guard : Maybe ReadGuard
    }


{-| The whole state of a monomorphization run, threaded through every `Step`.

The fields above `store` are run-global and survive `resetItem`, except
`kernelArgCounter`, which `resetItem` zeroes; `store` and
the fields after it belong to the current work item and are replaced by
`resetItem` (see the module docstring). `dirtySpecs` holds the
scheduled specs whose stored type a later demand widened, which must be
translated again (only with a spec budget, see `enqueueSpecKeyed`); `dirtyList` holds the same specs as a list, because a
`BitSet` cannot be enumerated. `specCountByGlobal` is kept only with LSS on.
`globalIds` numbers every global the run has met, extending `env.globalIds`
(see `mintGlobalId`); `specCountByGlobal`, `lssSignatures`, `lssInProgress`
and `MonoMemo.schemeMono` are indexed by those ids, and are
only ever read and written by id, never listed in id order.
`intern` is the hash-cons table for `MonoType`s, so that equal types built
anywhere in the run share one value. `currentGlobal` is the global whose spec
is being translated.

-}
type alias S =
    { -- Run-global
      worklist : List WorkItem
    , nodes : Array (Maybe Mono.MonoNode)
    , scheduled : BitSet
    , dirtySpecs : BitSet
    , dirtyList : List Mono.SpecId
    , globalIds : GlobalIds
    , specCountByGlobal : Array (Maybe SpecTally) -- by global id
    , scheduledByGlobal : Kv Mono.Global Int -- how many specs of each global were scheduled, for the breadth watchdog
    , specParent : Array (Maybe Mono.SpecId) -- the spec whose node each spec was scheduled for (by SpecId), for `polymorphicRecursionFailure`
    , registry : Mono.SpecializationRegistry
    , ports : List Mono.PortRegistration
    , lambdaCounter : Int
    , kernelArgCounter : Int -- names the locals an over-applied kernel call's arguments are bound to (MONO_037); per item: `resetItem` zeroes it
    , nextMVarId : TypeIds.MVarId
    , lssSignatures : Array (Maybe LssSignature) -- by global id
    , lssInProgress : BitSet -- ids of the globals whose signature is being inferred
    , lssMemberTable : LssMemberTable
    , nextMemberId : Int
    , lssStats : LssStats
    , monoMemo : MonoMemo
    , intern : Intern
    , env : Env
    , currentGlobal : Maybe Mono.Global
    , monoKeys : MonoKeys -- names.monoKeys (NAME_002); `disabledMonoKeys` when off
    , staleLog : StaleLog -- test.staleCheck (Compiler.Monomorphize.Solver.StaleCheck)

    -- Per work item
    , store : IO.State
    , memo : Dict Int Vars.Variable -- MVarId (as an Int) -> Point
    , revMemo : Array (Maybe TypeIds.MVarId) -- indexed by Point; Nothing for a Point no MVarId minted
    , varEnv : CoreDict.Dict String Mono.MonoType -- local variable name -> its mono type
    , numberMulti : List NumberMultiEntry -- innermost first
    , localMulti : List NumberMultiEntry -- innermost first
    , derivedDestructors : CoreDict.Dict String (Can.Type TypeIds.MVarId) -- name bound by a destructor -> the destructor's type
    , localCanTypes : CoreDict.Dict String (Can.Type TypeIds.MVarId) -- let-bound name -> the type of its right-hand side
    , itemAux : ItemAux
    }


{-| One recorded inclusion constraint on a lambda-set slot, kept only for the
census that `QShadowStats` describes; translation never reads it.

`QMembers` says the slot includes the listed member ids. `QTop` says the slot
is ⊤. `QEdge` says the first slot includes the second, and carries the
pre-state of both. Each constraint carries the pre-state of its slot as it was
just before the write, because a slot can start out with members from an
annotation, and the comparison must start from that seed. An edge also carries
its source's pre-state, because a seeded slot that only ever appears as a
source receives no constraint of its own.

-}
type QEntry
    = QMembers Vars.Variable (List Int) QPre
    | QTop Vars.Variable QPre
    | QEdge Vars.Variable Vars.Variable QPre QPre


{-| The content of a lambda-set slot just before a `QEntry` was recorded
against it: unconstrained, ⊤, or holding the listed members.
-}
type QPre
    = PreFlex
    | PreTop
    | PreMembers (List Int)


{-| The rest of a work item's state, reset by `resetItem`.

The store-scoped fields are the ones `clearedAux` empties, which hold Points or
Point indices of the item's store: `ecoResidualReads`, `ecoResidualKeyReads`,
`arrowMemo`, `groundLoads`, `arrowOfSlot`, `zonkLog`, `qLog` and `qSigRoot`.
`withScratchStore` clears them for the scratch store and restores them
afterwards (`clearedAux`, `restoredAux`). A Point leaking across that swap names
an unrelated Point of the other store, and can end up in a signature, which is
run-global. `lssRootAnn` also holds a Point, but is not in that list: it is
carried across the swap unchanged.

`lssRootAnn` is the annotation of a definition whose body is a lambda, with the
Point it was loaded as, consumed by the translation of that root lambda.
`ecoResidualReads` and `ecoResidualKeyReads` record what each read-back that
produced an erased residual type read; when one of those has since been bound,
the read-back was stale and the item is translated again against the same
store. `loopParams` holds the parameter types of the innermost enclosing
tail-recursive function. `currentSpecId` is the spec being translated.
`demandQualified` maps a lambda key (`qualifiedRawKey`, or `rootTieKey`) to the
member id the spec's stored demand carries for it, for the μ-tie
(`Monomorphize.demandQualifiedFor`). `currentLocalInstance`
is the instance tag of the code being translated, 0 outside any instance.
`retranslating` names the let-bound function whose instance is being
re-translated, with its lambda id and arity. `arrowMemo` maps an arrow's id to
its lambda-set slot. `arrowOfSlot`, `zonkLog`, `qLog` and `qSigRoot` are census
logs, filled only when their census is on. `pendingFailure` is a spec watchdog
failure waiting for the driver.

-}
type alias ItemAux =
    { lssRootAnn : Maybe ( Can.Type TypeIds.MVarId, Vars.Variable )
    , ecoResidualReads : List Vars.Variable
    , ecoResidualKeyReads : List Int
    , loopParams : Maybe (List (Can.Type TypeIds.MVarId))
    , currentSpecId : Maybe Int
    , demandQualified : CoreDict.Dict Int Int
    , currentLocalInstance : Int
    , retranslating : Maybe ( String, TypeIds.SrcLambdaId, Int )
    , arrowMemo : CoreDict.Dict Int Vars.Variable
    , groundLoads : Kv AliasKey Vars.FlatType
    , arrowOfSlot : CoreDict.Dict Int Int -- set slot's pointKey -> the ArrowId that minted it
    , zonkLog : List Vars.Variable -- every type read back in this item, newest first
    , qLog : List QEntry -- newest first
    , qSigRoot : Maybe Vars.Variable -- the definition's root type, unified with the demand
    , pendingFailure : Maybe Failure
    }


{-| An `ItemAux` with every field empty or unset, and instance tag 0.
-}
emptyItemAux : ItemAux
emptyItemAux =
    { lssRootAnn = Nothing, ecoResidualReads = [], ecoResidualKeyReads = [], loopParams = Nothing, currentSpecId = Nothing, demandQualified = CoreDict.empty, currentLocalInstance = 0, retranslating = Nothing, arrowMemo = CoreDict.empty, groundLoads = Kv.empty, arrowOfSlot = CoreDict.empty, zonkLog = [], qLog = [], qSigRoot = Nothing, pendingFailure = Nothing }


{-| Returns `aux` with every store-scoped field emptied (see `ItemAux`), for
use on entering a scratch store. The other fields are kept.

The emptied fields are the store-scoped ones listed in `ItemAux`. `lssRootAnn`
also holds a Point but is kept. A field emptied here must also be restored in
`restoredAux`.

-}
clearedAux : ItemAux -> ItemAux
clearedAux aux =
    { aux | ecoResidualReads = [], ecoResidualKeyReads = [], arrowMemo = CoreDict.empty, groundLoads = Kv.empty, arrowOfSlot = CoreDict.empty, zonkLog = [], qLog = [], qSigRoot = Nothing }


{-| Returns the `ItemAux` to continue with on leaving a scratch store: `inner`,
with every store-scoped field, and also `currentLocalInstance` and
`retranslating`, taken from `outer`. The other fields, including
`pendingFailure`, `currentSpecId` and `demandQualified`, keep their values from
`inner`.
-}
restoredAux : ItemAux -> ItemAux -> ItemAux
restoredAux outer inner =
    { inner | ecoResidualReads = outer.ecoResidualReads, ecoResidualKeyReads = outer.ecoResidualKeyReads, arrowMemo = outer.arrowMemo, groundLoads = outer.groundLoads, arrowOfSlot = outer.arrowOfSlot, zonkLog = outer.zonkLog, qLog = outer.qLog, qSigRoot = outer.qSigRoot, currentLocalInstance = outer.currentLocalInstance, retranslating = outer.retranslating }


{-| Empties the recorded residual reads, before an item is translated again
against the same store. The other store-scoped fields are kept, because their
Points are still valid in that store.
-}
clearResidualReads : S -> S
clearResidualReads s =
    let
        aux =
            s.itemAux
    in
    { s | itemAux = { aux | ecoResidualReads = [], ecoResidualKeyReads = [] } }


{-| A let-bound definition being translated once per type it is used at, with
the instances found so far.

The same record serves both stacks of `S`. On `numberMulti` it is a let-bound
value whose type involves `number`; on `localMulti` it is a let-bound function.
The body of the `let` is translated first, and each use records the type it
needs (`recordNumberInstance`, `recordLocalInstance`). `instances` is keyed by
that `MonoType`, lambda sets included, and is iterated in insertion order. The
first instance keeps the definition's name.

`rhsLam` is the lambda id and parameter count of the right-hand side when it is
a lambda; `rhsPap` is the global and supplied argument count when it is a
partial application. Both are `Nothing` on the `numberMulti` stack.
`pendingEnrich` is always empty on that stack.

-}
type alias NumberMultiEntry =
    { defName : String
    , instances : Mono.SpecMap NumberInstance
    , rhsLam : Maybe ( TypeIds.SrcLambdaId, Int )
    , rhsPap : Maybe ( TOpt.Global, Int )
    , pendingEnrich : CoreDict.Dict String ( String, Mono.MonoType ) -- instance name -> (its definition's name, the instance's type)
    }


{-| One instance of a `NumberMultiEntry`: the name it is emitted under, the
type it is used at, and its ordinal, which is its insertion index and, from 1
on, the number in its name.
-}
type alias NumberInstance =
    { freshName : String
    , monoType : Mono.MonoType
    , ordinal : Int
    }


{-| A reason monomorphization cannot go on.

`UnifyMismatch` is a unification that had to succeed and failed.
`EngineBug` is a broken internal invariant. Inside a `Step` the last two abort
the process through `crashFailure`; the driver in
`Compiler.Monomorphize.Solver.Monomorphize` also returns some `EngineBug`s as an
`Err`.

`LimitExceeded` is a spec watchdog trip (see `checkSpecWatchdogs`). It is not
a compiler bug, so it does not go through `crashFailure`: it is recorded in
`ItemAux.pendingFailure`, and the driver returns it as an `Err` once the
current item finishes.

-}
type Failure
    = UnifyMismatch String
    | EngineBug String
    | LimitExceeded String



-- ====== GLOBAL IDS ======


{-| A reference to a global together with its id in `S.globalIds`, so that a
path that consults several per-global tables looks the id up once.
-}
type alias GlobalRef =
    { g : TOpt.Global
    , id : Int
    }


{-| Returns the id of a global, or `Nothing` when the run has not numbered it.
A global with a node or an annotation is always numbered.
-}
globalIdOf : TOpt.Global -> S -> Maybe Int
globalIdOf (TOpt.Global home name) s =
    GlobalIds.idOf (Mono.Global home name) s.globalIds


{-| Returns the id of a global, numbering it first when the run has not met it.
-}
mintGlobalId : Mono.Global -> S -> ( Int, S )
mintGlobalId global s =
    case GlobalIds.mint global s.globalIds of
        ( id, ids1 ) ->
            if GlobalIds.size ids1 == GlobalIds.size s.globalIds then
                ( id, s )

            else
                ( id, { s | globalIds = ids1 } )


{-| Returns a reference to a global with its id, numbering it first when the
run has not met it (`mintGlobalId`).
-}
globalRef : TOpt.Global -> S -> ( GlobalRef, S )
globalRef ((TOpt.Global home name) as g) s =
    case mintGlobalId (Mono.Global home name) s of
        ( id, s1 ) ->
            ( { g = g, id = id }, s1 )


{-| Returns a global's node, if it has one, to be read whole: a translation may
ask only for its own definition's. For what it reads of another global's node
see `ifaceNodeOf`.
-}
nodeOf : TOpt.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOf g env =
    case env.guard of
        Nothing ->
            linkedNodeOf g env

        Just guard ->
            allowed guard (CoreDict.member (BodyHash.globalName g) guard.nodes) ("the whole node of " ++ BodyHash.globalName g) (linkedNodeOf g env)


{-| Returns a global's node, for a caller that reads no more of it, links
followed, than `ReadSet.interfaceHash` covers: what kind of node it is, its
declared arity, and the kernel it is an alias of.
-}
ifaceNodeOf : TOpt.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
ifaceNodeOf g env =
    case env.guard of
        Nothing ->
            linkedNodeOf g env

        Just guard ->
            allowed guard (CoreDict.member (BodyHash.globalName g) guard.globals) ("the interface of " ++ BodyHash.globalName g) (linkedNodeOf g env)


{-| Does what `ifaceNodeOf` does for the global with id `id`.
-}
ifaceNodeOfId : Int -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
ifaceNodeOfId id env =
    case env.guard of
        Nothing ->
            Array.get id env.nodesById

        Just guard ->
            allowed guard (knownId guard id env) ("the interface of global " ++ idText id env) (Array.get id env.nodesById)


{-| Returns a global's node with no check: for the target of a link whose own
node was read through `nodeOf` or `ifaceNodeOf`, whose fact covers it.
-}
linkedNodeOf : TOpt.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
linkedNodeOf (TOpt.Global home name) env =
    case GlobalIds.idOf (Mono.Global home name) env.globalIds of
        Just id ->
            Array.get id env.nodesById

        Nothing ->
            Nothing


{-| Tells whether the global with id `id` is one of `guard.globals`. A global
the program does not have is numbered later, in `S.globalIds` only, and has
nothing to read.
-}
knownId : ReadGuard -> Int -> Env -> Bool
knownId guard id env =
    case GlobalIds.globalAt id env.globalIds of
        Just (Mono.Global home name) ->
            CoreDict.member (BodyHash.globalName (TOpt.Global home name)) guard.globals

        _ ->
            True


idText : Int -> Env -> String
idText id env =
    Maybe.withDefault (String.fromInt id) (Maybe.map Mono.toComparableGlobal (GlobalIds.globalAt id env.globalIds))


{-| Returns the node of a global named as a `Mono.Global`, if it has one. An
accessor has none.
-}
nodeOfMono : Mono.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOfMono global env =
    case global of
        Mono.Global home name ->
            nodeOf (TOpt.Global home name) env

        Mono.Accessor _ ->
            Nothing


{-| Returns the node of the global with id `id`, if it has one, to be read
whole; no translation does (signature inference reads nodes, with no guard).
-}
nodeOfId : Int -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOfId id env =
    case env.guard of
        Nothing ->
            Array.get id env.nodesById

        Just guard ->
            allowed guard False ("the whole node of " ++ idText id env) (Array.get id env.nodesById)


{-| Returns the globals that have a node, in sorted order
(`TOpt.toComparableGlobal`): those numbered `0 .. Array.length nodesById - 1`.
-}
nodeGlobals : Env -> List TOpt.Global
nodeGlobals env =
    List.filterMap
        (\g ->
            case g of
                Mono.Global home name ->
                    Just (TOpt.Global home name)

                Mono.Accessor _ ->
                    Nothing
        )
        (Array.toList (Array.slice 0 (Array.length env.nodesById) env.globalIds.globals))


{-| Returns a global's type annotation, if it has one.
-}
annotationOf : TOpt.Global -> Env -> Maybe (Can.Annotation TypeIds.MVarId)
annotationOf (TOpt.Global home name) env =
    case GlobalIds.idOf (Mono.Global home name) env.globalIds of
        Just id ->
            annotationOfId id env

        Nothing ->
            Nothing


{-| Returns the type annotation of the global with id `id`, if it has one.
-}
annotationOfId : Int -> Env -> Maybe (Can.Annotation TypeIds.MVarId)
annotationOfId id env =
    let
        annotation : Maybe (Can.Annotation TypeIds.MVarId)
        annotation =
            Maybe.andThen identity (Array.get id env.annotationsById)
    in
    case env.guard of
        Nothing ->
            annotation

        Just guard ->
            allowed guard (knownId guard id env) ("the annotation of " ++ idText id env) annotation


{-| Returns the memoized lambda-set signature of the global with id `id`, if it
has been inferred.
-}
lssSignatureOf : Int -> S -> Maybe LssSignature
lssSignatureOf id s =
    let
        signature : Maybe LssSignature
        signature =
            Maybe.andThen identity (Array.get id s.lssSignatures)
    in
    case s.env.guard of
        Nothing ->
            signature

        Just guard ->
            allowed guard (knownId guard id s.env) ("the signature of " ++ idText id s.env) signature


{-| Memoizes the lambda-set signature of the global with id `id`.
-}
putLssSignature : Int -> LssSignature -> S -> S
putLssSignature id sig s =
    { s | lssSignatures = arraySetGrowing id (Just sig) s.lssSignatures }



-- ====== STEPS ======


{-| A computation over the engine state, returning a result and the new state.
It has no failure channel (see the module docstring).
-}
type alias Step a =
    S -> ( a, S )


{-| Returns the message for a `Failure`: a `MonoSolver.` prefix naming the
kind, then the text, except that a `LimitExceeded` message is returned as it
is, without a prefix that would present it as a compiler fault.
-}
renderFailure : Failure -> String
renderFailure failure =
    case failure of
        UnifyMismatch msg ->
            "MonoSolver.unify-mismatch: " ++ msg

        EngineBug msg ->
            "MonoSolver.bug: " ++ msg

        LimitExceeded msg ->
            msg


{-| Aborts the process with the `renderFailure` message of `f`. Its result type
is free, so it can stand wherever a value or a `Step` is expected.

It is for `UnifyMismatch` and `EngineBug`. A `LimitExceeded` failure is
recorded with `ItemAux.pendingFailure` instead, so that it reaches the user as
an ordinary error.

-}
crashFailure : Failure -> a
crashFailure f =
    Crash.crash (renderFailure f)


{-| Runs `f` on each element of `items` in order, threading the state, and
returns the results in the same order.
-}
traverse : (a -> Step b) -> List a -> Step (List b)
traverse f items =
    \s -> traverseGo f items s


{-| Runs `f` on each element of the non-empty `items` in order, threading the
state, and returns the results in the same order.
-}
traverseNonempty : (a -> Step b) -> NE.Nonempty a -> Step (NE.Nonempty b)
traverseNonempty f (NE.Nonempty x rest) s =
    case f x s of
        ( b, s1 ) ->
            case traverseGo f rest s1 of
                ( bs, s2 ) ->
                    ( NE.Nonempty b bs, s2 )


{-| Runs `f` on each element in order, threading the state; the body of
`traverse`.
-}
traverseGo : (a -> Step b) -> List a -> S -> ( List b, S )
traverseGo f items s =
    case items of
        [] ->
            ( [], s )

        x :: rest ->
            case f x s of
                ( b, s1 ) ->
                    case traverseGo f rest s1 of
                        ( bs, s2 ) ->
                            ( b :: bs, s2 )


{-| Folds `f` over `items` from the left, starting from `acc` and threading the
state.
-}
foldlS : (a -> b -> Step b) -> b -> List a -> Step b
foldlS f acc items s =
    case items of
        [] ->
            ( acc, s )

        x :: rest ->
            case f x acc s of
                ( acc1, s1 ) ->
                    foldlS f acc1 rest s1


{-| Runs a solver `IO` action against the item's store, keeping the store it
returns.
-}
liftIO : IO.IO a -> S -> ( a, S )
liftIO io s =
    let
        ( store1, a ) =
            io s.store
    in
    ( a, { s | store = store1 } )



-- ====== SOLVER-STORE HELPERS ======


{-| Mints a new Point in the item's store with the given content.

Every Point the engine mints gets the same rank, `Type.outermostRank`. Rank
matters to the type checker only for generalization, which the engine never
does.

-}
freshVar : Vars.Content -> S -> ( Vars.Variable, S )
freshVar content =
    liftIO (UF.fresh (IO.makeDescriptor content Type.outermostRank Type.noMark Nothing))


{-| Returns the member id for `key`, with the table and next free id to
continue with. A key already in the table gives its id with the table and
`nextId` unchanged, so a caller can tell a new key by the returned next id
differing from `nextId`. A new key is given `nextId`.

Every member is interned through this function. It takes the table and supply
rather than `S` so that read-back code holding them outside `S` can use it.

-}
internMemberKey : MemberKey -> LssMemberTable -> Int -> ( Int, LssMemberTable, Int )
internMemberKey key table nextId =
    case Kv.get key table.byKey of
        Just mid ->
            ( mid, table, nextId )

        Nothing ->
            ( nextId, insertMemberKey key nextId table, nextId + 1 )


{-| Returns the member id for `key`, interning it in `S.lssMemberTable` if it
is new. The key forms are listed in the module docstring. This records nothing
about what the member stands for; the `*MemberIdFor` functions below add that.
-}
memberIdFor : MemberKey -> S -> ( Int, S )
memberIdFor key s =
    let
        ( mid, table1, next1 ) =
            internMemberKey key s.lssMemberTable s.nextMemberId
    in
    if next1 == s.nextMemberId then
        ( mid, s )

    else
        ( mid, { s | lssMemberTable = table1, nextMemberId = next1 } )


{-| Returns the member key for a partial application of `global` with
`argCount` arguments supplied, `p|<global>|<argCount>`. Every place that names
such a member builds the key here, so that they all agree.
-}
papMemberKey : TOpt.Global -> Int -> MemberKey
papMemberKey global argCount =
    KeyPap global argCount


{-| Returns the member id for a partial application of `global` with
`argCount` arguments supplied, recording it as a `SourcePap` unless the id
already has a source.

The id is not marked provisional, so grounding never rewrites it: the same
global with one more argument supplied is a different partial application.

-}
papMemberIdFor : TOpt.Global -> Int -> S -> ( Int, S )
papMemberIdFor global argCount s0 =
    case memberIdFor (papMemberKey global argCount) s0 of
        ( mid, s1 ) ->
            if Kv.member mid s1.lssMemberTable.sources then
                ( mid, s1 )

            else
                let
                    t =
                        s1.lssMemberTable
                in
                ( mid, { s1 | lssMemberTable = { t | sources = Kv.insert mid (SourcePap global argCount) t.sources } } )


{-| Returns the member id for `key`, a `KeyGlobal` or `KeyCtor` key for global `g`, and,
unless the id already has a source, records it as a `SourceGlobal` of `g` and
marks it provisional, so that `groundSetMembers` will rewrite it.

The check is on the id's source, not on whether the key is new: a key interned
earlier without a source is still recorded and marked.

-}
standaloneMemberIdFor : MemberKey -> TOpt.Global -> S -> ( Int, S )
standaloneMemberIdFor key g s0 =
    case memberIdFor key s0 of
        ( mid, s1 ) ->
            if Kv.member mid s1.lssMemberTable.sources then
                ( mid, s1 )

            else
                ( mid, { s1 | lssMemberTable = insertMemberProvisional mid g (insertMemberGlobal mid g s1.lssMemberTable) } )


{-| Returns the global a member id stands for when its source is
`SourceGlobal`, and `Nothing` for any other member, including a partial
application.
-}
standaloneMemberGlobal : Int -> S -> ( Maybe TOpt.Global, S )
standaloneMemberGlobal mid s =
    ( case Kv.get mid s.lssMemberTable.sources of
        Just (SourceGlobal g) ->
            Just g

        _ ->
            Nothing
    , s
    )


{-| Returns the ground member id `g|<global>|<typeKey>` for global `g`, with the
table and next free id to continue with, recording a newly interned id as a
`SourceGlobal` of `g`.

Ground ids are never marked provisional, so grounding a set a second time
leaves them as they are. `typeKey` is expected to be the key of the
annotation-widened arrow type (`specWidenedKeyOf`; `groundSetMembers` builds
it that way), so that the lambda set of the arrow is not part of its own
members' identity.

-}
groundStandaloneMemberIdFor : TOpt.Global -> Hashed Mono.MonoType -> LssMemberTable -> Int -> ( Int, LssMemberTable, Int )
groundStandaloneMemberIdFor g typeKey table nextId =
    let
        ( mid, table1, next1 ) =
            internMemberKey (KeyGround g (QualType typeKey)) table nextId
    in
    if next1 == nextId then
        ( mid, table1, next1 )

    else
        ( mid, insertMemberGlobal mid g table1, next1 )


{-| Returns the members of a lambda set read back at the arrow
`paramT -> resultT`, with each provisional member rewritten to its ground
member, together with the table and next free id to continue with and the
counts for the grounding census.

A ground member is `g|<global>|<typeKey>`, where `typeKey` is the key of the
arrow type with its own lambda sets widened, so one global gets one ground id per
layout it is instantiated at. Members that are not provisional are kept as
they are.

Three cases. With no provisional member, `members` is returned unchanged. When
`paramT` or `resultT` still contains an unresolved type variable, nothing is
rewritten, because the key would contain item-specific variable ids, and each
provisional member is counted as `deferred`. Otherwise every provisional member
is rewritten and counted as `grounded`, and the result is sorted ascending
with duplicates removed. Rewriting never makes a set larger.

-}
groundSetMembers : Mono.MonoType -> Mono.MonoType -> List Int -> LssMemberTable -> Int -> { members : List Int, table : LssMemberTable, nextId : Int, grounded : Int, deferred : Int }
groundSetMembers paramT resultT members table0 nextId0 =
    if not (List.any (\mid -> Kv.member mid table0.provisionalStandalone) members) then
        { members = members, table = table0, nextId = nextId0, grounded = 0, deferred = 0 }

    else if Mono.containsAnyMVar paramT || Mono.containsAnyMVar resultT then
        { members = members
        , table = table0
        , nextId = nextId0
        , grounded = 0
        , deferred =
            List.foldl
                (\mid n ->
                    if Kv.member mid table0.provisionalStandalone then
                        n + 1

                    else
                        n
                )
                0
                members
        }

    else
        let
            -- `specWidenedKeyOf` without its normalization: the arrow has no `MVar` (tested
            -- above) and every annotation is `topWiden` once widened, so `Mono.specKeyType`
            -- would return it unchanged.
            typeKey =
                Mono.hashChild (Mono.widenSets (Mono.mFunction Mono.topWiden [ paramT ] resultT))

            rewritten =
                List.foldl
                    (\mid acc ->
                        case Kv.get mid acc.table.provisionalStandalone of
                            Nothing ->
                                { acc | members = mid :: acc.members }

                            Just g ->
                                let
                                    ( mid2, table1, next1 ) =
                                        groundStandaloneMemberIdFor g typeKey acc.table acc.nextId
                                in
                                { members = mid2 :: acc.members
                                , table = table1
                                , nextId = next1
                                , grounded = acc.grounded + 1
                                , deferred = acc.deferred
                                }
                    )
                    { members = [], table = table0, nextId = nextId0, grounded = 0, deferred = 0 }
                    members
        in
        { members = dedupAscending (List.sort rewritten.members)
        , table = rewritten.table
        , nextId = rewritten.nextId
        , grounded = rewritten.grounded
        , deferred = rewritten.deferred
        }


{-| Removes adjacent duplicates, which in a sorted list are all duplicates.
-}
dedupAscending : List Int -> List Int
dedupAscending xs =
    case xs of
        a :: ((b :: _) as rest) ->
            if a == b then
                dedupAscending rest

            else
                a :: dedupAscending rest

        _ ->
            xs


{-| Returns the member id for kernel `k`, given as its prefix, home and name,
under its `k|<home>.<name>` key and, unless the id already has a source,
records it as a `SourceKernel` of `k`.
-}
kernelMemberIdFor : ( String, String, String ) -> S -> ( Int, S )
kernelMemberIdFor (( _, home, name ) as k) s0 =
    case memberIdFor (KeyKernel home name) s0 of
        ( mid, s1 ) ->
            if Kv.member mid s1.lssMemberTable.sources then
                ( mid, s1 )

            else
                ( mid, { s1 | lssMemberTable = insertMemberKernel mid k s1.lssMemberTable } )


{-| Returns the kernel a member id stands for, as prefix, home and name, when
its source is `SourceKernel`, and `Nothing` otherwise.
-}
standaloneMemberKernel : Int -> S -> ( Maybe ( String, String, String ), S )
standaloneMemberKernel mid s =
    ( case Kv.get mid s.lssMemberTable.sources of
        Just (SourceKernel k) ->
            Just k

        _ ->
            Nothing
    , s
    )


{-| Runs `step` against an empty scratch store, then goes back to the item's
own store.

The step starts with an empty store, `memo` and `revMemo`, and with the
store-scoped `ItemAux` fields emptied (`clearedAux`). Afterwards the item's
store, `memo` and `revMemo` are put back and `ItemAux` is restored as
`restoredAux` describes. Everything else the step changed is kept, including
run-global state such as member ids and signatures, and the per-item
`varEnv` and multi-instance stacks.

Read-backs and constraints the step logged in the scratch store are dropped
with it. When there were any, their number is counted in `settled` (under
`lss.report`) and in `qShadow` (under `lss.qCensus`), as `scratchDropped`.

-}
withScratchStore : (S -> ( a, S )) -> S -> ( a, S )
withScratchStore step s0 =
    let
        sFresh =
            { s0 | store = freshStore, memo = CoreDict.empty, revMemo = Array.empty, itemAux = clearedAux s0.itemAux }
    in
    case step sFresh of
        ( a, s1 ) ->
            let
                -- Counts logged read-back calls, not set slots.
                s2 =
                    if s1.env.lss.report && not (List.isEmpty s1.itemAux.zonkLog) then
                        let
                            stats =
                                s1.lssStats

                            sig =
                                stats.sigStats

                            prev =
                                sig.settled
                        in
                        { s1 | lssStats = { stats | sigStats = { sig | settled = { prev | scratchDropped = prev.scratchDropped + List.length s1.itemAux.zonkLog } } } }

                    else
                        s1

                s3 =
                    if s2.env.lss.qCensus && not (List.isEmpty s2.itemAux.qLog) then
                        let
                            statsQ =
                                s2.lssStats

                            sigQ =
                                statsQ.sigStats

                            prevQ =
                                sigQ.qShadow
                        in
                        { s2 | lssStats = { statsQ | sigStats = { sigQ | qShadow = { prevQ | scratchDropped = prevQ.scratchDropped + List.length s2.itemAux.qLog } } } }

                    else
                        s2
            in
            ( a, { s3 | store = s0.store, memo = s0.memo, revMemo = s0.revMemo, itemAux = restoredAux s0.itemAux s3.itemAux } )



-- ====== WORKLIST / REGISTRY ======


{-| Returns the `SpecId` for `global` at `monoType`, creating the spec in the
registry if it is new.

The spec is not scheduled here: what a translation demands is work only if its
finished node still references it, which `scheduleReferenced` sees to. A demand
that comes to nothing, one of a discarded translation
(`Monomorphize.specializeNodeSaturating`) or of a kernel that is called directly
in the end, leaves a registry entry and nothing else. With LSS on the work is
done by `enqueueSpecKeyed`, whose docstring says how lambda sets take part in
the key; with LSS off the registry is keyed on the type as given.

The demand's open numbers are closed to `Int` before it is keyed and stored.
The key reads an open number as `Int` and `Prune` closes the stored type to
`Int` anyway, so the spec's ABI is the same either way; but a spec translated
at an open number and one translated at `Int` can demand different specs, so
which of the two demands came first would show (MONO\_039).

-}
enqueueSpec : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
enqueueSpec global demanded sIn =
    let
        closed =
            Mono.resolveNumberType (\_ -> False) demanded

        ( monoType, s0 ) =
            if sIn.env.test.freshVars then
                case freshBoxedVars closed sIn.nextMVarId of
                    ( t, next ) ->
                        ( t, { sIn | nextMVarId = next } )

            else
                ( closed, sIn )
    in
    if s0.env.lss.enabled then
        case enqueueSpecKeyed global monoType s0 of
            ( sid, s1 ) ->
                if s1.staleLog.on then
                    ( sid, recordDemand sid monoType (recordGrowth sid monoType s0 s1) )

                else
                    ( sid, s1 )

    else
        let
            ( specId, reg1 ) =
                Registry.getOrCreateSpecId global monoType s0.registry

            -- Without LSS a stored type never widens. Creation is detected by
            -- the registry's next id advancing.
            sw =
                if reg1.nextId > s0.registry.nextId then
                    recordFilingType specId monoType s0

                else
                    s0
        in
        -- `recordDemand` does nothing unless a check of the loop is on.
        enqueueSpecCommit specId reg1 False (recordDemand specId monoType sw)


{-| Finishes an enqueue of spec `specId`, given the registry `reg1` the probe
returned and whether the probe widened the spec's stored type.

For a spec not yet scheduled `reg1` is installed, and its translation will start
from the type stored there. A scheduled spec whose stored type was widened is
marked dirty (`markDirty`) rather than pushed again. Its translation may have
started from a narrower type, so its lambda sets could leave out values this
demand brings, and it must be translated again; the dirty specs are
re-translated together after the worklist drains, once per round instead of
once per widening. A scheduled spec whose type did not change is returned with
`s` unchanged, so `reg1` is not installed in that case.

-}
enqueueSpecCommit : Mono.SpecId -> Mono.SpecializationRegistry -> Bool -> S -> ( Mono.SpecId, S )
enqueueSpecCommit specId reg1 storedChanged s =
    if BitSet.member specId s.scheduled then
        if storedChanged then
            ( specId, markDirty specId reg1 s )

        else
            ( specId, s )

    else
        ( specId, { s | registry = reg1 } )


{-| Schedules the specs that the finished node of the current item references
(`refs`, in any order and with repeats) and that are not scheduled yet.

This is the only place a spec becomes work, apart from the roots
(`Monomorphize.seedSpec`), so without a spec budget the translated specs are
exactly the ones the roots reach over the references of finished nodes
(MONO\_041). Each is counted for its global and checked against the spec
watchdogs here, with the current item as the spec that led to it, so a demand
that comes to nothing cannot trip a limit either. A trip is recorded with
`ItemAux.pendingFailure`.

They are pushed in the order they were created, so the worklist is last in,
first out, and `scheduled` keeps a spec from being pushed twice.

-}
scheduleReferenced : List Mono.SpecId -> S -> S
scheduleReferenced refs s0 =
    List.foldl scheduleSpec
        (recordEdges refs s0)
        (List.sort (List.filter (\specId -> not (BitSet.member specId s0.scheduled)) refs))


{-| Keeps the references of the current item's finished node in the log
(`StaleLog.edgesOf`): the demand edges of its record, as they stand.
-}
recordEdges : List Mono.SpecId -> S -> S
recordEdges refs s =
    case ( s.staleLog.on, s.itemAux.currentSpecId ) of
        ( True, Just specId ) ->
            let
                l =
                    s.staleLog
            in
            { s | staleLog = { l | edgesOf = CoreDict.insert specId refs l.edgesOf } }

        _ ->
            s


{-| Does `scheduleReferenced` for one spec.
-}
scheduleSpec : Mono.SpecId -> S -> S
scheduleSpec specId s =
    if BitSet.member specId s.scheduled then
        s

    else
        let
            s1 =
                { s
                    | scheduled = BitSet.insertGrowing specId s.scheduled
                    , worklist = SpecializeGlobal specId :: s.worklist
                }
        in
        case Registry.lookupSpecKey specId s1.registry of
            Just ( global, monoType ) ->
                case checkScheduledSpec global monoType specId s1 of
                    ( Just failure, s2 ) ->
                        notePendingFailure failure s2

                    ( Nothing, s2 ) ->
                        s2

            Nothing ->
                s1


{-| Counts the outcome of a registry probe in the census: an identical hit, a
hit whose join changed nothing, or a hit whose join widened the stored type.
A `CreatedNew` outcome is not counted. These counters are not gated on the
report.
-}
bumpKeyedHit : Registry.KeyedHit -> S -> S
bumpKeyedHit hit s =
    let
        stats =
            s.lssStats
    in
    case hit of
        Registry.CreatedNew ->
            s

        Registry.HitIdentical ->
            { s | lssStats = { stats | joinIdenticalHit = stats.joinIdenticalHit + 1 } }

        Registry.HitNoopJoin ->
            { s | lssStats = { stats | joinNoop = stats.joinNoop + 1 } }

        Registry.HitChangedJoin ->
            { s | lssStats = { stats | joinChanged = stats.joinChanged + 1 } }


{-| Counts one completion join, the join of a finished spec's result into its
stored type, that changed the stored type.
-}
bumpCompletionJoin : S -> S
bumpCompletionJoin s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | completionJoins = stats.completionJoins + 1 } }


{-| Counts one completion join that changed nothing, in both
`completionJoinNoop` and `completionJoins`, so that `completionJoins` counts
every completion join.
-}
bumpCompletionJoinNoop : S -> S
bumpCompletionJoinNoop s =
    let
        stats =
            s.lssStats
    in
    { s
        | lssStats =
            { stats
                | completionJoins = stats.completionJoins + 1
                , completionJoinNoop = stats.completionJoinNoop + 1
            }
    }


{-| Installs registry `reg1` and marks `specId` dirty: its stored type was
widened after it was scheduled. A spec already dirty is not added to
`dirtyList` again.
-}
markDirty : Mono.SpecId -> Mono.SpecializationRegistry -> S -> S
markDirty specId reg1 s =
    if BitSet.member specId s.dirtySpecs then
        { s | registry = reg1 }

    else
        { s
            | registry = reg1
            , dirtySpecs = BitSet.insertGrowing specId s.dirtySpecs
            , dirtyList = specId :: s.dirtyList
        }


{-| Does `enqueueSpec` with LSS on.

The registry key depends on how many specs the global already has. While the
global is under its budget, `lss.maxSpecsPerGlobal` (0 or less means no
limit, the default), the key is `monoType` with its lambda sets, so demands
that differ only in lambda sets get separate specs and each body sees only
the functions that can reach it. Past the budget the key is `monoType` with
its lambda sets widened, and the demand is counted in `widenedByBudget`. A
widened key does not match a spec created under the budget unless every set
in that spec's type was ⊤, so the first demand past the budget can still
create a new spec.

Under the budget, so always when there is none, a demand that hits an existing
spec is neither joined into it nor makes it dirty
(`Registry.getOrCreateSpecIdExact`): equal keys mean equal demanded types, up
to the ids of boxed variables and the provenance codes of ⊤s, so the demand
brings nothing that the type the spec was filed under did not. Each spec is
then translated exactly once, from its filing key (MONO\_040). A join would be
wrong as well as idle: completing a spec rewrites its stored type
(`Translate.stampSelfSpine` drops other functions' members from the global's own
arrows, the body can add a ⊤), so a later demand at the same key would look
like growth and the spec would be translated again from a type that depends on
the work order.

Past the budget demands with different lambda sets share a key, and the probe
joins each into the spec's stored type (`Registry.getOrCreateSpecIdKeyed`,
LSS\_010); a join that widens the stored type of a scheduled spec marks it dirty
(see `enqueueSpecCommit`). That path, the number join in it, the dirty list and
the flush rounds of `Monomorphize.drain` are reachable only with a budget, and
with one the result does depend on the work order. Only creation
counts against the budget. A newly created spec has its annotation-widened
key recorded (`recordSpecWidenedKey`), which is what its lambda mints are
qualified by.

-}
enqueueSpecKeyed : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
enqueueSpecKeyed global monoType sIn =
    let
        ( gid, s0 ) =
            mintGlobalId global sIn

        tally =
            Maybe.withDefault emptySpecTally (Maybe.andThen identity (Array.get gid s0.specCountByGlobal))

        count =
            tally.count

        underBudget =
            s0.env.lss.maxSpecsPerGlobal <= 0 || count < s0.env.lss.maxSpecsPerGlobal

        -- Needed on both arms: the key past the budget, and the recorded
        -- creation key of a new spec.
        ( maybeWidened, sPre ) =
            let
                ( keyType, intern1 ) =
                    Intern.widenSets monoType s0.intern
            in
            ( Just keyType, withIntern intern1 s0 )

        ( ( specId, reg1, hit ), sProbe ) =
            if underBudget then
                ( Registry.getOrCreateSpecIdExact global monoType sPre.registry, sPre )

            else
                ( Registry.getOrCreateSpecIdKeyed global (Maybe.withDefault monoType maybeWidened) monoType sPre.registry
                , sPre
                )

        storedChanged =
            hit == Registry.HitChangedJoin

        s =
            bumpKeyedHit hit sProbe

        created =
            reg1.nextId > s.registry.nextId

        stats0 =
            s.lssStats

        s1 =
            { s
                | registry = reg1
                , specCountByGlobal =
                    if created then
                        arraySetGrowing gid (Just { count = count + 1, ids = specId :: tally.ids }) s.specCountByGlobal

                    else
                        s.specCountByGlobal
                , lssStats =
                    if underBudget then
                        stats0

                    else
                        { stats0 | widenedByBudget = stats0.widenedByBudget + 1 }
            }

        s2 =
            case ( created, maybeWidened ) of
                ( True, Just keyType ) ->
                    recordSpecWidenedKey specId
                        (specWidenedKeyOf keyType)
                        (recordFilingType specId
                            (if underBudget then
                                -- What the registry stored: the key's canonical type.
                                Mono.specKeyType monoType

                             else
                                keyType
                            )
                            s1
                        )

                _ ->
                    s1
    in
    enqueueSpecCommit specId s2.registry storedChanged s2


-- ====== PER-ITEM RESET ======


{-| An empty point store, with no Points and node-id recording off.
-}
freshStore : IO.State
freshStore =
    { ioRefsPoint = Array.empty
    , ioRefsMVector = Array.empty
    , names =
        { taken = CoreDict.empty
        , normals = 0
        , numbers = 0
        , comparables = 0
        , appendables = 0
        , compAppends = 0
        , canMemo = CoreDict.empty
        }
    , nodeIds =
        { mapping = Array.empty
        , syntheticExprIds = EverySet.empty
        , schemeBinderVars = CoreDict.empty
        , recording = False
        , trackSynthetic = False
        , wideIntLiterals = []
        }
    }


{-| Replaces every per-item field with its empty value, before a work item is
translated: an empty store, empty memos, an empty variable environment and
multi-instance stacks, and an empty `ItemAux`, which also clears any pending
failure. Anything still needed from the previous item's store must have been
read out before this. The counter of the `$ka<n>` locals (`kernelArgCounter`)
starts again at 0, so an item's local names do not depend on the items
translated before it (plans/incremental-front-end-03-order-free-output.md B2).
`LssMemberTable.rootLamOf` and `firstMint` are emptied for the same reason: they
serve one item, `firstMint` one spec when there is a spec budget (MONO\_040).
-}
resetItem : S -> S
resetItem s =
    let
        table =
            s.lssMemberTable
    in
    { s
        | lssMemberTable =
            { table
                | rootLamOf = Kv.empty

                -- Only a spec budget translates a spec twice (MONO_040), and its second
                -- translation must mint the same members as its first.
                , firstMint =
                    if s.env.lss.maxSpecsPerGlobal > 0 then
                        table.firstMint

                    else
                        Kv.empty
            }
        , kernelArgCounter = 0, store = freshStore, memo = CoreDict.empty, revMemo = Array.empty, varEnv = CoreDict.empty, numberMulti = [], localMulti = [], derivedDestructors = CoreDict.empty, localCanTypes = CoreDict.empty, itemAux = emptyItemAux }


{-| Binds a local variable's name to its mono type in `varEnv`.
-}
insertVar : String -> Mono.MonoType -> S -> S
insertVar name monoType s =
    { s | varEnv = CoreDict.insert name monoType s.varEnv }


{-| Returns the mono type `varEnv` binds a local variable's name to.
-}
lookupVar : String -> S -> ( Maybe Mono.MonoType, S )
lookupVar name s =
    ( CoreDict.get name s.varEnv, s )


{-| Runs `step` with an entry with no instances for the let-bound value
`defName` pushed onto `numberMulti`, then pops that entry and returns it, with
the instances `step` recorded, beside `step`'s result. `step` translates the
`let` body, whose uses record their types.

Nothing between the push and the pop removes a `numberMulti` entry (only
`resetItem` clears the stack, between items), so the popped entry is the
pushed one; an empty stack there is an `EngineBug`.

-}
withNumberMulti : String -> Step a -> Step ( a, NumberMultiEntry )
withNumberMulti defName step s0 =
    case step { s0 | numberMulti = { defName = defName, instances = Mono.specMapEmpty, rhsLam = Nothing, rhsPap = Nothing, pendingEnrich = CoreDict.empty } :: s0.numberMulti } of
        ( a, s1 ) ->
            case s1.numberMulti of
                top :: rest ->
                    ( ( a, top ), { s1 | numberMulti = rest } )

                [] ->
                    crashFailure (EngineBug "Engine.withNumberMulti: numberMulti stack empty after its own push")


{-| Returns the type of the first instance, the one named `name` itself, of the
innermost `numberMulti` entry for `name`; `Nothing` when there is no such entry
or it has no such instance yet.
-}
numberMultiRootType : String -> S -> ( Maybe Mono.MonoType, S )
numberMultiRootType name s =
    ( case List.head (List.filter (\e -> e.defName == name) s.numberMulti) of
        Just entry ->
            List.head (List.filter (\i -> i.freshName == name) (Mono.specMapValues entry.instances))
                |> Maybe.map .monoType

        Nothing ->
            Nothing
    , s
    )


{-| Returns the name and type of the instance of the `numberMulti` entry `name`
at `monoType`, recording a new instance if there is none: the first instance
is named `name`, later ones `name$v1`, `name$v2` and so on. See
`recordMultiInstance` for the case where `name` has no entry.
-}
recordNumberInstance : String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType ), S )
recordNumberInstance name monoType s =
    case recordNumberInstanceOrd name monoType s of
        ( ( freshName, instType, _ ), s1 ) ->
            ( ( freshName, instType ), s1 )


{-| Does `recordNumberInstance`, also returning the instance's ordinal.
-}
recordNumberInstanceOrd : String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType, Int ), S )
recordNumberInstanceOrd name monoType s =
    recordMultiInstance .numberMulti (\stk st -> { st | numberMulti = stk }) "$v" name monoType s


{-| Runs `step` with an entry with no instances for the let-bound function
`defName` pushed onto `localMulti`, with its right-hand side's lambda or
partial application if it is one, then pops that entry and returns it, with
the types `step` recorded uses at, beside `step`'s result. `step` translates
the `let` body.

As for `withNumberMulti`, the popped entry is the pushed one; an empty stack
there is an `EngineBug`.

-}
withLocalMulti : Maybe ( TypeIds.SrcLambdaId, Int ) -> Maybe ( TOpt.Global, Int ) -> String -> Step a -> Step ( a, NumberMultiEntry )
withLocalMulti rhsLam rhsPap defName step s0 =
    case step { s0 | localMulti = { defName = defName, instances = Mono.specMapEmpty, rhsLam = rhsLam, rhsPap = rhsPap, pendingEnrich = CoreDict.empty } :: s0.localMulti } of
        ( a, s1 ) ->
            case s1.localMulti of
                top :: rest ->
                    ( ( a, top ), { s1 | localMulti = rest } )

                [] ->
                    crashFailure (EngineBug "Engine.withLocalMulti: localMulti stack empty after its own push")


{-| Tells whether some `localMulti` entry is for `name`.
-}
isLocalMultiTarget : String -> S -> ( Bool, S )
isLocalMultiTarget name s =
    ( List.any (\e -> e.defName == name) s.localMulti, s )


{-| Returns what is known about a local name, in one call: whether a
`localMulti` entry is for it, whether a `numberMulti` entry is for it, and its
binding in `varEnv`.
-}
localVarInfo : String -> S -> ( ( Bool, Bool, Maybe Mono.MonoType ), S )
localVarInfo name s =
    ( ( List.any (\e -> e.defName == name) s.localMulti
      , List.any (\e -> e.defName == name) s.numberMulti
      , CoreDict.get name s.varEnv
      )
    , s
    )


{-| Returns the name, type and ordinal of the instance of the `localMulti` entry
`name` at `monoType`, recording a new instance if there is none: the first
instance is named `name`, later ones `name$1`, `name$2` and so on. The instance's
type has ⊤ for the functions its uses pass it (`widenConsumed`), since later uses,
and calls inside the function itself, can pass others (LSS\_046). See
`recordMultiInstance` for the case where `name` has no entry.
-}
recordLocalInstance : String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType, Int ), S )
recordLocalInstance name monoType s =
    recordMultiInstance .localMulti (\stk st -> { st | localMulti = stk }) "$" name (widenConsumed True monoType) s


{-| Returns a function type with every lambda set ⊤ at the arrows its callers
write, those `LssInfer.sealProduced` calls consumed; `produced` is the polarity
of the type itself.

A reference is read when it is translated, and a caller of the value it becomes
may be translated later and pass a function that is not in the set yet: in
`List.map (\g -> g dec) [ o4 ]` the list comes first. The spec would then be
made for the functions seen so far only.

-}
widenConsumed : Bool -> Mono.MonoType -> Mono.MonoType
widenConsumed produced monoType =
    let
        go : Bool -> Hash.Hashed Mono.MonoType -> Mono.MonoType
        go p t =
            widenConsumed p (Hash.value t)
    in
    case monoType of
        Mono.MFunction anno args ret ->
            Mono.mFunction
                (case anno of
                    Mono.LSet _ ->
                        if produced then
                            anno

                        else
                            Mono.topDeclOther

                    _ ->
                        anno
                )
                (List.map (go (not produced)) args)
                (go produced ret)

        Mono.MList t ->
            Mono.mList (go produced t)

        Mono.MTuple ts ->
            Mono.mTuple (Mono.tupleMap (go produced) ts)

        Mono.MRecord fields ->
            Mono.mRecord (CoreDict.map (\_ t -> go produced t) fields)

        Mono.MCustom home name args ->
            Mono.mCustom home name (List.map (go produced) args)

        _ ->
            monoType


{-| Returns the name, type and ordinal of the instance at `monoType` of the
innermost entry for `name` in the stack that `getStack` reads, recording a new
instance there if the entry has none at that type.

A new instance's ordinal is the number of instances the entry already had; it
is named `name` for ordinal 0 and `name ++ sep ++ ordinal` otherwise. Instances
are keyed by `monoType` with its lambda sets, so two uses that differ only in
lambda sets are two instances. When the stack has no entry for `name`, the
result is `name`, `monoType` and ordinal 0, and nothing is recorded.

-}
recordMultiInstance : (S -> List NumberMultiEntry) -> (List NumberMultiEntry -> S -> S) -> String -> String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType, Int ), S )
recordMultiInstance getStack setStack sep name monoType s =
    let
        update entry =
            case Mono.specMapGet monoType entry.instances of
                Just inst ->
                    ( entry, ( inst.freshName, inst.monoType, inst.ordinal ) )

                Nothing ->
                    let
                        idx =
                            Mono.specMapSize entry.instances

                        freshName =
                            if idx == 0 then
                                name

                            else
                                name ++ sep ++ String.fromInt idx

                        inst =
                            { freshName = freshName, monoType = monoType, ordinal = idx }
                    in
                    ( { entry | instances = Mono.specMapInsert monoType inst entry.instances }
                    , ( freshName, monoType, idx )
                    )

        go entries =
            case entries of
                [] ->
                    ( [], ( name, monoType, 0 ) )

                e :: rest ->
                    if e.defName == name then
                        let
                            ( e1, result ) =
                                update e
                        in
                        ( e1 :: rest, result )

                    else
                        let
                            ( rest1, result ) =
                                go rest
                        in
                        ( e :: rest1, result )

        ( newStack, res ) =
            go (getStack s)
    in
    ( res, setStack newStack s )


{-| Runs `step` and then puts `varEnv` back as it was, so local variables the
step binds do not reach sibling expressions. Every other change the step makes
is kept.
-}
scoped : (S -> ( a, S )) -> S -> ( a, S )
scoped step s0 =
    case step s0 of
        ( a, s1 ) ->
            ( a, { s1 | varEnv = s0.varEnv } )



-- ====== CLASSIFICATION MEMOS ======


{-| Returns the mono type `MonoMemo.schemeMono` holds for the global with id
`gid`.
-}
lookupSchemeMono : Int -> S -> ( Maybe Mono.MonoType, S )
lookupSchemeMono gid s =
    ( Maybe.andThen identity (Array.get gid s.monoMemo.schemeMono), s )


{-| Records the mono type of a global with a variable-free scheme in
`MonoMemo.schemeMono`, at the global's id `gid`.
-}
putSchemeMono : Int -> Mono.MonoType -> S -> S
putSchemeMono gid monoType s =
    let
        m =
            s.monoMemo
    in
    { s | monoMemo = { m | schemeMono = arraySetGrowing gid (Just monoType) m.schemeMono } }


{-| Returns the callee type, result type and `SpecId` that `MonoMemo.callMemo`
holds for a call key.
-}
lookupCallMemo : Mono.SpecKey -> S -> ( Maybe ( Mono.MonoType, Mono.MonoType, Mono.SpecId ), S )
lookupCallMemo key s =
    ( Mono.specKeyMapGet key s.monoMemo.callMemo, s )


{-| Records the callee type, result type and `SpecId` of a call in
`MonoMemo.callMemo`.
-}
putCallMemo : Mono.SpecKey -> ( Mono.MonoType, Mono.MonoType, Mono.SpecId ) -> S -> S
putCallMemo key entry s =
    let
        m =
            s.monoMemo
    in
    { s | monoMemo = { m | callMemo = Mono.specKeyMapInsert key entry m.callMemo } }



-- ====== INTERN TABLE ======


{-| Returns the canonical copy of `mt` from `S.intern`, adding `mt` to the table
if it is new.

Only the top node is looked up, so this is for a type whose children are
already canonical, such as one built from a single constructor over canonical
parts. Code that builds whole types interns each node as it builds it.

-}
consS : Mono.MonoType -> S -> ( Mono.MonoType, S )
consS mt s =
    let
        ( mt1, intern1 ) =
            Intern.hashCons mt s.intern
    in
    ( mt1, withIntern intern1 s )


{-| Returns the canonical copy of `mt`, whose parts need not be canonical, from
`S.intern`, adding it and its parts to the table where they are new
(`Intern.hashConsDeep`). For a type an annotation pass rebuilt with the plain
constructors: without it every reference holds a copy of its own, and the later
passes that walk every type of the graph pay for each copy.
-}
consDeepS : Mono.MonoType -> S -> ( Mono.MonoType, S )
consDeepS mt s =
    let
        ( mt1, intern1 ) =
            Intern.hashConsDeep mt s.intern
    in
    ( mt1, withIntern intern1 s )


{-| Installs `intern1` as `S.intern`, unless its `Intern.entries` count equals
the current table's, in which case `s` is returned unchanged.

`intern1` is expected to be the current table after zero or more additions, so
an equal count means nothing was added. Returning `s` itself then saves
copying the whole state record, which matters because a table is offered back
after every interned node. The test is on `Intern.entries` rather than on the
size of the canonical table because the table's memo of widened types can grow
without a new canonical type being added.

-}
withIntern : Intern -> S -> S
withIntern intern1 s =
    if Intern.entries intern1 == Intern.entries s.intern then
        s

    else
        { s | intern = intern1 }



-- ====== KEYS ======


{-| Returns an `MVarId` as an integer, for use as a `Dict` key.
-}
mvarIdKey : TypeIds.MVarId -> Int
mvarIdKey =
    Id.toComparable


{-| Tells whether `env.superStatic` constrains the type variable `mid` to `number`
or `comparable`, so that no value of its type can contain a function.

It answers `False` for every other variable, including one the table does not
know. That includes `compappend`, whose values cannot contain a function
either, and `appendable`, whose values can. A `False` is therefore only "not
known to be function-free".

-}
isScalarVar : S -> TypeIds.MVarId -> Bool
isScalarVar s mid =
    case classOf mid s.env of
        Just Vars.Number ->
            True

        Just Vars.Comparable ->
            True

        _ ->
            False


{-| Returns the index of a Point in its store, for use as a `Dict` key. Two
stores give the same index to different Points.
-}
pointKey : Vars.Variable -> Int
pointKey (Vars.Pt n) =
    n



-- ====== HELPERS ======


{-| Returns `arr` with `value` at `index`, padded with `Nothing` first when the
array is too short.
-}
arraySetGrowing : Int -> Maybe a -> Array (Maybe a) -> Array (Maybe a)
arraySetGrowing index value arr =
    let
        len =
            Array.length arr
    in
    if index < len then
        Array.set index value arr

    else
        Array.set index value (Array.append arr (Array.repeat (index - len + 1) Nothing))



-- ====== MONOMORPHIZATION KEYS (names.monoKeys, NAME_002) ======


{-| The state of the monomorphization keys experiment
(`Compiler.Monomorphize.Solver.MonoKeys`, NAME\_002), kept in `S` so that it
can be updated at the end of every work item.

`parts` chooses what runs (`Config.NamesConfig.monoKeysParts`). `holders` names
each source lambda by its holder (`FreeLocals.lambdaHolders`). `filing` holds,
at each `SpecId`, the type the registry filed the spec under when it was
created (`recordFilingType`). `keyOf` and `familyKeyOf` invert the member
table, drained from its logs. `memberKeys`, `familyKeys` and `specKeys` memoize
the member, family and filing keys (two-lane hashes); `keyTypes` and
`nodeTypes` memoize the hashes of hash-consed types, as spec keys and, for a
type with no type variable, exactly. `visiting` holds the members whose key is
being computed. `memberOwner` and `specOwner` map a key back to the first id
that had it, to count collisions. `records` holds each spec's record. `bodies`
holds the definitions' body hashes (no source position in them), and
`bodyPositions` their position hashes, kept only for the dump.
-}
type alias MonoKeys =
    { enabled : Bool
    , parts : Int
    , holders : Dict Int String
    , filing : Array (Maybe Mono.MonoType)
    , keyOf : Dict Int MemberKey
    , familyKeyOf : Dict Int FamilyKey
    , memberKeys : Dict Int ( Int, Int )
    , familyKeys : Dict Int ( Int, Int )
    , specKeys : Dict Int ( Int, Int )
    , keyTypes : Kv (Hashed Mono.MonoType) ( Int, Int )
    , nodeTypes : Kv (Hashed Mono.MonoType) ( Int, Int )
    , visiting : Dict Int ()
    , memberOwner : Dict ( Int, Int ) Int
    , specOwner : Dict ( Int, Int ) Int
    , records : Dict Int MonoKeysRecord
    , bodies : Dict String ( Int, Int )
    , bodyPositions : Dict String ( Int, Int )
    , census : MonoKeysCensus
    }


{-| One spec's stable record (NAME\_002): its global's name, its filing key,
the hash of its record form and the filing keys of the specs its node
references, sorted and without repeats.
-}
type alias MonoKeysRecord =
    { global : String
    , key : ( Int, Int )
    , hash : ( Int, Int )
    , refs : List ( Int, Int )
    }


{-| The counts of the experiment (`MonoKeys.finish`).
-}
type alias MonoKeysCensus =
    { defs : Int
    , defFallbacks : Int
    , members : Int
    , specs : Int
    , records : Int
    , retranslated : Int
    , collisions : Int
    , fallbacks : Int
    , memberCycles : Int
    }


{-| The experiment's state when it is off.
-}
disabledMonoKeys : MonoKeys
disabledMonoKeys =
    { enabled = False
    , parts = 0
    , holders = CoreDict.empty
    , filing = Array.empty
    , keyOf = CoreDict.empty
    , familyKeyOf = CoreDict.empty
    , memberKeys = CoreDict.empty
    , familyKeys = CoreDict.empty
    , specKeys = CoreDict.empty
    , keyTypes = Kv.empty
    , nodeTypes = Kv.empty
    , visiting = CoreDict.empty
    , memberOwner = CoreDict.empty
    , specOwner = CoreDict.empty
    , records = CoreDict.empty
    , bodies = CoreDict.empty
    , bodyPositions = CoreDict.empty
    , census = { defs = 0, defFallbacks = 0, members = 0, specs = 0, records = 0, retranslated = 0, collisions = 0, fallbacks = 0, memberCycles = 0 }
    }


{-| Records `keyType` as the type spec `specId` was filed under at its
creation, when the experiment is on: the K2 filing key is its global and this
type. Every creation goes through here: `enqueueSpec` (with the key the
registry probe used) and the seeds.
-}
recordFilingType : Mono.SpecId -> Mono.MonoType -> S -> S
recordFilingType specId keyType s =
    if s.monoKeys.enabled then
        let
            mk =
                s.monoKeys

            filing =
                if specId < Array.length mk.filing then
                    Array.set specId (Just keyType) mk.filing

                else
                    Array.push (Just keyType) (Array.append mk.filing (Array.repeat (specId - Array.length mk.filing) Nothing))
        in
        { s | monoKeys = { mk | filing = filing } }

    else
        s
