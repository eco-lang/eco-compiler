module Compiler.Monomorphize.Solver.Engine exposing
    ( S, Step, Failure(..), WorkItem(..)
    , MonoKeys, MonoKeysRecord, MonoKeysCensus, disabledMonoKeys, recordFilingType
    , traverse, traverseNonempty, foldlS, liftIO
    , freshVar, enqueueSpec, scheduleReferenced, withinSpecLimits, Growth, noGrowth
    , Indexed, noneIndexed, Reserved, noneReserved, Entry(..), entryOf, notFiled, anyNotFiled, indexAll, loopEnded, allFiled, reserveSpec, fileReserved, withinBreadth
    , StaleLog, StaleDemand, emptyStaleLog, recordDemand, LoopWrite(..), recordWrite, familyNumber
    , ReadGuard, withGuard, noteRead, unionFact, targetFact, kernelFact, kernelText, Slot(..), Bodies, DecodedBodies, Without, nothingWithout, ifaceOf, ifaceOfId, slotOf, linkedNodeOf, bodiesNow, decodedForNames, withBodyOf, withModuleOf, withModules, unionOf, classOf, classesFor, kernelAliasesOf
    , freshStore, resetItem, arraySetGrowing, hasNode, isInFile
    , mvarIdKey, pointKey
    , GlobalRef, globalIdOf, globalRef, mintGlobalId, nodeOf, nodeOfMono, nodeOfId, nodeGlobals, annotationOf, annotationOfId, lssSignatureOf, putLssSignature
    , AliasKey, AliasVerdict(..), ArrowFact, Env, GroundingStats, ItemAux, LayoutQualStats, LssMemberTable, LssSignature, LssStats, FamilyKey(..), KeyQualifier(..), MemberKey(..), MemberSource(..), MonoMemo, NumberInstance, NumberMultiEntry, OpenLets, QEntry(..), QPre(..), QShadowStats, SettledStats, SigFlowStats, SpecTally, bumpAppliedArrow, bumpArgFlowCensus, bumpArgFlowCensusBy, bumpCompletionJoin, bumpCompletionJoinNoop, bumpEdgeInstalled, bumpFlowDegraded, bumpKernelFactHit, bumpKernelLicensed, bumpTopMixedFlexSig, bumpWidenedByCf, bumpWidenedByKernel, bumpWidenedBySigSize, clearResidualReads, clearedAux, closeBinding, consS, consDeepS, crashFailure, emptyItemAux, emptyLssStats, emptyMemberTable, emptyMonoMemo, groundSetMembers, groundStandaloneMemberIdFor, insertVar, markDirty, rootTieKey, internMemberKey, isLocalMultiTarget, isScalarVar, kernelMemberIdFor, annoToken, lambdaInstanceMemberId, layoutQualKey, localInstanceTagFor, localVarInfo, lookupCallMemo, lookupSchemeMono, lookupVar, memberIdFor, memberKeyToString, memberTokens, parseCaptureSig, printCaptureSig, CaptureSigEntry, SigToken(..), SigMember(..), membersClass, memoizedSignatureTrivial, mixTag, qualifiedRawKey, notePendingFailure, numberMultiRootType, papMemberIdFor, papMemberKey, putAliasVerdict, putCallMemo, putSchemeMono, recordLocalInstance, recordMuTied, widenConsumed, recordNumberInstance, recordSpecWidenedKey, renderCaptureSig, renderFailure, restoredAux, scoped, specIdsForGlobal, specWidenedKeyOf, srcLambdaKey, standaloneMemberGlobal, standaloneMemberIdFor, standaloneMemberKernel, trivialSignature, withCaptureSig, withLocalMulti, withNumberMulti, withScratchStore
    )

{-| Translating one specialization of a program reads and extends facts that
belong to the whole run: which specializations exist, which function values an
arrow's type can hold, how a type was classified. This module defines the one
state value, `S`, in which the solver-based monomorphizer keeps those facts, and
the primitives over it that the other `Compiler.Monomorphize.Solver` modules
share.

Monomorphization turns a polymorphic program into one in which every function is
used at one concrete type. The solver engine does it one _work item_ at a time.
A work item is one specialization, or _spec_: one global definition at one
concrete `MonoType`, named by a `SpecId`. Translating a work item loads the
definition's types into a union-find _point store_ (an `IO.State` from
`Compiler.Type.State.IO`), unifies them with the demanded type, and reads the
results back as `MonoType`s. A work item starts with a fresh store, and every
store numbers its Points from 0, so a Point means nothing outside the store that
minted it.

That fact divides `S` in two. The run-global fields outlive a work item: among
them are the worklist, the specialization registry, the translated nodes, the
lambda-set signatures and member table, the classification memos and the
hash-cons table `intern`. The per-item fields are replaced by `resetItem`; among
them are the store, `memo` (MVarId to Point), `revMemo` (Point to the first
MVarId that minted it), the local variable environment, the multi-instance
stacks and `itemAux`. `resetItem` also resets some state that sits among the
run-global fields, as its docstring says. The `itemAux` fields that `clearedAux` empties are
_store-scoped_: `withScratchStore` runs a step against a separate store, so it
clears those fields on the way in and restores them on the way out.

`Step a` is `S -> ( a, S )`: plain state passing, with no failure channel. A
broken internal invariant goes to `crashFailure`. A program that needs too many
or too large specs is not a compiler fault: `scheduleReferenced` records that
failure in `ItemAux.pendingFailure`, and the driver in
`Compiler.Monomorphize.Solver.Monomorphize` reports it once the item finishes.
There are few combinators (`traverse`, `foldlS`, `scoped` and the like), and
they take the state directly; most sequencing is written out as
`case ... of ( a, s1 )` chains.

**Lambda-set specialization (LSS).** With `env.lss.enabled` on, a function type
carries a _lambda set_: what is known about the function values that can reach
that position (`Mono.LambdaSetAnno`). A value listed in a set is a _member_,
named by an integer _member id_. An _interned_ id comes from the supply
`nextMemberId` through the key table `LssMemberTable.byKey`, by get-or-create on
the member's key, a `MemberKey`. The key forms, written as the strings
`memberKeyToString` renders them, are:

  - `g|<global>` and `c|<global>`, a global used as a function value. Only a
    constructor has the `c|` form, and a reference to one can also have the
    `g|` form. These are _provisional_: when a set is read
    back at a concrete arrow, `groundSetMembers` rewrites them to _ground_
    members `g|<global>|<typeKey>`, one per global and instantiation layout.
  - `k|<home>.<name>`, a kernel function, and `a|<field>`, a record accessor.
  - `p|<global>|<n>`, a partial application of a global with `n` arguments
    supplied. It is never grounded and never treated as the global itself,
    because a direct call to the global would drop the supplied arguments.
  - `l|<raw>|<qualifier>`, a source lambda, where `raw` is the lambda's id from
    `AssignMVarIds` and the qualifier comes from the spec it was translated in
    (`KeyQualifier`). An instance tag and a capture signature can follow (see
    `lambdaInstanceMemberId`). A definition's root lambda uses its global's
    `g|<global>|<qualifier>` key instead, so that it is the same member a
    grounded reference to the global gives.

The supply starts at `TypeIds.firstRunId`, above all source lambda ids, so a raw lambda id and an
interned id never collide. A raw lambda id is used un-interned in signatures,
and wherever LSS is off or no spec is being translated.

A large part of the file is census: `LssStats` and its sub-records, and most of
the `bump*` functions, which count events for the LSS report (`lss.report`).
Some count only when the report is on, and their docstrings say so. A few fields
of `LssStats` do more than count (see its docstring).

@docs S, Step, Failure, WorkItem
@docs MonoKeys, MonoKeysRecord, MonoKeysCensus, disabledMonoKeys, recordFilingType
@docs traverse, traverseNonempty, foldlS, liftIO
@docs freshVar, enqueueSpec, scheduleReferenced, withinSpecLimits, Growth, noGrowth
@docs Indexed, noneIndexed, Reserved, noneReserved, Entry, entryOf, notFiled, anyNotFiled, indexAll, loopEnded, allFiled, reserveSpec, fileReserved, withinBreadth
@docs StaleLog, StaleDemand, emptyStaleLog, recordDemand, LoopWrite, recordWrite, familyNumber
@docs ReadGuard, withGuard, noteRead, unionFact, targetFact, kernelFact, kernelText, Slot, Bodies, DecodedBodies, Without, nothingWithout, ifaceOf, ifaceOfId, slotOf, linkedNodeOf, bodiesNow, decodedForNames, withBodyOf, withModuleOf, withModules, unionOf, classOf, classesFor, kernelAliasesOf
@docs freshStore, resetItem, arraySetGrowing, hasNode, isInFile
@docs mvarIdKey, pointKey
@docs GlobalRef, globalIdOf, globalRef, mintGlobalId, nodeOf, nodeOfMono, nodeOfId, nodeGlobals, annotationOf, annotationOfId, lssSignatureOf, putLssSignature
@docs AliasKey, AliasVerdict, ArrowFact, Env, GroundingStats, ItemAux, LayoutQualStats, LssMemberTable, LssSignature, LssStats, FamilyKey, KeyQualifier, MemberKey, MemberSource, MonoMemo, NumberInstance, NumberMultiEntry, OpenLets, QEntry, QPre, QShadowStats, SettledStats, SigFlowStats, SpecTally, bumpAppliedArrow, bumpArgFlowCensus, bumpArgFlowCensusBy, bumpCompletionJoin, bumpCompletionJoinNoop, bumpEdgeInstalled, bumpFlowDegraded, bumpKernelFactHit, bumpKernelLicensed, bumpTopMixedFlexSig, bumpWidenedByCf, bumpWidenedByKernel, bumpWidenedBySigSize, clearResidualReads, clearedAux, closeBinding, consS, consDeepS, crashFailure, emptyItemAux, emptyLssStats, emptyMemberTable, emptyMonoMemo, groundSetMembers, groundStandaloneMemberIdFor, insertVar, markDirty, rootTieKey, internMemberKey, isLocalMultiTarget, isScalarVar, kernelMemberIdFor, annoToken, lambdaInstanceMemberId, layoutQualKey, localInstanceTagFor, localVarInfo, lookupCallMemo, lookupSchemeMono, lookupVar, memberIdFor, memberKeyToString, memberTokens, parseCaptureSig, printCaptureSig, CaptureSigEntry, SigToken, SigMember, membersClass, memoizedSignatureTrivial, mixTag, qualifiedRawKey, notePendingFailure, numberMultiRootType, papMemberIdFor, papMemberKey, putAliasVerdict, putCallMemo, putSchemeMono, recordLocalInstance, recordMuTied, widenConsumed, recordNumberInstance, recordSpecWidenedKey, renderCaptureSig, renderFailure, restoredAux, scoped, specIdsForGlobal, specWidenedKeyOf, srcLambdaKey, standaloneMemberGlobal, standaloneMemberIdFor, standaloneMemberKernel, trivialSignature, withCaptureSig, withLocalMulti, withNumberMulti, withScratchStore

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
import Compiler.IR.Typed.Stub as Stub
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
import Data.Map as DMap
import Dict as CoreDict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import System.Crash as Crash



-- ====== STATE ======


{-| A log of what the translations of the run demanded, read and wrote, by spec.
Two switches turn it on. With `on`, set for the checks `test.staleCheck` and
`test.loopCheck`, all of it is kept. With `facts` alone, only what the state
file needs of each finished item is (`Compiler.Monomorphize.Solver.SpecState`):
the fields `reads`, `readsOf`, `curWrites` and `writes`. With neither, the log
stays empty.

`cur` holds the demands (target spec, demanded type) of the item being
translated, `last` those of each spec's latest finished translation, and
`serialOf` the serial number of that translation. `all` holds the demands logged
so far, newest first, those of discarded translation passes included. `actuals`
holds the node types each spec's translations produced, newest first, and `ins`
the stored types they started from. `grew` lists the joins that widened the
stored type of a spec already scheduled.

`reads` holds the facts that the item being translated has read beside those its
definition names (`noteRead`), over all its passes, and `readsOf` those of each
spec's latest finished translation. `curWrites` and `writes` do the same for the
writes that `recordWrite` logs. The other fields are counts and example rows of
the check.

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
    , edgesOf : CoreDict.Dict Int (List Int) -- the specs each finished node references, with repeats
    }


{-| A write that a translation makes to a run-wide table which a step after the
work loop reads, beside its node, its registry entry and the members it interns.

`WroteMuTied` is a member id added to `LssMemberTable.muTied`. `WrotePort` is a
port added to `S.ports`.

-}
type LoopWrite
    = WroteMuTied Int
    | WrotePort Mono.PortRegistration


{-| Logs a write of the current item, while facts are kept (`StaleLog.facts`).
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


{-| One demand for spec `target` at type `tipe`. `from` is the spec whose
translation made it, or -1 for a root. `serial` is the serial number of that
translation, 0 for a root demand, and negative for a demand logged as belonging
to no finished translation.
-}
type alias StaleDemand =
    { from : Int, serial : Int, target : Int, tipe : Mono.MonoType }


{-| Creates an empty log, with both `on` and `facts` set to the argument.
-}
emptyStaleLog : Bool -> StaleLog
emptyStaleLog on =
    { on = on, facts = on, cur = [], last = CoreDict.empty, serialOf = CoreDict.empty, all = [], actuals = CoreDict.empty, serial = 0, checked = 0, uncovered = 0, uncoveredNoTarget = 0, uncoveredRetrans = 0, examples = [], satDiscarded = 0, ins = CoreDict.empty, grew = [], injectedSets = 0, curWrites = [], writes = CoreDict.empty, reads = CoreDict.empty, edgesOf = CoreDict.empty, readsOf = CoreDict.empty }



-- ====== READS OF THE PROGRAM ======


{-| The facts about the program that one spec's translation may read beside its
filing key: those its record names (`Compiler.Monomorphize.Solver.ReadSet`).

While `Env.guard` holds one, a read of the program through the functions of this
module that check it stops the compiler when the guard has no fact for that
read, and the message names the spec and the read. It is a check that the record
is complete, and is used when a spec is translated again by itself
(`test.loopCheck`). `linkedNodeOf` does not check.

`spec` names the spec in that message. `nodes` are the definitions that may be
read whole. `globals` are those whose annotation, signature and interface
(`ifaceOf`) may be read. `vars` and `lambdas` are the ids the record's
hashes cover. A type variable numbered from `firstFresh` on was made by the
solver, and asking for its class is allowed.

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


{-| Sets the guard that reads of the program are checked against, or removes it
when given `Nothing`.
-}
withGuard : Maybe ReadGuard -> S -> S
withGuard guard s =
    let
        env : Env
        env =
            s.env
    in
    { s | env = { env | guard = guard } }


{-| Returns `value`, read from a program table, when `known` is true, and stops
the compiler otherwise: the guard has no fact for the read `what`.
-}
allowed : ReadGuard -> Bool -> String -> a -> a
allowed guard known what value =
    if known then
        value

    else
        crashFailure (EngineBug ("read set: the translation of " ++ guard.spec ++ " reads " ++ what ++ ", which its record does not name"))


{-| Notes that the item being translated reads the fact `fact`, which its
definition does not name (`unionFact`, `targetFact`, `kernelFact`).

It does nothing unless facts are kept (`StaleLog.facts`). Bit 4 of `test.inject`
also turns it off, as a fault for the read check to find.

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


{-| Returns the name of a fact: the declaration of a custom type, or that there
is none.
-}
unionFact : ModuleName.Canonical -> String -> String
unionFact home name =
    "union " ++ BodyHash.globalName (TOpt.Global home name)


{-| Returns the name of a fact: what a translation reads of a global that a
lambda-set member named, which is its annotation, its signature and its
interface.
-}
targetFact : TOpt.Global -> String
targetFact g =
    "target " ++ BodyHash.globalName g


{-| Returns the name of a fact: the arities that a kernel's aliases declare.
-}
kernelFact : ( String, String, String ) -> String
kernelFact k =
    "karity " ++ kernelText k


{-| Renders a kernel, given as its prefix, home and name, as the facts write it.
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


{-| Tells whether the guard allows asking for the class of a type variable: the
record covers it, or the solver made it.
-}
classKnown : ReadGuard -> TypeIds.MVarId -> Bool
classKnown guard mid =
    mvarIdKey mid >= guard.firstFresh || CoreDict.member (mvarIdKey mid) guard.vars


{-| Returns the whole table of super classes, for a walk of `t` that looks up
only the variables of `t` in it. A guard is checked for the variables of `t`.
-}
classesFor : Can.Type TypeIds.MVarId -> Env -> Dict Int Vars.SuperType
classesFor t env =
    case env.guard of
        Nothing ->
            env.superStatic

        Just guard ->
            allowed guard (typeVarsKnown guard t) "the class of a type variable of a type it loads" env.superStatic


{-| Tells whether the guard allows asking for the class of every type variable
in `t`.
-}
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


{-| Returns the program's aliases of a kernel, each with the arity it declares,
or `Nothing` for a kernel with no alias.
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


{-| Records a demand for spec `target` at `tipe` when `StaleLog.on` is set: in
the current item's list while a spec is being translated, and as a root demand
otherwise.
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


{-| Gives each occurrence of a boxed type variable in a type an id of its own,
from `next` on, and returns the next unused id.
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


{-| Records in `StaleLog.grew` that the join of demand `tipe` widened the stored
type of `target`, when the state went from `before` to `after` by such a join
and `target` was already scheduled.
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


{-| The specs that `enqueueSpec` has created so far for one global under LSS:
how many, for the per-global spec budget, and their ids, newest first. A root
spec is not in it.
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


{-| Returns the ids of the specs `enqueueSpec` has created for `global`, newest
first. The list is empty when LSS is off, because the tally is kept only with
LSS on.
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
`members` from the facts as pairs of a representative ordinal (`rep`) and member
ids. Only the LSS report reads it.

-}
type alias LssSignature =
    { arrows : Array ArrowFact
    , trivial : Bool
    , residual : List ( Int, List Int )
    }


{-| The run's LSS counters and histograms. Most of them only feed the LSS
report, and some are filled only under `lss.report`.

Two are used for more. `joinRounds` counts the rounds, after the worklist
drains, that take up dirty specs again: the driver stops with an error when one
more round than its cap would be needed. `retranslations` counts the times a
finished spec was taken up again, and a failed unification reports it together
with `joinRounds`. A spec becomes dirty
through a join past a spec budget (`lss.maxSpecsPerGlobal`), so without one both
stay 0, unless a test injects dirty specs.

-}
type alias LssStats =
    { setsZonked : Int
    , mergedSpecs : Int -- specs merged into another after the work loop
    , mergeBodiesDiffer : Int -- of those, those whose body differs from the kept one's
    , mergeTies : Int -- merge classes whose kept spec was chosen by the hash of its filing type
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
    , declinedKernelCNumber : Int -- `List.cons` calls (`Translate.bumpKernelDeclineEmission`)
    , declinedKernelEmission : Int
    , declinedKernelArity : Int -- the call's arity is not the one the kernel is listed with
    , kernelUnsolvedHist : CoreDict.Dict String Int -- licensed kernels whose check at an occurrence failed -> count
    , kernelMissHist : CoreDict.Dict String Int -- "home.name" of kernels not on the direct-call list -> call sites

    -- How set writes and registry joins went
    , setWriteSkip : Int
    , setWriteFlex : Int
    , setWriteTopJoin : Int
    , setWriteUnion : Int
    , joinIdenticalHit : Int -- registry hit for which no join was made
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

`mints` counts the first mints of a lambda instance in a spec, a definition's
root lambda included. A mint answered from `LssMemberTable.firstMint`, or by a
μ-tie, is not in it. Of those mints, `shared` counts the ones whose id was first
minted under a different spec, `fallback` the ones qualified by `SpecId` because
their spec had no recorded widened key, `instApplied` the ones that carried an
instance tag, and `capQualified` the ones whose key carries a capture signature.
`memoHit` counts the mints answered from `firstMint`. `tieBypass` counts mints
of either kind where the spec's demand carried the very id the mint gives, so
that no μ-tie was recorded.

`instCapped` counts the instance tags refused at the `maxInstances` cap, and
`instRootSkip` those refused because the lambda is a definition's root lambda.
`capOpaque` counts the free locals left out of a capture signature because they
are local-multi functions or have no `varEnv` entry, and `capMissing` the
signatures left empty because the lambda has no `Env.lambdaFreeLocals` entry.
`sigDrift` is counted under `lss.report`, where some memo hits have their key
rendered afresh: it counts those whose new key differs from the one the id was
minted under.

`tieChoice` counts the work items whose demand carried two or more member ids for
one lambda key, where the μ-tie takes the one with the least stable token.
`tieEqual` counts the lambda keys for which two ids had that token, so that the
smaller id was taken. It is expected to be 0, because member ids depend on the
work order.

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
boundaries and call arguments, plus the nested census records `QShadowStats` and
`SettledStats`.

`widenedBySigSize` counts signature arrows whose member list exceeded
`maxSetSize` and became ⊤, and `topMixedFlexSig` signature sets resolved to ⊤
because a source they drew from was never written. Those two count whether or
not the report is on. `qShadow` and `qInfer` are filled under `lss.qCensus`, and
the other fields under `lss.report`.

`topMixedFlexDemand` counts read-backs of sets with members that drew on a
source never written. `kernelFactHits` counts kernel boundaries handled by a
positional fact row and `kernelLicensed` those passed through by a license.
`multiSetsByArrow` maps an arrow's key to the union of the sets of two or more
members read back there, and `appliedArrows` counts how often each arrow was
applied to an argument. Both outlive `resetItem`, so they gather across specs.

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


{-| A census that compares two ways of computing lambda sets, accumulated across
work items.

The store joins members into a slot as they are written. Alongside that, under
`lss.qCensus`, set writes are recorded as inclusion constraints (each a `QEntry`
in `ItemAux.qLog`), and at the end of an item the least solution of those
constraints is compared, slot class by slot class, with what the store holds. A
slot class is the set of slots the solver unified into one. `agree` counts
classes where the two answers are equal, and the `diverge*` counters count the
ways they differ. `unresolved` counts classes the store still holds as
unconstrained at the end of the item. `reaching` and `internal` split the
classes by whether the definition's root type reaches them. In an item without a
root every class counts as `internal`, and `sigRoots` counts the items with one.
`subMerged` and `subUnseen` split the `divergeSub` classes by whether every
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
    , scratchDropped : Int -- constraints recorded inside `withScratchStore` and dropped with it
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


{-| A census of an item's set read-backs, repeated when the item finishes
against the same store, which by then holds every write of the item. It is
filled only under `lss.report`.

`zonked` counts the sets read back in the repeat. `causeTop` counts those that
are ⊤ for another reason than their size, and `causeVar` those that are still
unresolved. `varArrows` and
`setArrows` count, by arrow, the read-backs that came out unresolved and those
that came out as a set of members; an arrow with no `ArrowId` is in neither.
`scratchDropped` counts the types read back inside `withScratchStore`, which
cannot be repeated because their store is gone.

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


{-| What a member stands for, recorded in `LssMemberTable.sources`. A member can
have no entry there: an `l|` lambda instance has none.

`SourceGlobal` is a global function or constructor. It is recorded for `g|` and
`c|` members, for ground `g|<global>|<typeKey>` members, and for a definition's
root lambda (see `lambdaInstanceMemberId`).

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


{-| What qualifies a lambda or ground member by the spec or arrow it belongs to:
`QualType`, an annotation-widened type, as `specWidenedKeyOf` builds it, or
`QualSpecId`, the `SpecId` of a spec with no recorded widened key. A rendered
type does not start with a digit, so the two forms render differently.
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

`byKey` is the interning table: `MemberKey` to member id. `internMemberKey`
gives each new key a fresh id, so no two keys share one. `sources` says what a
member stands for, where that is recorded (`MemberSource`). `lambdaQualified` maps a
qualified lambda member to the lambda key it was minted from (`qualifiedRawKey`)
and the first spec that minted it, which is -1 for a member that was imported
and not minted by a translation. Several specs can share the id. `muTied` holds
the ids a μ-tie has reused (see `lambdaInstanceMemberId`).
`provisionalStandalone` holds the provisional `g|` and `c|` ids, with their
global, and is what `groundSetMembers` rewrites. `specWidenedKeys` holds, at the
index of a `SpecId`, the key of the annotation-widened type the spec was created
at (`recordSpecWidenedKey`). A spec with none recorded is `Nothing` or past the
end.

Two tables serve the item being translated, and `resetItem` empties them.
`rootLamOf` maps a raw lambda id to the global whose definition it is the root
lambda of. `firstMint` maps `( specId, lambda key )` to the id and key of that
lambda instance's first mint in that spec, so that a later mint of the instance
in the spec, at another mint site or in another pass, returns the same id. With
a spec budget (`lss.maxSpecsPerGlobal`) a spec can be translated twice, and
`firstMint` is then kept for the whole run.

`familyOf` maps an `l|` member to the number of its _family key_, which is its
key without the capture signature (`layoutQualKey`). `families` numbers the
family keys in order of first use, and `familyCount` is the size of `families`.
A capture signature names a captured lambda member by its family number
(`memberTokens`).

`internLog` and `familyLog` list the members and families interned since they
were last emptied, newest first, with their keys, because `byKey` and `families`
are not cheap to invert. `Compiler.Monomorphize.Solver.MonoKeys` empties them
when stable keys are kept (`MonoKeys.enabled`); otherwise they only grow.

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
variables, at the callee's global id (`S.globalIds`). `callMemo` holds, for some
calls at argument and result types without variables, the callee's mono type, the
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
    { setsZonked = 0, mergedSpecs = 0, mergeBodiesDiffer = 0, mergeTies = 0, joinRounds = 0, retranslations = 0, widenedBySize = 0, widenedByKernel = 0, widenedByBudget = 0, devirtDirect = 0, devirtKernel = 0, sizeHist = CoreDict.empty, unqualifiedLambdaMints = 0, declinedKernelShape = 0, declinedKernelCNumber = 0, declinedKernelEmission = 0, declinedKernelArity = 0, kernelUnsolvedHist = CoreDict.empty, kernelMissHist = CoreDict.empty, setWriteSkip = 0, setWriteFlex = 0, setWriteTopJoin = 0, setWriteUnion = 0, joinIdenticalHit = 0, joinNoop = 0, joinChanged = 0, completionJoins = 0, completionJoinNoop = 0, widenedSizeHist = CoreDict.empty, slotsMinted = 0, grounding = { grounded = 0, deferred = 0 }, sigStats = { widenedBySigSize = 0, widenedByCf = 0, kernelFactHits = 0, kernelLicensed = 0, edgesInstalled = 0, flowDegraded = 0, multiSetsByArrow = CoreDict.empty, appliedArrows = CoreDict.empty, topMixedFlexSig = 0, topMixedFlexDemand = 0, argFlowCensus = CoreDict.empty, settled = emptySettledStats, qShadow = emptyQShadowStats, qInfer = emptyQShadowStats }, layoutQual = { mints = 0, shared = 0, fallback = 0, tieBypass = 0, instApplied = 0, instCapped = 0, instRootSkip = 0, capQualified = 0, capOpaque = 0, capMissing = 0, memoHit = 0, sigDrift = 0, tieChoice = 0, tieEqual = 0 } }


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


{-| Returns the key that names a lambda within one instance. It keys
`ItemAux.demandQualified` and is a component of the keys of
`LssMemberTable.firstMint` and of the values of `LssMemberTable.lambdaQualified`.

Two different pairs of a lambda and a tag never give the same key, since a
lambda would then be given the member of another one: an instance tag is below
2^30 (`mixTag`), so the lambda's id is put above it. In JavaScript, where an `Int`
is a double, that holds for ids below 2^23 (8,388,608); ids count the lambdas of
the whole program from 0, and the compiler's own source has about 18,000.

-}
qualifiedRawKey : Int -> Int -> Int
qualifiedRawKey raw instTag =
    raw * 1073741824 + instTag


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
one member. With LSS on and a spec being translated (`ItemAux.currentSpecId`),
the id is interned under a key qualified by that spec. The key starts with the
_family key_ that `layoutQualKey` builds: the raw lambda id, the key of the
annotation-widened type the spec was created at, and the instance tag when the
lambda is inside an instance of a let-bound function. The _capture signature_
follows: the lambda sets of the function values that the body uses without
binding them (`renderCaptureSig`). Two specs that differ only in lambda sets the
lambda does not capture therefore share one id, and two copies whose capture
signatures differ get two.

A definition's root lambda gets its global's `g|<global>|<qualifier>` key
instead, with no tag and no signature, so that its id is the one grounding gives
a reference to that global at the same layout. The id is recorded as a
`SourceGlobal`.

The first such mint of a lambda instance in a spec is recorded in
`LssMemberTable.firstMint`, and later mints return the recorded id, whatever the
variable environment holds by then. So a closure and the arrows it flows through
get one id.

The demand takes precedence over that. When the spec's stored type already
carries a different id for this lambda (`ItemAux.demandQualified`), that id is
returned and recorded in `LssMemberTable.muTied`: this is the _μ-tie_. Without
it, a recursive function whose specs feed their own lambda back into their
demand could mint another id for that lambda, and so need another spec.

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
`specId`, by calling `lambdaMemberLayoutQualified`.
-}
lambdaInstanceMemberGo : Int -> Int -> Int -> S -> ( Int, S )
lambdaInstanceMemberGo raw instTag specId s0 =
    lambdaMemberLayoutQualified raw instTag specId s0


{-| Returns the member id for lambda `raw`, under instance tag `instTag`, minted
while translating spec `specId`, as `lambdaInstanceMemberId` describes.

The id this spec's mint gives is the recorded first mint, or else the id of the
key `mintKeyFor` builds. When the demand carries that same id, nothing is
recorded in `muTied` and the mint is counted as a `tieBypass`. When it carries
another, the demand's id is returned and `muTied` records it. A tie is not
recorded as a first mint, so a later translation of the spec looks its tie up
afresh.

The tie is looked up in `ItemAux.demandQualified` under `qualifiedRawKey`, but
under `rootTieKey` for the root lambda of the global being translated. The
ground members of that global are filed there whether or not a spec has minted
them yet, so whether the root lambda is tied is read from the demand alone and
does not depend on which specs were translated earlier.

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
`mintedKey`, the key the recorded id was minted under. The capture counters that
the fresh rendering bumps are put back.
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
signature `sig`. `memberKeyToString` writes it as the family key followed by
`|c:<sig>`, or as the family key alone when `sig` is empty.
-}
withCaptureSig : FamilyKey -> String -> MemberKey
withCaptureSig familyKey sig =
    KeyLambda familyKey sig


{-| Returns the capture signature of source lambda `raw`, from its free locals
in `Env.lambdaFreeLocals` and their types in the variable environment.

A free local that is a local-multi function, or has no `varEnv` entry, is
_opaque_: which instance or type it has is not known before the body is
translated, so it is left out and counted in `capOpaque`. A lambda with no table
entry gets the empty signature and is counted in `capMissing`. The rest are
rendered by `renderCaptureSig`.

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
            CoreDict.get raw env.lambdaFreeLocals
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
`LSet`, `~[m1,m2]` for an `LPartial`, `?` for an `LTop` and `!` for an `LVar`. A
set variable is numbered per read-back, so its number would make the same unknown
render two ways. It has a sign of its own because only `?` says all there is to
know about the arrow (`Compiler.Monomorphize.LambdaFacts.isExact`). Members are
rendered by `memberTokens`.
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
            "!"


{-| Renders the members of a set for a capture signature, sorted as strings and
without duplicates, joined with `,`. A lambda member with a family in `familyOf`
is rendered `f<family>`, not by its own id; any other member by its id.

Naming a captured lambda by its family bounds a key's nesting at one level: a
lambda's key names the families of the lambdas it captures, not their capture
signatures. Without that bound, recursion that wraps lambdas inside lambdas
could mint new keys, and so new specs, without end.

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


{-| One arrow's token in a capture signature: `?` (`SigUnknown`), `!`
(`SigVariable`), or a set of members, `[...]` (`SigSet False`) or `~[...]`
(`SigSet True`), as `annoToken` writes them.
-}
type SigToken
    = SigUnknown
    | SigVariable
    | SigSet Bool (List SigMember)


{-| One member in a capture signature's set: `f<family>` (`SigFamily`) or a
member id (`SigMember`), as `memberTokens` writes them.
-}
type SigMember
    = SigFamily Int
    | SigMember Int


{-| Parses a capture signature as `renderCaptureSig` writes it:
`name=tok,tok;name=tok`, where each `tok` is `?`, `!`, `[ms]` or `~[ms]` and `ms` is
`f<family>` or `<member id>` items joined by `,`. The empty string is the empty
signature. Returns `Nothing` when an entry has no `=` or one of its tokens does
not parse; names are not checked.
-}
parseCaptureSig : String -> Maybe (List CaptureSigEntry)
parseCaptureSig sig =
    if sig == "" then
        Just []

    else
        String.split ";" sig
            |> List.map parseSigEntry
            |> List.foldr (Maybe.map2 (::)) (Just [])


{-| Parses one `name=tok,tok` entry, whose name ends at the first `=`.
-}
parseSigEntry : String -> Maybe CaptureSigEntry
parseSigEntry entry =
    case String.indexes "=" entry of
        i :: _ ->
            Maybe.map (\toks -> ( String.left i entry, toks ))
                (parseSigTokens (String.dropLeft (i + 1) entry) [])

        [] ->
            Nothing


{-| Parses the tokens of one entry, joined by `,`, after those already in `acc`,
which is newest first. At least one token is required.
-}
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

    else if String.startsWith "!" rest then
        next SigVariable (String.dropLeft 1 rest)

    else if String.startsWith "~[" rest then
        set True (String.dropLeft 2 rest)

    else if String.startsWith "[" rest then
        set False (String.dropLeft 1 rest)

    else
        Nothing


{-| Parses what stands between the brackets of a set: `f<family>` and
`<member id>` items joined by `,`, or nothing.
-}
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

                                    SigVariable ->
                                        "!"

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


{-| Records `wkey` as the key of the annotation-widened type that spec `specId`
was created at, replacing any earlier one. `specWidenedKeyOf` builds such a key
from the widened type.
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


{-| Counts in `widenedByKernel` one use of a kernel, or one port, at which lambda
sets are made ⊤. It counts even when the types there have no set, and whether or
not the report is on.
-}
bumpWidenedByKernel : S -> S
bumpWidenedByKernel s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | widenedByKernel = stats.widenedByKernel + 1 } }


{-| Counts one signature arrow whose member list exceeded `maxSetSize` and
became ⊤. It counts whether or not the report is on.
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


{-| Counts, under `lss.report`, one place where a signature's flow makes arrows
⊤: a join of two types that stop matching there, or the result of an `if` or
`case` with a branch whose functions may not be known. A mismatch counts even
when neither side has an arrow.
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
was resolved to ⊤ rather than to its known members. It counts whether or not the
report is on.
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


{-| Records failure `f` in `ItemAux.pendingFailure`, for the driver to return as
an error, unless a failure is already recorded, which is kept.

Recording it does not stop the current item: the driver reads the failure after
the item finishes.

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


{-| Counts the newly scheduled spec of `global` at `monoType`, then checks it against the
spec watchdogs (`checkSpecWatchdogs`), returning their failure.

A global with many specs is put on `Growth.asked`, for the driver to find out whether its
specs can ever end (`Compiler.Monomorphize.Solver.PolymorphicRecursion`). The number is only
the occasion to ask: the answer does not depend on it.

The type is `Nothing` for a spec of the state file that is not filed (`Indexed`). It is counted
like any other, and its size is not measured (`checkSpecWatchdogs`).

-}
checkScheduledSpec : Mono.Global -> Maybe Mono.MonoType -> S -> ( Maybe Failure, S )
checkScheduledSpec global monoType s =
    let
        count =
            Maybe.withDefault 0 (Kv.get global s.scheduledByGlobal) + 1

        counted =
            { s | scheduledByGlobal = Kv.insert global count s.scheduledByGlobal }

        growth =
            counted.growth
    in
    ( checkSpecWatchdogs global monoType count counted
    , if count < specsBeforeAsking || Kv.member global growth.settled then
        counted

      else
        { counted | growth = { growth | asked = global :: growth.asked } }
    )


{-| How many specs a global has before the driver asks whether they end. An endless program
gets there whatever the number is, and most programs never do for a function that calls
itself.
-}
specsBeforeAsking : Int
specsBeforeAsking =
    4


{-| What the loop knows about polymorphic recursion
(`Compiler.Monomorphize.Solver.PolymorphicRecursion`).

`roots` are the globals of the seeded specs. `asked` are the globals that got many specs, and
`settled` those whose specs are known to end. `local` holds the groups of local functions
found to call each other at ever larger types, each described by its message. `decided` counts the globals that the check was asked for
and decided, and `walked` the definitions that it translated for them.

-}
type alias Growth =
    { roots : List Mono.Global
    , asked : List Mono.Global
    , settled : Kv Mono.Global ()
    , local : List String
    , decided : Int
    , walked : Int
    }


{-| Creates a `Growth` that knows nothing.
-}
noGrowth : Growth
noGrowth =
    { roots = [], asked = [], settled = Kv.empty, local = [], decided = 0, walked = 0 }


{-| Checks a newly scheduled spec of `global` at `monoType` against the spec
watchdogs in `env.limits`, returning a `LimitExceeded` failure when one trips.

The breadth watchdog trips when `count`, the global's count in
`S.scheduledByGlobal` with this spec included, is above `specBreadth`. The size
watchdog trips when `monoType` has more than `specTypeNodes` nodes. A limit of 0
or less disables its check. The type is `Nothing` for a spec of the state file that is
not filed: the file says that its type was within the limit of the build that wrote it,
and a build with a lower limit files every spec of the file
(`Compiler.Monomorphize.Solver.SpecState.load`). The watchdogs exist because polymorphic recursion
through annotated mutually recursive definitions is legal Elm and can demand
ever larger types without end. The message names the global being specialized
when there is one.

-}
checkSpecWatchdogs : Mono.Global -> Maybe Mono.MonoType -> Int -> S -> Maybe Failure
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
        Just (LimitExceeded (Registry.breadthLimitMessage Registry.EndlessCheckPassed global count limits.specBreadth ++ context ()))

    else if limits.specTypeNodes > 0 && not (Maybe.withDefault True (Maybe.map (Mono.typeNodesWithin limits.specTypeNodes) monoType)) then
        Just (LimitExceeded (Registry.typeNodesLimitMessage Registry.EndlessCheckPassed global limits.specTypeNodes ++ context ()))

    else
        Nothing


{-| Tells whether scheduling a spec of `global` at `monoType` as the `count`th of that
global passes the two spec watchdogs that look at one spec, its breadth and its size
(`mono.limits`).
-}
withinSpecLimits : Mono.Global -> Mono.MonoType -> Int -> S -> Bool
withinSpecLimits global monoType count s =
    checkSpecWatchdogs global (Just monoType) count s == Nothing


{-| A definition of the program: its node, or what its stub has of it (`Compiler.IR.Typed.Stub`) if its
module is not decoded. The number of parameters in that is the one after the passes that run before the
monomorphizer. A definition that the stub has whole is `There`.
-}
type Slot
    = There (TOpt.Node TypeIds.MVarId)
    | NotDecoded (Stub.Shape TypeIds.MVarId)


{-| The bodies that are not decoded, and how to get them. `decode` gives the nodes of modules, named as
`ModuleName.toComparableCanonical` does, as they are in the whole program.

`waiting` are the modules that are not decoded.

`before` has the nodes of the modules that were decoded during the run as they are before the passes. `count` says how many
these are, each of them decoded once, and `forNames` how many were decoded for the names of members only (`bodiesNow`), and not kept.

-}
type alias Bodies =
    { decode : Dict String () -> DecodedBodies
    , waiting : Dict String ()
    , before : Dict String (TOpt.Node TypeIds.MVarId)
    , count : Int
    , forNames : Int
    }


{-| The nodes of some modules, by `BodyHash.globalName`, before the passes and after them, and the classes of
their type variables.
-}
type alias DecodedBodies =
    { before : Dict String (TOpt.Node TypeIds.MVarId)
    , after : List ( TOpt.Global, TOpt.Node TypeIds.MVarId )
    , classes : Dict Int Vars.SuperType
    }


{-| What the program has of the modules that are not decoded when the solver starts.

  - `outside`: their definitions with a body, as `NotDecoded` has them.
  - `holders` and `freeLocals`: what `Env.lambdaHolders` and `Env.lambdaFreeLocals` have of their lambdas.
  - `decode`: as in `Bodies`.

-}
type alias Without =
    { outside : DMap.Dict String TOpt.Global (Stub.Shape TypeIds.MVarId)
    , holders : Dict Int String
    , freeLocals : Dict Int (List String)
    , decode : Dict String () -> DecodedBodies
    }


{-| For a program of which every body is there.
-}
nothingWithout : Without
nothingWithout =
    { outside = DMap.empty
    , holders = CoreDict.empty
    , freeLocals = CoreDict.empty
    , decode = \_ -> { before = CoreDict.empty, after = [], classes = CoreDict.empty }
    }


{-| The run's inputs and settings, kept in `S.env`. Most of them stay as they
were set up. `withGuard` changes `guard`, and `superStatic` gains the class of a
type variable that the state file's decoder makes.

`currentModule` is the entry module.
`globalIds` numbers the program's globals for the run (see
`Compiler.Monomorphize.Solver.GlobalIds`): the globals that have a node first,
in sorted order, so that a global's id is its index in `nodesById`, then the
globals that have only an annotation, also in sorted order. `annotationsById`
holds each global's annotation at its id, `Nothing` for a global with none.
Globals met later in the run are numbered in `S.globalIds`, which extends this
one and gives every global here the same id. A global numbered only later has
neither a node nor an annotation.

`superStatic` holds the type checker's constraints on type variables (`number`,
`comparable` and so on). A constraint that a work item's store learns is not
added to it: it is a fact of that spec and goes with the store.

`lambdaTotal`, `arrowTotal` and the `stamp*` counts are for the LSS report: they
describe the source lambdas and arrows that `AssignMVarIds` gave ids to.
`limits` holds the spec watchdog limits. `lambdaFreeLocals` holds, by each source
lambda's id (`srcLambdaKey`), the sorted local names its body uses without binding
them (`Compiler.IR.Typed.FreeLocals.lambdaTable`). It is no array, since the ids of
one module are as far apart as there are modules. It is empty with LSS off, and capture
signatures are built from it. `lambdaHolders` gives a source lambda a name
derived from the program's content (`FreeLocals.lambdaHolders`), which orders
members in a way that does not depend on their ids. `test` holds the checks and
probes of `Config.TestConfig`. `kernelAliasArities` holds the aliases of each
kernel that has any, each with the arity it declares. `guard` is `Nothing`
except in a check (`ReadGuard`).

-}
type alias Env =
    { globalIds : GlobalIds
    , nodesById : Array Slot
    , bodies : Bodies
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
    , lambdaFreeLocals : Dict Int (List String)
    , kernelAliasArities : Dict ( String, String, String ) (List ( String, Int ))
    , shuffleSeed : Int -- not 0 takes work items in another order, a test of order independence
    , test : Config.TestConfig
    , lambdaHolders : CoreDict.Dict Int String -- source lambda id -> its content-derived name
    , guard : Maybe ReadGuard
    }


{-| The whole state of a monomorphization run, threaded through every `Step`.

`store` and the fields after it belong to the current work item, and `resetItem`
replaces them. Most of the state above `store` outlives a work item; `resetItem`
resets some of it, as its docstring says.

`dirtySpecs` holds the scheduled specs whose stored type a later demand widened,
to be taken up again; `dirtyList` lists specs as they are marked, for the next
flush round, because a `BitSet` cannot be enumerated. A demand widens a stored
type only past a spec budget (`lss.maxSpecsPerGlobal`). `specCountByGlobal` is kept only with
LSS on, and neither it nor `scheduledByGlobal` counts the root specs.
`globalIds` numbers the globals the run has met, extending `env.globalIds` (see
`mintGlobalId`), and `specCountByGlobal`, `lssSignatures`, `lssInProgress` and
`MonoMemo.schemeMono` are indexed by those ids. An id says nothing about the
order of globals, so those tables are read and written by id and not listed.
`intern` is the hash-cons table for `MonoType`s: equal types interned in it
share one value. `currentGlobal` is the global whose spec is being translated.

`inFile` is for the specs that were taken from the state file and whose node nobody has asked for yet
(`Compiler.Monomorphize.Solver.SpecState.installReached`). Such a spec has `Nothing` in `nodes` and here the
number of its first closure, with which its node is read when it is asked for; every other spec has -1, and a
spec beyond the end of the array counts as one of those. So `Nothing` in `nodes` alone does not say that a
spec has no node: `hasNode` does.

`indexed` is for the specs of a state file that have their `SpecId` and no row in the registry yet (`Indexed`).
So `Nothing` in the registry's `reverseMapping` alone does not say that there is no such spec: `entryOf` does.

-}
type alias S =
    { -- Run-global
      worklist : List WorkItem
    , nodes : Array (Maybe Mono.MonoNode)
    , inFile : Array Int
    , scheduled : BitSet
    , dirtySpecs : BitSet
    , dirtyList : List Mono.SpecId
    , globalIds : GlobalIds
    , specCountByGlobal : Array (Maybe SpecTally) -- by global id
    , scheduledByGlobal : Kv Mono.Global Int -- how many specs of each global were scheduled, for the breadth watchdog
    , growth : Growth -- for the check of polymorphic recursion
    , registry : Mono.SpecializationRegistry
    , indexed : Indexed
    , ports : List Mono.PortRegistration
    , lambdaCounter : Int
    , kernelArgCounter : Int -- names the locals an over-applied kernel call's arguments are bound to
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
    , monoKeys : MonoKeys -- `disabledMonoKeys` when stable keys are not kept
    , staleLog : StaleLog -- for the checks of the work loop and the state file

    -- Per work item
    , store : IO.State
    , memo : Dict Int Vars.Variable -- MVarId (as an Int) -> Point
    , revMemo : Array (Maybe TypeIds.MVarId) -- indexed by Point; Nothing for a Point no MVarId minted
    , varEnv : CoreDict.Dict String Mono.MonoType -- local variable name -> its mono type
    , numberMulti : List NumberMultiEntry -- innermost first
    , localMulti : List NumberMultiEntry -- innermost first
    , derivedDestructors : CoreDict.Dict String (Can.Type TypeIds.MVarId) -- name bound by a destructor -> the destructor's type, while in scope (`closeBinding`)
    , localCanTypes : CoreDict.Dict String (Can.Type TypeIds.MVarId) -- let-bound name -> the type of its right-hand side, while in scope (`closeBinding`)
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
afterwards. A Point leaking across that swap names an unrelated Point of the
other store, and can end up in a signature, which is run-global. `lssRootAnn`
also holds a Point, but is carried across the swap unchanged.

`lssRootAnn` is the annotation of a definition whose body is a lambda, with the
Point it was loaded as, consumed by the translation of that root lambda.
`ecoResidualReads` and `ecoResidualKeyReads` record what each read-back that
produced an erased residual type read; one that has since been bound can mean
that the item must be translated again against the same store.
`loopParams` holds the parameter types of the innermost enclosing tail-recursive
function. `currentSpecId` is the spec being translated. `demandQualified` maps a
lambda key (`qualifiedRawKey`, or `rootTieKey`) to the member id the spec's
stored demand carries for it, for the μ-tie of `lambdaInstanceMemberId`.
`currentLocalInstance` is the instance tag of the code being translated, 0
outside any instance. `retranslating` names the let-bound function whose
instance is being re-translated, with its lambda id and arity. `arrowMemo` maps
an arrow's id to its lambda-set slot. `arrowOfSlot`, `zonkLog`, `qLog` and
`qSigRoot` are census logs, filled only when their census is on.
`pendingFailure` is the first failure `notePendingFailure` recorded in the item.
`openLets` serves the translation of a `let` whose value has an open type.
`extVars` holds the type variables that the item has loaded as the extension of a
record, and `enclosing` those of the types of the definitions that the code is inside, by
`mvarIdKey` (see `Translate.seedVariables`). `boundTypes` maps a let-bound number, and a
name bound by a destructuring whose type is open, to the type it is bound at, as `S.localCanTypes`
does a let-bound function. `closeBinding` ends an entry of either with its binding.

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
    , zonkLog : List Vars.Variable -- types read back from the current store, newest first
    , qLog : List QEntry -- newest first
    , qSigRoot : Maybe Vars.Variable -- the definition's root type, unified with the demand
    , pendingFailure : Maybe Failure
    , openLets : OpenLets
    , extVars : CoreDict.Dict Int TypeIds.MVarId
    , enclosing : CoreDict.Dict Int TypeIds.MVarId
    , boundTypes : CoreDict.Dict String (Can.Type TypeIds.MVarId)
    }


{-| What the translation of a `let`-bound value whose type its definition leaves open
(`Translate.translateOpenLet`) keeps, so that it does not repeat work that grows with the
nesting of such `let`s.

`inTrial` is `True` while a right-hand side is translated only to see its type. The open
`let`s inside it are then not given versions for their uses, and `skipped` says that there
was one. `givenUp` holds the `let`s of the item (`Translate.letKey`) with a use that fits no
version, which are not tried again.

-}
type alias OpenLets =
    { inTrial : Bool
    , skipped : Bool
    , givenUp : CoreDict.Dict String ()
    }


{-| An `ItemAux` with every field empty or unset, and instance tag 0.
-}
emptyItemAux : ItemAux
emptyItemAux =
    { lssRootAnn = Nothing, ecoResidualReads = [], ecoResidualKeyReads = [], loopParams = Nothing, currentSpecId = Nothing, demandQualified = CoreDict.empty, currentLocalInstance = 0, retranslating = Nothing, arrowMemo = CoreDict.empty, groundLoads = Kv.empty, arrowOfSlot = CoreDict.empty, zonkLog = [], qLog = [], qSigRoot = Nothing, pendingFailure = Nothing, openLets = { inTrial = False, skipped = False, givenUp = CoreDict.empty }, extVars = CoreDict.empty, enclosing = CoreDict.empty, boundTypes = CoreDict.empty }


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
    { inner | ecoResidualReads = outer.ecoResidualReads, ecoResidualKeyReads = outer.ecoResidualKeyReads, arrowMemo = outer.arrowMemo, groundLoads = outer.groundLoads, arrowOfSlot = outer.arrowOfSlot, zonkLog = outer.zonkLog, qLog = outer.qLog, qSigRoot = outer.qSigRoot, currentLocalInstance = outer.currentLocalInstance, retranslating = outer.retranslating, enclosing = outer.enclosing }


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

The same record serves both stacks of `S`. `numberMulti` is for a value whose
type involves `number`, and `localMulti` mainly for a let-bound function. While
the body of the `let` is translated, uses record the types they need
(`recordNumberInstance`, `recordLocalInstance`). `instances` is keyed by
that `MonoType`, lambda sets included, and is iterated in insertion order. The
first instance keeps the definition's name.

`rhsLam` is the lambda id and parameter count of the right-hand side when it is
a lambda; `rhsPap` is the global and supplied argument count when it is a
partial application. Both are `Nothing` on the `numberMulti` stack.
`pendingEnrich` is always empty on that stack.

`homeTag` is the instance tag (`ItemAux.currentLocalInstance`) of the code that
the `let` is in. The instances are translated there, so the member of an instance
is minted under a tag that `homeTag` gives, also for a use inside an instance
of another local function, where the current tag is another one. It is read only for an
entry on the `localMulti` stack that has a `rhsLam`; on the `numberMulti` stack, and in the
entry that `Translate.translateGroup` makes of a whole group, it is set and not used.

-}
type alias NumberMultiEntry =
    { defName : String
    , instances : Mono.SpecMap NumberInstance
    , rhsLam : Maybe ( TypeIds.SrcLambdaId, Int )
    , rhsPap : Maybe ( TOpt.Global, Int )
    , homeTag : Int
    , grouped : Bool -- one of several functions that call one another (`Translate.translateGroup`)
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

`UnifyMismatch` is a unification that had to succeed and failed. `EngineBug` is
a broken internal invariant. Inside a `Step` either one goes to `crashFailure`;
the driver in `Compiler.Monomorphize.Solver.Monomorphize` also returns some
`EngineBug`s as an `Err`.

`LimitExceeded` is a program that needs more or larger specs than the limits in
`Env.limits` allow, or whose polymorphic recursion keeps growing. It is not a
compiler fault, so it does not go through `crashFailure`: it is recorded in
`ItemAux.pendingFailure`, and the driver returns it as an `Err` once the current
item finishes.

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


{-| Returns a global's node, if it has one, to be read whole. A guard allows
that for the spec's own definition and what it links to. For what a translation
reads of another global's node see `ifaceOf`.
-}
nodeOf : TOpt.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOf g env =
    case env.guard of
        Nothing ->
            linkedNodeOf g env

        Just guard ->
            allowed guard (CoreDict.member (BodyHash.globalName g) guard.nodes) ("the whole node of " ++ BodyHash.globalName g) (linkedNodeOf g env)


{-| Returns what there is of a global, for a caller that reads no more of it, links
followed, than its interface: what kind of node it is, its declared arity, and
the kernel it is an alias of. `ReadSet.interfaceHash` hashes that interface.
-}
ifaceOf : TOpt.Global -> Env -> Maybe Slot
ifaceOf g env =
    case env.guard of
        Nothing ->
            slotOf g env

        Just guard ->
            allowed guard (CoreDict.member (BodyHash.globalName g) guard.globals) ("the interface of " ++ BodyHash.globalName g) (slotOf g env)


{-| Returns what there is of the global with id `id`, to be read no further than
`ifaceOf` allows.
-}
ifaceOfId : Int -> Env -> Maybe Slot
ifaceOfId id env =
    case env.guard of
        Nothing ->
            Array.get id env.nodesById

        Just guard ->
            allowed guard (knownId guard id env) ("the interface of global " ++ idText id env) (Array.get id env.nodesById)


{-| Returns a global's node without checking the guard. It is meant for the
target of a link whose own node was read through `nodeOf`,
whose fact covers the target too.
-}
linkedNodeOf : TOpt.Global -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
linkedNodeOf g env =
    wholeOf env (slotOf g env)


{-| Returns what there is of a global without checking the guard, for a caller that reads no more than its
interface, or only whether it has a node. It is meant for the target of a link too, as `linkedNodeOf` is.
-}
slotOf : TOpt.Global -> Env -> Maybe Slot
slotOf (TOpt.Global home name) env =
    case GlobalIds.idOf (Mono.Global home name) env.globalIds of
        Just id ->
            Array.get id env.nodesById

        Nothing ->
            Nothing


{-| The node of a definition, to be read whole. Where a step can need the body of a module that is not
decoded, it has it decoded first (`withBodyOf`), so that this finds it. It stops the compiler if it does not:
whatever would be taken for the node then would be wrong without a sign of it.
-}
wholeOf : Env -> Maybe Slot -> Maybe (TOpt.Node TypeIds.MVarId)
wholeOf _ slot =
    case slot of
        Just (There node) ->
            Just node

        Just (NotDecoded shape) ->
            crashFailure (EngineBug ("the body of a definition is read whose module is not decoded: " ++ shapeText shape))

        Nothing ->
            Nothing


shapeText : Stub.Shape TypeIds.MVarId -> String
shapeText shape =
    case shape of
        Stub.Group cycle ->
            "the group of " ++ String.join ", " cycle.members

        Stub.Body definition ->
            "one that names " ++ String.join ", " definition.names

        Stub.Whole _ ->
            "one that is whole"


{-| Returns, for a global whose module is not decoded, what decodes it and returns its nodes. It is for a caller that
cannot give the state back, and that has to keep the nodes itself: each call decodes the module again.
-}
bodiesNow : Env -> TOpt.Global -> Maybe (() -> List ( TOpt.Global, TOpt.Node TypeIds.MVarId ))
bodiesNow env ((TOpt.Global home _) as g) =
    case slotOf g env of
        Just (NotDecoded _) ->
            Just (\() -> (env.bodies.decode (CoreDict.singleton (ModuleName.toComparableCanonical home) ())).after)

        _ ->
            Nothing


{-| Counts modules that `bodiesNow` has decoded.
-}
decodedForNames : Int -> S -> S
decodedForNames n s =
    if n == 0 then
        s

    else
        let
            env : Env
            env =
                s.env

            bodies : Bodies
            bodies =
                env.bodies
        in
        { s | env = { env | bodies = { bodies | forNames = bodies.forNames + n } } }


{-| Makes sure that the module of a global is decoded, if its stub does not have the global whole, or has only
a link that leads to one that it does not have whole.
-}
withBodyOf : TOpt.Global -> S -> S
withBodyOf ((TOpt.Global home _) as g) s =
    case slotOf g s.env of
        Just (NotDecoded _) ->
            case withModules (CoreDict.singleton (ModuleName.toComparableCanonical home) ()) s of
                s1 ->
                    case slotOf g s1.env of
                        Just (There _) ->
                            s1

                        _ ->
                            crashFailure (EngineBug ("a module has no body for " ++ BodyHash.globalName g))

        Just (There (TOpt.Link target)) ->
            if target == g then
                s

            else
                withBodyOf target s

        _ ->
            s


{-| Makes sure that the module of a global is decoded, whatever its stub has of the global.
-}
withModuleOf : Mono.Global -> S -> S
withModuleOf global s =
    case global of
        Mono.Global home _ ->
            let
                name : String
                name =
                    ModuleName.toComparableCanonical home
            in
            if CoreDict.member name s.env.bodies.waiting then
                withModules (CoreDict.singleton name ()) s

            else
                s

        Mono.Accessor _ ->
            s


{-| Decodes modules and puts their nodes in the place of what the stubs have. Names are as `ModuleName.toComparableCanonical` gives them.
-}
withModules : Dict String () -> S -> S
withModules modules s =
    let
        env : Env
        env =
            s.env

        bodies : Bodies
        bodies =
            env.bodies

        decoded : DecodedBodies
        decoded =
            bodies.decode modules
    in
    { s
        | env =
            { env
                | nodesById =
                    List.foldl
                        (\( TOpt.Global home name, node ) acc ->
                            case GlobalIds.idOf (Mono.Global home name) env.globalIds of
                                Just id ->
                                    Array.set id (There node) acc

                                Nothing ->
                                    crashFailure (EngineBug ("withModules: a module that was decoded has the definition " ++ name ++ ", which its stub does not name"))
                        )
                        env.nodesById
                        decoded.after
                , superStatic = CoreDict.union decoded.classes env.superStatic
                , bodies = { bodies | waiting = CoreDict.diff bodies.waiting modules, before = CoreDict.union decoded.before bodies.before, count = bodies.count + CoreDict.size modules }
            }
    }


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


{-| The name of the global with id `id` as a guard has it.
-}
globalText : Int -> Env -> String
globalText id env =
    case GlobalIds.globalAt id env.globalIds of
        Just (Mono.Global home name) ->
            BodyHash.globalName (TOpt.Global home name)

        _ ->
            ""


{-| Renders the global with id `id` for a message, or the id itself when the
program's numbering does not have it.
-}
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
whole: signature inference does, of the unit it infers.
-}
nodeOfId : Int -> Env -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOfId id env =
    case env.guard of
        Nothing ->
            wholeOf env (Array.get id env.nodesById)

        Just guard ->
            allowed guard (CoreDict.member (globalText id env) guard.nodes) ("the whole node of " ++ idText id env) (wholeOf env (Array.get id env.nodesById))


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


{-| Crashes the compiler with the `renderFailure` message of `f`. Its result
type is free, so it can stand wherever a value or a `Step` is expected.

It is for `UnifyMismatch` and `EngineBug`. A `LimitExceeded` failure is recorded
with `notePendingFailure` instead, so that it reaches the user as an ordinary
error.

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


{-| Returns the member id for `key`, with the table and next free id to continue
with. A key already in the table gives its id with the table and `nextId`
unchanged, so a caller can tell a new key by the returned next id differing from
`nextId`. A new key is given `nextId`.

It takes the table and supply rather than `S` so that read-back code holding
them outside `S` can use it.

-}
internMemberKey : MemberKey -> LssMemberTable -> Int -> ( Int, LssMemberTable, Int )
internMemberKey key table nextId =
    case Kv.get key table.byKey of
        Just mid ->
            ( mid, table, nextId )

        Nothing ->
            ( nextId, insertMemberKey key nextId table, nextId + 1 )


{-| Returns the member id for `key`, interning it in `S.lssMemberTable` if it is
new. This records nothing about what the member stands for;
`standaloneMemberIdFor`, `kernelMemberIdFor` and `papMemberIdFor` add that.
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


{-| Returns the member key for a partial application of `global` with `argCount`
arguments supplied, `p|<global>|<argCount>`.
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

The id is not marked provisional, so grounding a set a second time leaves it as
it is. `typeKey` is expected to be the key of the annotation-widened arrow type
(`specWidenedKeyOf`), so that the lambda set of the arrow is not part of its own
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

The spec is not scheduled here: `scheduleReferenced` does that when a finished
node references it. A demand that comes to nothing, one of a discarded
translation pass or of a kernel that is called directly in the end, can
therefore leave a spec that is never translated.

The demand's open numbers are closed to `Int` before it is keyed and stored. The
key reads an open number as `Int` and `Prune` closes the stored type to `Int`
anyway, so the spec's ABI is the same either way. But a spec translated at an
open number and one translated at `Int` can demand different specs, so the
output would depend on which of the two demands came first.

With LSS off the registry is keyed on that type. With LSS on the key includes
the type's lambda sets, so that demands differing only in them get separate
specs. That holds until the global has `lss.maxSpecsPerGlobal` specs, when that
budget is above 0. Past it the lambda sets are widened in the key, and the
demand's own are joined into the stored type. When that widens the type of a
spec already scheduled, the spec is marked dirty (`enqueueSpecCommit`). A new
spec has the key of its annotation-widened type recorded
(`recordSpecWidenedKey`).

While specs of a state file are not filed (`Indexed`), a demand that finds no row in the registry asks
`reserved` whether the file has the spec. If it has, the spec is filed under the `SpecId` that it has there,
with the type of the demand, and counts as created now.

-}
enqueueSpec : Reserved -> Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
enqueueSpec reserved global demanded sIn =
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
        case enqueueSpecKeyed reserved global monoType s0 of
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
            -- the registry's next id advancing. Every arrow of the type is ⊤,
            -- and what is stored must not show the ⊤ code of the first demand.
            ( reg2, sw ) =
                if reg1.nextId > s0.registry.nextId then
                    let
                        stored : Mono.MonoType
                        stored =
                            Mono.widenSets monoType
                    in
                    ( Registry.updateRegistryType specId stored reg1, recordFilingType specId stored s0 )

                else
                    ( reg1, s0 )
        in
        -- `recordDemand` does nothing unless a check of the loop is on.
        enqueueSpecCommit specId reg2 False (recordDemand specId monoType sw)


{-| Finishes an enqueue of spec `specId`, given the registry `reg1` the probe
returned and whether the probe widened the spec's stored type.

For a spec not yet scheduled `reg1` is installed, and its translation will start
from the type stored there. A scheduled spec whose stored type was widened is
marked dirty (`markDirty`) rather than pushed again. Its translation may have
started from a narrower type, so its lambda sets could leave out values this
demand brings. The dirty specs are taken up again together after the worklist
drains, once per round instead of once per widening. For a scheduled spec whose
type did not change `s` is returned as
it is, since the probe changed nothing.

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
(`refs`, in the order in which it does, repeats included) and that are not scheduled yet.

A spec is translated because a root or a finished node needs it, not because a
translation asked for it on the way. Each newly scheduled spec is counted for
its global and checked against the spec watchdogs here, with the current item as
the spec that led to it, so a demand that comes to nothing cannot trip a limit
either. A trip is recorded with `notePendingFailure`.

They are pushed in the order of `refs`, so the last one is on top of the worklist, and
`scheduled` keeps a spec from being pushed twice. No result may depend on the order. It
follows the node, and not a number of the run such as a `SpecId`, so that a watchdog of
`Env.limits` names the same spec in each build of one program.

-}
scheduleReferenced : List Mono.SpecId -> S -> S
scheduleReferenced refs s0 =
    List.foldl scheduleSpec (recordEdges refs s0) refs


{-| Keeps the references of the current item's finished node in
`StaleLog.edgesOf`, as they stand, when `StaleLog.on` is set.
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


{-| Pushes one spec onto the worklist and checks it with `checkScheduledSpec`,
recording a failure as pending. A spec already scheduled is left alone. A spec of the state file
that is not filed is counted and checked by its global (`Indexed`).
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

            checked : Mono.Global -> Maybe Mono.MonoType -> S
            checked global monoType =
                case checkScheduledSpec global monoType s1 of
                    ( Just failure, s2 ) ->
                        notePendingFailure failure s2

                    ( Nothing, s2 ) ->
                        s2
        in
        case entryOf specId s1 of
            Filed global monoType ->
                checked global (Just monoType)

            NotFiled global ->
                checked global Nothing

            NoSpec ->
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


{-| Returns the `SpecId` for `global` at `monoType` with LSS on, as
`enqueueSpec` describes, creating the spec if it is new. The numbers of
`monoType` are already closed.

Under the budget, so always when there is none, a demand that hits an existing
spec is neither joined into it nor makes it dirty
(`Registry.getOrCreateSpecIdExact`): equal keys mean equal demanded types, up to
the ids of boxed variables and the provenance codes of ⊤s, so the demand brings
nothing that the type the spec was filed under did not. A join would be wrong as
well as idle: completing a spec rewrites its stored type, so a later demand at
the same key would look like growth, and the spec would be translated again from
a type that depends on the work order.

Past the budget the key is `monoType` with its lambda sets widened, and the
demand is counted in `widenedByBudget`. Demands with different lambda sets then
share a key, and the probe joins each into the spec's stored type
(`Registry.getOrCreateSpecIdKeyed`), so the result does depend on the work
order. A widened key does not match a spec created under the budget unless every
set in that spec's type was ⊤, so the first demand past the budget can still
create a new spec. Only creation counts against the budget.

-}
enqueueSpecKeyed : Reserved -> Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
enqueueSpecKeyed reserved global monoType sIn =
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
                probeExact reserved global monoType sPre

            else
                ( Registry.getOrCreateSpecIdKeyed global (Maybe.withDefault monoType maybeWidened) monoType sPre.registry
                , sPre
                )

        storedChanged =
            hit == Registry.HitChangedJoin

        s =
            bumpKeyedHit hit sProbe

        created =
            hit == Registry.CreatedNew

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


{-| Finds or creates the spec of a demand under the spec budget, as `Registry.getOrCreateSpecIdExact` does,
and looks among the specs of the state file that are not filed before it creates one (`Indexed`).

A spec found there gets its row under the `SpecId` that it has, and is noted in `Indexed.hits`. If the key
of the demand is that of a spec which is filed already, or of another global, the keys of the file are not
those of this compiler: a failure is recorded, which ends the loop.

-}
probeExact : Reserved -> Mono.Global -> Mono.MonoType -> S -> ( ( Mono.SpecId, Mono.SpecializationRegistry, Registry.KeyedHit ), S )
probeExact reserved global monoType s =
    if not (anyNotFiled s) then
        ( Registry.getOrCreateSpecIdExact global monoType s.registry, s )

    else
        case Mono.specKeyMapGet (Mono.SpecKey global monoType) s.registry.mapping of
            Just specId ->
                ( ( specId, s.registry, Registry.HitIdentical ), s )

            Nothing ->
                case reserved global monoType s of
                    ( Just specId, s1 ) ->
                        if notFiled specId s1 == Just global then
                            let
                                filed : Indexed
                                filed =
                                    filedNow specId s1.indexed
                            in
                            ( ( specId, rowAt specId global monoType s1.registry, Registry.CreatedNew )
                            , { s1 | indexed = { filed | hits = specId :: filed.hits } }
                            )

                        else
                            ( Registry.getOrCreateSpecIdExact global monoType s1.registry
                            , notePendingFailure (EngineBug "a demand has the filing key of another spec of the state file") s1
                            )

                    ( Nothing, s1 ) ->
                        ( Registry.getOrCreateSpecIdExact global monoType s1.registry, s1 )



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
read out before this.

Some state outside those fields is reset too. `kernelArgCounter`, which numbers
the `$ka<n>` locals, starts again at 0. `LssMemberTable.rootLamOf` is emptied, and so is
`firstMint`, except with a spec budget (`lss.maxSpecsPerGlobal`).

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

                -- With a spec budget a spec can be translated twice, and its second
                -- translation must mint the same members as its first.
                , firstMint =
                    if s.env.lss.maxSpecsPerGlobal > 0 then
                        table.firstMint

                    else
                        Kv.empty
            }
        , kernelArgCounter = 0
        , store = freshStore
        , memo = CoreDict.empty
        , revMemo = Array.empty
        , varEnv = CoreDict.empty
        , numberMulti = []
        , localMulti = []
        , derivedDestructors = CoreDict.empty
        , localCanTypes = CoreDict.empty
        , itemAux = emptyItemAux
    }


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
    case step { s0 | numberMulti = { defName = defName, instances = Mono.specMapEmpty, rhsLam = Nothing, rhsPap = Nothing, homeTag = s0.itemAux.currentLocalInstance, grouped = False, pendingEnrich = CoreDict.empty } :: s0.numberMulti } of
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


{-| Returns the name and type of the instance of the innermost `numberMulti`
entry for `name` at `monoType`, recording a new instance if there is none: the
first instance is named `name`, later ones `name$v1`, `name$v2` and so on. When
`name` has no entry, the result is `name` and `monoType`, and nothing is
recorded.
-}
recordNumberInstance : String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType ), S )
recordNumberInstance name monoType s =
    case recordNumberInstanceOrd name monoType s of
        ( ( freshName, instType, _ ), s1 ) ->
            ( ( freshName, instType ), s1 )


{-| Returns what `recordNumberInstance` does, with the instance's ordinal,
recording a new instance if there is none.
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
    case step { s0 | localMulti = { defName = defName, instances = Mono.specMapEmpty, rhsLam = rhsLam, rhsPap = rhsPap, homeTag = s0.itemAux.currentLocalInstance, grouped = False, pendingEnrich = CoreDict.empty } :: s0.localMulti } of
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


{-| Returns the name, type and ordinal of the instance of the innermost
`localMulti` entry for `name` at `monoType`, recording a new instance if there
is none: the first instance is named `name`, later ones `name$1`, `name$2` and
so on. When `name` has no entry, the result is `name`, the type and ordinal 0,
and nothing is recorded.

The type used and returned is `monoType` with ⊤ for the functions that uses pass
to the instance (`widenConsumed`), since later uses, and calls inside the
function itself, can pass others.

-}
recordLocalInstance : String -> Mono.MonoType -> S -> ( ( String, Mono.MonoType, Int ), S )
recordLocalInstance name monoType s =
    let
        -- The functions of a group are translated one after another, so none can see the lambda sets
        -- that another one passes.
        widened =
            if List.any (\e -> e.grouped && e.defName == name) s.localMulti then
                Mono.widenSets monoType

            else
                widenConsumed True monoType
    in
    recordMultiInstance .localMulti (\stk st -> { st | localMulti = stk }) "$" name widened s


{-| Returns a type with ⊤ in place of each `LSet` at an arrow whose
functions the value's users supply, those `LssInfer.sealProduced` calls
consumed. `produced` is the polarity of the type itself. Other annotations are
kept.

A reference is read when it is translated, and a caller of the value it becomes
may be translated later and pass a function that is not in the set yet: in
`List.map (\g -> g dec) [ o4 ]` the function comes before the list. The spec
would then be made for the functions seen so far only.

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


{-| Returns `inner`, the state at the end of a `let` or a destructuring, with the types that local
names were bound at (`derivedDestructors`, `localCanTypes` and `ItemAux.boundTypes`) put back as
they were in `outer`, the state before it.

A name means the binding it is in the scope of. In

    case shape of
        Box a b ->
            a

        Dot ->
            List.length (List.map (\\b -> b + 1) [ 1 ])

the `b` of the lambda has nothing to do with the `b` of the pattern. `scoped` does not do this,
because the right-hand side of a recursive definition can be translated after the body of its
`let`, and its uses of the name need the type too.

-}
closeBinding : S -> S -> S
closeBinding outer inner =
    let
        aux =
            inner.itemAux
    in
    { inner
        | derivedDestructors = outer.derivedDestructors
        , localCanTypes = outer.localCanTypes
        , itemAux = { aux | boundTypes = outer.itemAux.boundTypes }
    }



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
parts. For other types there is `consDeepS`.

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
(`Intern.hashConsDeep`). It is for a type rebuilt with the plain constructors,
whose parts would otherwise be copies of their own.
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


{-| Tells whether the node of a spec is in the state file and has not been read (`S.inFile`).
-}
isInFile : Mono.SpecId -> S -> Bool
isInFile specId s =
    case Array.get specId s.inFile of
        Just base ->
            base >= 0

        Nothing ->
            False


{-| Tells whether a spec has a node: one that the run has, or one that is in the state file and has not been
read (`S.inFile`).
-}
hasNode : Mono.SpecId -> S -> Bool
hasNode specId s =
    case Array.get specId s.nodes of
        Just (Just _) ->
            True

        _ ->
            isInFile specId s



-- ====== SPECS OF THE STATE FILE THAT ARE NOT FILED ======


{-| The specs of a state file as far as the run has not filed them in the registry
(`Compiler.Monomorphize.Solver.SpecState`). Such a spec has its `SpecId`, which the references of the file's
records name, and no row in the registry: its type is in the file, and is read when something asks for it.

`keys` leads from the filing key of every spec of the file to its `SpecId`, filed or not. `globals` has, by
`SpecId`, the global of each spec that is not filed, and `Nothing` for every other: a spec that is filed, and a
`SpecId` that is no spec of the file. `hits` are the specs that a demand filed when it found their key
(`enqueueSpec`), newest first: the type that the file has for each is still to be compared with the type of
the demand.

A spec that is not filed is not a spec that is not there. Whoever finds no row in the registry asks
`entryOf`.

-}
type alias Indexed =
    { keys : Dict ( Int, Int ) Mono.SpecId
    , globals : Array (Maybe Mono.Global)
    , hits : List Mono.SpecId
    }


{-| The `Indexed` of a run that has every spec in its registry.
-}
noneIndexed : Indexed
noneIndexed =
    { keys = CoreDict.empty, globals = Array.empty, hits = [] }


{-| Finds the spec of the state file that a demand for a global at a type means, by the filing key of the
demand, and returns its `SpecId` if the file has one. The key is made by
`Compiler.Monomorphize.Solver.MonoKeys.reservedFor`, which this module cannot name, so the caller of
`enqueueSpec` passes it.
-}
type alias Reserved =
    Mono.Global -> Mono.MonoType -> S -> ( Maybe Mono.SpecId, S )


{-| The `Reserved` that finds nothing, for a caller that files a spec which is no demand of a translation.
-}
noneReserved : Reserved
noneReserved _ _ s =
    ( Nothing, s )


{-| What the run has of a `SpecId`: a row in the registry, a spec of the state file that is not filed, of which
only the global is at hand, or nothing.
-}
type Entry
    = Filed Mono.Global Mono.MonoType
    | NotFiled Mono.Global
    | NoSpec


{-| Returns what the run has of a `SpecId`.
-}
entryOf : Mono.SpecId -> S -> Entry
entryOf specId s =
    case Registry.lookupSpecKey specId s.registry of
        Just ( global, monoType ) ->
            Filed global monoType

        Nothing ->
            case notFiled specId s of
                Just global ->
                    NotFiled global

                Nothing ->
                    NoSpec


{-| Returns the global of a spec of the state file that is not filed, and `Nothing` for any other `SpecId`.
-}
notFiled : Mono.SpecId -> S -> Maybe Mono.Global
notFiled specId s =
    Maybe.andThen identity (Array.get specId s.indexed.globals)


{-| Tells whether the run keeps the keys of a state file, which it does while a spec of the file may be
without its row in the registry (`indexSpec`).
-}
anyNotFiled : S -> Bool
anyNotFiled s =
    not (CoreDict.isEmpty s.indexed.keys)


{-| Tells the run the filing keys of the specs of a state file, filed or not, for the demands that find
no row in the registry (`enqueueSpec`).
-}
indexAll : Dict ( Int, Int ) Mono.SpecId -> S -> S
indexAll keys s =
    let
        indexed : Indexed
        indexed =
            s.indexed
    in
    { s | indexed = { indexed | keys = keys } }


{-| Returns the run once its loop has ended and `live` tells which specs the roots reach. No demand comes any more, so
the keys of the file go. A spec that is not filed and that no root reaches is no spec of the program, and counts as
none (`NoSpec`).
-}
loopEnded : BitSet -> S -> S
loopEnded live s =
    let
        ifLive : Mono.SpecId -> Maybe Mono.Global -> Maybe Mono.Global
        ifLive specId global =
            if BitSet.member specId live then
                global

            else
                Nothing
    in
    { s | indexed = { keys = CoreDict.empty, globals = Array.indexedMap ifLive s.indexed.globals, hits = [] } }


{-| Returns the run once every spec of the state file is filed. It keeps nothing of the file's keys.
-}
allFiled : S -> S
allFiled s =
    { s | indexed = noneIndexed }


{-| Gives the next `SpecId` to a spec of the state file of this global, without filing it.
-}
reserveSpec : Mono.Global -> S -> ( Mono.SpecId, S )
reserveSpec global s =
    let
        registry : Mono.SpecializationRegistry
        registry =
            s.registry

        specId : Mono.SpecId
        specId =
            registry.nextId

        indexed : Indexed
        indexed =
            s.indexed
    in
    ( specId
    , { s
        | registry = { registry | nextId = specId + 1, reverseMapping = Array.push Nothing registry.reverseMapping }
        , indexed = { indexed | globals = arraySetGrowing specId (Just global) indexed.globals }
      }
    )


{-| Files a spec of the state file that is not filed, under its own `SpecId`, at the type that the file has
for it. It does what `enqueueSpec` does for a new spec under the spec budget, and schedules nothing.

It is an error when the `SpecId` is not such a spec, and when the registry has the global at that type under
another `SpecId` already. The second means that two specs of the file are one here, or that a demand for the
spec did not find its key in the file.

-}
fileReserved : Mono.SpecId -> Mono.MonoType -> S -> Result String S
fileReserved specId stored s0 =
    let
        monoType : Mono.MonoType
        monoType =
            Mono.resolveNumberType (\_ -> False) stored
    in
    case notFiled specId s0 of
        Nothing ->
            Err "a spec of the state file was filed twice"

        Just global ->
            if Mono.specKeyMapGet (Mono.SpecKey global monoType) s0.registry.mapping /= Nothing then
                Err "two specs of the state file are one in this run"

            else
                let
                    ( gid, s ) =
                        mintGlobalId global s0

                    ( keyType, intern1 ) =
                        Intern.widenSets monoType s.intern

                    s1 : S
                    s1 =
                        withIntern intern1 s
                in
                Ok (newSpecNoted specId gid keyType (Mono.specKeyType monoType) { s1 | registry = rowAt specId global monoType s1.registry, indexed = filedNow specId s1.indexed })


{-| Returns the registry with the row of a spec that had its `SpecId` before (`reserveSpec`), as
`Registry.getOrCreateSpecIdExact` makes the row of a new spec.
-}
rowAt : Mono.SpecId -> Mono.Global -> Mono.MonoType -> Mono.SpecializationRegistry -> Mono.SpecializationRegistry
rowAt specId global monoType registry =
    { registry
        | mapping = Mono.specKeyMapInsert (Mono.SpecKey global monoType) specId registry.mapping
        , reverseMapping = Array.set specId (Just ( global, Mono.specKeyType monoType )) registry.reverseMapping
        , countByGlobal = Kv.update global (\v -> Just (Maybe.withDefault 0 v + 1)) registry.countByGlobal
    }


{-| Returns the `Indexed` in which a spec counts as filed.
-}
filedNow : Mono.SpecId -> Indexed -> Indexed
filedNow specId indexed =
    { indexed | globals = Array.set specId Nothing indexed.globals }


{-| Notes what the run keeps of a spec that was just created under the spec budget, beside its row in the
registry: it is counted for its global, whose number is `gid`, and the key of its annotation-widened type
`keyType` and the type it was filed under are recorded.
-}
newSpecNoted : Mono.SpecId -> Int -> Mono.MonoType -> Mono.MonoType -> S -> S
newSpecNoted specId gid keyType filing s =
    let
        tally : SpecTally
        tally =
            Maybe.withDefault emptySpecTally (Maybe.andThen identity (Array.get gid s.specCountByGlobal))
    in
    recordSpecWidenedKey specId
        (specWidenedKeyOf keyType)
        (recordFilingType specId
            filing
            { s | specCountByGlobal = arraySetGrowing gid (Just { count = tally.count + 1, ids = specId :: tally.ids }) s.specCountByGlobal }
        )


{-| Tells whether a spec of `global` may be scheduled as the `count`th of that global under the watchdog on the
number of a global's specs (`mono.limits.specBreadth`). It is what `withinSpecLimits` asks beside the size of
the type.
-}
withinBreadth : Int -> S -> Bool
withinBreadth count s =
    s.env.limits.specBreadth <= 0 || count <= s.env.limits.specBreadth



-- ====== MONOMORPHIZATION KEYS (names.monoKeys, NAME_002) ======


{-| The state from which `Compiler.Monomorphize.Solver.MonoKeys` computes
_stable keys_: names for specs, members and lambda families meant to hold no
number handed out during the run, so that they can be compared between builds.
It is kept in `S` so that it can be updated as work items finish.

`enabled` says whether it is kept up at all, and `parts` which of the optional
computations run (`Config.NamesConfig.monoKeysParts`). `holders` names each
source lambda by its holder (`FreeLocals.lambdaHolders`). `filing` holds, at
each `SpecId`, the type the registry filed the spec under when it was created
(`recordFilingType`). `keyOf` and `familyKeyOf` invert the member table, filled
from its logs. `memberKeys`, `familyKeys` and `specKeys` memoize the member,
family and filing keys (two-lane hashes); `keyTypes` and `nodeTypes` memoize the
hashes of hash-consed types, as spec keys and, for a type with no type variable,
exactly. `visiting` holds the members whose key is being computed. `memberOwner`
and `specOwner` map a key back to the first id that had it, to count collisions.
`records` holds each spec's record. `bodies` holds the definitions' body hashes
(no source position in them), and `bodyPositions` their position hashes, kept
only for the dump.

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


{-| One spec's stable record: its global's name, its filing key, the hash of its
node with the run's numbers replaced by stable keys, and the filing keys of the
specs its node references, sorted and without repeats.
-}
type alias MonoKeysRecord =
    { global : String
    , key : ( Int, Int )
    , hash : ( Int, Int )
    , refs : List ( Int, Int )
    }


{-| The counts that `Compiler.Monomorphize.Solver.MonoKeys` keeps: definitions,
members, specs and records keyed. `retranslated` counts records that replaced an
earlier one of the same spec, `collisions` different ids that got one key,
`fallbacks` ids that could not be written by a key, and `memberCycles` members
reached again while their own key was being computed.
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


{-| The `MonoKeys` of a run that keeps no stable keys: switched off, with every
table empty.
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


{-| Records `keyType` as the type spec `specId` was filed under at its creation,
while `MonoKeys.enabled` is set. The spec's filing key is made from its global
and this type.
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
