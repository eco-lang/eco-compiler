module Compiler.Monomorphize.Solver.Monomorphize exposing
    ( monomorphizeWithReportAssigned, monomorphizeWithKeys, monomorphizeShuffled, Dumps
    , Outcome, Staged(..), mapStaged, monomorphizeStaged, runStaged
    )

{-| The driver of the solver-based monomorphizer: it turns a typed optimized
program graph into a monomorphized one, in which a polymorphic definition has a
copy for each type it is needed at.

Monomorphization proceeds one work item at a time, as
`Compiler.Monomorphize.Solver.Engine` describes: a work item is one _spec_, a global at
one `MonoType`, named by a `SpecId` in the specialization registry.
This module creates the first specs, the _roots_: one for the entry point and one
for its flags init when it has one. It then drains the worklist, translating items
with the help of `Compiler.Monomorphize.Solver.Translate`. A translation demands other
specs. A demand files a spec in the registry if it is not there yet, and the spec
becomes a work item when a finished node refers to it.

The work is cut into stages (`Staged`), so that a caller can time them. After the
worklist is empty, the main ones are:

1.  The specs that no root reaches are dropped (`dropUnreachable`), and the part of
    each other spec is taken from its node (`Compiler.Monomorphize.Contribution`).
    Steps 2 to 5 rewrite nodes but decide nothing from them.
2.  The settle passes, described below, fill in lambda sets.
3.  Specs whose stored types have become one key are merged
    (`mergeConvergedSpecs`).
4.  The graph is assembled from the nodes, and `Prune.pruneUnreachableSpecs`
    closes the remaining number variables and computes the constructor shapes.
5.  With `names.stable` on, specs get their stable symbols (`MemberNames.nameSpecs`).

With `names.specState` on, the work loop can take specs from the state file of the
last build instead of translating them (`Compiler.Monomorphize.Solver.SpecState`),
and the run gives back a new file for the next one when it differs. When a loop that
uses the file fails, every spec is translated instead.


# Failures

Some failures do not come back through the `Result`. A construct the engine
cannot translate, or a unification that had to succeed and did not, crashes the
compiler through `Engine.crashFailure`. These among others are an `Err`:

  - There is no entry point of the given name.
  - A spec is over a limit of `Config.SpecLimits`. This is reported once an item
    that refers to it has finished.
  - An invariant of the drain is broken: too many flush rounds, too many saturation
    passes, or an accessor spec whose type is not a function of one record.
  - The state file fails its check under `names.specState = verify`.
  - With `names.monoKeys` on, the key of a lambda-set member contains itself.


# Translating again

Two loops translate again. A _saturation pass_ translates one item again
against the same store, when a read-back that gave an erased type variable
turns out to have been made before that variable was bound, later in the same
item; the next pass reads the binding. A _flush round_ starts when the
worklist is empty but some specs are _dirty_. That needs a spec budget
(`lss.maxSpecsPerGlobal`) or a fault injected by a test: past the budget, demands
that differ in their lambda sets share a spec, whose stored type is their join, and
a spec whose stored type has grown since its translation began can be translated again
with the joined type. Each loop has a cap, past which it fails with an `Err`.


# Settle passes

With lambda-set specialization (LSS) on, function types carry lambda sets (see
`Compiler.Monomorphize.Solver.Engine`). After the drain, the _settle passes_ rewrite
registry types, filling set variables (`LVar`) and ⊤ annotations. They run after the drain
because a union over the specs of a program is complete only when they have all
been translated; a union taken earlier could leave out a construction not yet
translated.

Their order matters. `settleVarCtorRows` reads the ⊤ annotations that
`settleCtorRows` then fills, and `settleVarSuccessors` runs a second time to extend
the sets that `settleVarLambda` writes. With LSS off every settle pass returns its
input. `Compiler.Monomorphize.Solver.SettleInputs` gathers facts that some of the passes
read, and defines the _position paths_ and _cells_ that their descriptions and the census
use.


# The census

A large part of the file is `renderLssReport`, which renders census counters as
text when `lss.report` is on. It reads the final state and the pruned graph and
changes neither.

@docs monomorphizeWithReportAssigned, monomorphizeWithKeys, monomorphizeShuffled, Dumps

-}

import Array exposing (Array)
import Bitwise
import Bytes exposing (Bytes)
import Compiler.Config as Config
import Compiler.Core.Id as Id
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Intern as Intern
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.ResolveAccessorValues as ResolveAccessorValues
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine exposing (Failure(..), S, WorkItem(..))
import Compiler.Monomorphize.Solver.FlowCheck as FlowCheck
import Compiler.Monomorphize.Solver.GlobalIds as GlobalIds
import Compiler.Monomorphize.Solver.KernelSetFacts as KernelSetFacts
import Compiler.Monomorphize.Solver.LoopCheck as LoopCheck
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SettleInputs as SettleInputs
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Solver.StaleCheck as StaleCheck
import Compiler.Monomorphize.Solver.Store as Store
import Compiler.Monomorphize.Solver.Translate as Translate
import Compiler.Monomorphize.Solver.Zonk as Zonk
import Compiler.Monomorphize.State as State
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.Type.State.IO as IO
import Compiler.Type.UnionFind as UF
import Data.BitSet as BitSet
import Data.Map as DMap
import Data.NonEmptyList as NE
import Dict
import Eco.Hash
import Hash
import Kv exposing (Kv)


{-| Returns the monomorphized graph of an id-assigned graph, entered from the
definition named `entryPointName` in the root module `assigned.entryHome`,
together with the LSS census text, which is `Just` exactly when `lss.report` is
on.

With `stableNames` (`names.stable`), every spec that survives pruning gets its
stable symbol (`Compiler.Monomorphize.Solver.MemberNames`), from its key before
pruning.

The entry point, and the flags init `assigned` carries when the entry is a
`Program` whose flags are eco/system's `Environment`, are seeded as specs at
their annotation types, in which a type variable becomes a boxed one. A `Program`
whose flags come from the host records their type, the first argument of the
entry's `Program` type, as the graph's `flagsType`.

The result is an `Err` when no definition has that name, or when the drain fails as
the module docstring describes.

-}
monomorphizeWithReportAssigned : Bool -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String )
monomorphizeWithReportAssigned stableNames lssConfig limits entryPointName globalTypeEnv assigned =
    monomorphizeWithKeys { stable = stableNames, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 0, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, cacheLimits = Config.defaultCacheLimits } lssConfig limits entryPointName globalTypeEnv assigned
        |> Result.map (\( graph, report, _ ) -> ( graph, report ))


{-| Does what `monomorphizeWithReportAssigned` does under the `names` settings, and
also returns the monomorphizer's own dumps (`Dumps`).

`stable` is as there. With `monoKeys`, the stable monomorphization keys of
`Compiler.Monomorphize.Solver.MonoKeys` are computed alongside the run and their
census (`mk...`) is added to the graph's `nameCensus`. The keys decide nothing in the
run, but a member key that contains itself makes the result an `Err`.

The state file is not used, whatever `specState` says.

-}
monomorphizeWithKeys : Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, Dumps )
monomorphizeWithKeys =
    monomorphizeShuffled Config.default.test


{-| Does what `monomorphizeWithKeys` does under the test settings
(`Config.TestConfig`), for tests only.

With `shuffleSolver`, a `shuffle` seed other than 0 makes the solver take its work
items in another order (`pickWork`). Its internal orders (member ids, SpecIds, which
demand creates a spec) can then differ from those of an ordinary run, which lets a test
see whether the output depends on them.

-}
monomorphizeShuffled : Config.TestConfig -> Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, Dumps )
monomorphizeShuffled test names lssConfig limits entryPointName globalTypeEnv assigned =
    runStaged (monomorphizeStaged SpecState.noInput test names lssConfig limits entryPointName globalTypeEnv assigned)


{-| The result of the monomorphizer: the graph, the LSS census text and the dumps,
or the message of a failure.
-}
type alias Outcome =
    Result String ( Mono.MonoGraph, Maybe String, Dumps )


{-| The monomorphizer cut into stages, so that a caller that can read a clock can
time each one.

A `Stage` is a label and the work of that stage, which returns the rest of the
run.

`Finished` holds the outcome, with no work left.

-}
type Staged
    = Stage String (() -> Staged)
    | Finished Outcome


{-| Runs every stage in turn.
-}
runStaged : Staged -> Outcome
runStaged staged =
    case staged of
        Stage _ work ->
            runStaged (work ())

        Finished outcome ->
            outcome


{-| Returns the stages with `f` applied to the outcome, in one more stage at the end,
labelled `test.shuffle`.
-}
mapStaged : (Outcome -> Outcome) -> Staged -> Staged
mapStaged f staged =
    case staged of
        Stage label work ->
            Stage label (\() -> mapStaged f (work ()))

        Finished outcome ->
            Stage "test.shuffle" (\() -> Finished (f outcome))


{-| Returns `monomorphizeShuffled` as stages, of which only the first, `setup`, is
there before any work is done.

Under `test.itemTimes` each work item of a loop without a state file is a stage of its
own, labelled `item` and the item's global. With `test.loopCheck` the stable
monomorphization keys are computed whatever `names` says.

`state` is the state file of the last build and what to do with it. The file to write
is in `Dumps.state`.

-}
monomorphizeStaged : SpecState.Input -> Config.TestConfig -> Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Staged
monomorphizeStaged state test names lssConfig limits entryPointName globalTypeEnv assigned =
    let
        -- The checks of the loop compare things in the stable form of the monomorphization keys.
        names1 : Config.NamesConfig
        names1 =
            if test.loopCheck /= 0 then
                { names | monoKeys = True, monoKeysParts = 7 }

            else
                names
    in
    Stage "setup" (\() -> stageSetup state test names1 lssConfig limits entryPointName globalTypeEnv assigned)


{-| What the stages after the setup need beside the solver state.

`initial` is the state before the seeds, for the checks of the work loop, and `loop`
what those checks have found so far (`test.loopCheck`). `state` is the state file of
the last build and what to do with it, `warm` that file once the loop has taken specs
from it, and `stateOut` the state file of this build.

-}
type alias StageCtx =
    { test : Config.TestConfig
    , names : Config.NamesConfig
    , lssConfig : Config.LssConfig
    , flags : EntryPrep.Flags
    , mainMonoType : Mono.MonoType
    , mainSpecId : Mono.SpecId
    , maybeFlagsSpecId : Maybe Mono.SpecId
    , roots : List Mono.SpecId
    , initial : S
    , loop : LoopCheck.Results
    , state : SpecState.Input
    , warm : Maybe SpecState.Warm
    , duplicateKeys : Int -- of the last build's state file, which is then not used
    , definitions : Maybe DefFacts.Settled
    , stateOut : SpecState.Output
    , parts : Array (Maybe Contribution.Part) -- of the live specs, once `stageParts` has run
    }


{-| Finds the entry point, builds the initial state, seeds the entry point and the
flags init as specs, and goes on to `stageSignatures`. Without an entry point the run
is finished with an `Err`.
-}
stageSetup : SpecState.Input -> Config.TestConfig -> Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Staged
stageSetup state test names lssConfig limits entryPointName globalTypeEnv assigned =
    let
        (TOpt.GlobalGraph nodesWithIds _ annotationsWithIds _) =
            assigned.graph

        flags =
            assigned.flags

        mvarState =
            assigned.mvarState
    in
    case EntryPrep.findEntryPointId assigned.entryHome entryPointName nodesWithIds of
        Nothing ->
            Finished (Err ("No " ++ entryPointName ++ " function found"))

        Just ( mainGlobal, mainType ) ->
            let
                mainHome : ModuleName.Canonical
                mainHome =
                    case mainGlobal of
                        TOpt.Global home _ ->
                            home

                s0 : S
                s0 =
                    if state.mode /= Config.CacheOff then
                        SpecState.keepFacts s0plain

                    else if names.monoKeys then
                        { s0plain | monoKeys = MonoKeys.init names nodesWithIds }

                    else
                        s0plain

                s0plain : S
                s0plain =
                    case initState lssConfig limits mainHome nodesWithIds annotationsWithIds globalTypeEnv mvarState of
                        sInit ->
                            let
                                env0 =
                                    sInit.env
                            in
                            { sInit
                                | env =
                                    { env0
                                        | shuffleSeed =
                                            if test.shuffleSolver then
                                                test.shuffle

                                            else
                                                0
                                        , test = test
                                    }
                                , staleLog = Engine.emptyStaleLog (test.staleCheck || test.loopCheck /= 0)
                            }

                mainMonoType : Mono.MonoType
                mainMonoType =
                    Zonk.canTypeToMono mainType

                -- Seeds bypass `Engine.enqueueSpec`, so their own spine is stamped here.
                ( mainSpecId, s1 ) =
                    case Translate.stampSelfSpine mainGlobal mainMonoType s0 of
                        ( stampedMain, s0b ) ->
                            seedSpec (toptToMonoGlobal mainGlobal) stampedMain s0b

                ( maybeFlagsSpecId, s2 ) =
                    seedFlagsInit flags s1

                roots =
                    case maybeFlagsSpecId of
                        Just flagsSpecId ->
                            [ mainSpecId, flagsSpecId ]

                        Nothing ->
                            [ mainSpecId ]
            in
            stageSignatures
                { test = test
                , names = names
                , lssConfig = lssConfig
                , flags = flags
                , mainMonoType = mainMonoType
                , mainSpecId = mainSpecId
                , maybeFlagsSpecId = maybeFlagsSpecId
                , roots = roots
                , initial = s0
                , loop = LoopCheck.emptyResults
                , state = state
                , warm = Nothing
                , duplicateKeys = 0
                , definitions = Nothing
                , stateOut = SpecState.noOutput
                , parts = Array.empty
                }
                s2


{-| Infers every signature before the work loop when the state file is in use, and
goes straight to the loop otherwise.

The loop would infer each signature when it first needs it. But the facts of the
file's records name signatures, and an inference reads the program, which is not a
read of the item that happens to need it first. The definitions file of the last build spares the modules
that no edit reached (`DefFacts`).

-}
stageSignatures : StageCtx -> S -> Staged
stageSignatures ctx s =
    if ctx.state.mode == Config.CacheOff then
        stageLoop ctx s

    else
        Stage "signature inference"
            (\() ->
                let
                    state : SpecState.Input
                    state =
                        ctx.state

                    -- Without the source, whose program before the pre-mono passes can then be collected.
                    ctx1 : StageCtx
                    ctx1 =
                        { ctx | state = { state | definitions = Nothing } }
                in
                case state.definitions of
                    Nothing ->
                        stageLoad ctx1 (MonoKeys.drainLogs (inferAllSignatures s))

                    Just source ->
                        if state.mode == Config.CacheVerify then
                            let
                                ( reused, _ ) =
                                    DefFacts.settle source s

                                ( computed, sComputed ) =
                                    DefFacts.settle { source | bytes = Nothing } s
                            in
                            case DefFacts.differences reused computed of
                                [] ->
                                    stageLoad { ctx1 | definitions = Just { computed | computed = reused.computed, changed = reused.changed } } sComputed

                                wrong ->
                                    Finished (Err ("names.specState verify: facts that differ from what was computed (MONO_044):\n" ++ String.join "\n" (List.take 20 wrong)))

                        else
                            case DefFacts.settle source s of
                                ( settled, sSettled ) ->
                                    stageLoad { ctx1 | definitions = Just settled } sSettled
            )


{-| Reads the state file of the last build when `names.specState` is on and there is
one, and goes on to the work loop. A file that cannot be used is ignored. Under
`verify` nothing is read here.
-}
stageLoad : StageCtx -> S -> Staged
stageLoad ctx s =
    case ( ctx.state.mode, ctx.state.bytes ) of
        ( Config.CacheOn, Just bytes ) ->
            Stage "state file: load"
                (\() ->
                    case loadStateFile (Maybe.map .table ctx.definitions) bytes s of
                        Ok ( warm, sLoaded ) ->
                            stageWarmLoop ctx s warm sLoaded

                        Err refusal ->
                            stageLoop { ctx | duplicateKeys = duplicateKeysOf refusal } s
                )

        _ ->
            stageLoop ctx s


{-| Reads the bytes of a state file into the run (`SpecState.load`).
-}
loadStateFile : Maybe ReadSet.Table -> Bytes -> S -> Result SpecState.Refusal ( SpecState.Warm, S )
loadStateFile facts bytes s =
    SpecState.parse bytes
        |> Result.fromMaybe SpecState.Unreadable
        |> Result.andThen (\file -> SpecState.load facts file s)


{-| Returns the number of duplicate filing keys for which a state file was refused,
or 0 when it was refused for another reason.
-}
duplicateKeysOf : SpecState.Refusal -> Int
duplicateKeysOf refusal =
    case refusal of
        SpecState.DuplicateKeys n ->
            n

        SpecState.Unreadable ->
            0

        SpecState.OtherEntry ->
            0


{-| Runs the work loop with the records of the state file. When one of them cannot be
read, or the loop fails, the build goes on from `sCold`, the state before the
file was read, and translates everything, so that a file cannot make the loop
fail or change its message.
-}
stageWarmLoop : StageCtx -> S -> SpecState.Warm -> S -> Staged
stageWarmLoop ctx sCold warm sLoaded =
    Stage "work loop"
        (\() ->
            case drain (Just warm) sLoaded of
                Err _ ->
                    stageLoop ctx sCold

                Ok sDrained ->
                    stageReachable { ctx | warm = Just warm } sDrained
        )


{-| Runs the work loop without a state file. It is one stage, or under
`test.itemTimes` one stage for each step of the drain (`drainStep`).
-}
stageLoop : StageCtx -> S -> Staged
stageLoop ctx s =
    if ctx.test.itemTimes then
        case s.worklist of
            [] ->
                Stage "work loop: flush" (\() -> stageLoopNext ctx (drainStep Nothing s))

            (SpecializeGlobal specId) :: _ ->
                Stage (itemLabel specId s) (\() -> stageLoopNext ctx (drainStep Nothing s))

    else
        Stage "work loop"
            (\() ->
                case drain Nothing s of
                    Err failure ->
                        Finished (Err (Engine.renderFailure failure))

                    Ok sDrained ->
                        stageReachable ctx sDrained
            )


{-| Goes on after one step of the drain: to the next step, to the reachable specs, or
to a finished run with the message of the failure.
-}
stageLoopNext : StageCtx -> DrainStep -> Staged
stageLoopNext ctx step =
    case step of
        DrainMore s ->
            stageLoop ctx s

        DrainDone sDrained ->
            stageReachable ctx sDrained

        DrainFailed failure ->
            Finished (Err (Engine.renderFailure failure))


{-| Returns the label of a work item under `test.itemTimes`. Under
`test.shuffleSolver` another item than the first may be taken, and the label is then
wrong.
-}
itemLabel : Mono.SpecId -> S -> String
itemLabel specId s =
    case Registry.lookupSpecKey specId s.registry of
        Just ( Mono.Global (ModuleName.Canonical _ moduleName) name, _ ) ->
            "item " ++ moduleName ++ "." ++ name

        Just ( Mono.Accessor field, _ ) ->
            "item ." ++ field

        Nothing ->
            "item ?"


{-| Finds the specs the roots reach and drops the others from the state. With
`test.pruneDead` it also drops from the member table the members that no reachable
spec mentions, directly or through other members (`StaleCheck.pruneDeadMembers`).

Under `test.itemTimes` it then infers every signature again from the initial state, as
a stage to be timed, and makes no state file.

-}
stageReachable : StageCtx -> S -> Staged
stageReachable ctx sDrained =
    Stage "reachable specs"
        (\() ->
            let
                live =
                    reachableSpecs ctx.roots sDrained

                -- The specs no root reaches are dropped before the settle passes, so that
                -- a spec only a discarded translation demanded (`specializeNodeSaturating`,
                -- kernel devirtualization) feeds no settle and no merge.
                sLive =
                    if ctx.test.pruneDead then
                        StaleCheck.pruneDeadMembers live (dropUnreachable live sDrained)

                    else
                        dropUnreachable live sDrained
            in
            stageParts ctx live sDrained sLive
        )


{-| Takes the part of each live spec's node (`Compiler.Monomorphize.Contribution`).
The settle passes, the merge, the graph's tables and the constructor shapes are
decided from the parts, the registry and the member table, and read no node.
-}
stageParts : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageParts ctx0 live sDrained sLive =
    Stage "contributions"
        (\() ->
            let
                ctx : StageCtx
                ctx =
                    { ctx0 | parts = Contribution.ofNodes sLive.nodes }
            in
            if ctx.test.itemTimes then
                -- The loop infers a signature when it first needs it, inside a work item.
                Stage "signature inference (again, from nothing)"
                    (\() ->
                        -- The test is always false; it keeps the inference from being dropped as unused.
                        if (inferAllSignatures ctx.initial).nextMemberId < 0 then
                            Finished (Err "signature inference: negative member id")

                        else
                            stageLoopChecks ctx live sDrained sLive
                    )

            else
                stageState ctx live sDrained sLive
        )


{-| Makes the state file of this build from the drained state, before the settle
passes change it. When the file would be the same as the one the loop took its specs
from, there is no file to write. With `names.specState` off it goes straight on.
-}
stageState : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageState ctx live sDrained sLive =
    if ctx.state.mode == Config.CacheOff then
        stageLoopChecks ctx live sDrained sLive

    else
        Stage "state file: write"
            (\() ->
                let
                    s : S
                    s =
                        MonoKeys.drainLogs sDrained

                    liveIds : List Mono.SpecId
                    liveIds =
                        List.filter (\sid -> BitSet.member sid live) (List.range 0 (Array.length s.nodes - 1))
                in
                if ctx.state.mode == Config.CacheVerify then
                    stageStateVerify ctx live liveIds s sDrained sLive

                else
                    let
                        loaded : List ( String, Int )
                        loaded =
                            case ctx.warm of
                                Just warm ->
                                    [ ( "records", warm.counts.bodies )
                                    , ( "badStatic", warm.counts.badStatic )
                                    , ( "badLogged", warm.counts.badLogged )
                                    , ( "badNames", warm.counts.badNames )
                                    ]

                                Nothing ->
                                    [ ( "records", 0 ), ( "duplicateKeys", ctx.duplicateKeys ) ]

                        ( definitions, definitionCounts ) =
                            definitionsOut ctx s

                        same : Bool
                        same =
                            case ctx.warm of
                                Just warm ->
                                    SpecState.unchanged warm liveIds

                                Nothing ->
                                    False
                    in
                    if same then
                        stageLoopChecks { ctx | stateOut = { bytes = Nothing, definitions = definitions, computed = computedModules ctx, counts = loaded ++ [ ( "live", List.length liveIds ), ( "taken", List.length liveIds ) ] ++ definitionCounts } } live sDrained sLive

                    else
                        let
                            written : SpecState.Written
                            written =
                                SpecState.write (Maybe.map .table ctx.definitions) ctx.warm liveIds s

                            bytes : Bytes
                            bytes =
                                SpecState.encode written.file
                        in
                        stageLoopChecks
                            { ctx
                                | stateOut =
                                    { bytes = Just bytes
                                    , definitions = definitions
                                    , computed = computedModules ctx
                                    , counts = loaded ++ [ ( "live", List.length liveIds ), ( "taken", written.taken ) ] ++ fileCounts written bytes ++ definitionCounts
                                    }
                            }
                            live
                            sDrained
                            sLive
            )


{-| The definitions file, if it is another than the last build's, and its counts.
-}
definitionsOut : StageCtx -> S -> ( Maybe Bytes, List ( String, Int ) )
definitionsOut ctx s =
    case ctx.definitions of
        Nothing ->
            ( Nothing, [] )

        Just settled ->
            let
                bytes : Maybe Bytes
                bytes =
                    if settled.changed then
                        Just (DefFacts.encode settled s)

                    else
                        Nothing
            in
            ( bytes
            , [ ( "modules", List.length settled.modules )
              , ( "computed", List.length settled.computed )
              , ( "definitionBytes", Maybe.withDefault 0 (Maybe.map Bytes.width bytes) )
              ]
            )


computedModules : StageCtx -> List String
computedModules ctx =
    Maybe.withDefault [] (Maybe.map .computed ctx.definitions)


{-| Returns the counts that describe a state file: its sections, how many of them
were copied from the last build's file, the specs, rows and strings of all
sections, and its bytes.
-}
fileCounts : SpecState.Written -> Bytes -> List ( String, Int )
fileCounts written bytes =
    let
        total : (SpecState.Part -> Int) -> Int
        total f =
            List.foldl (\part n -> f part + n) 0 written.parts
    in
    [ ( "sections", List.length written.parts )
    , ( "copied", List.length (List.filter (\part -> part.made == Nothing) written.parts) )
    , ( "specs", total .specs )
    , ( "rows", total .rows )
    , ( "strings", total .strings )
    , ( "bytes", Bytes.width bytes )
    ]


{-| Checks the state file under `names.specState = verify`, where the loop
translated everything: compares the last build's file, if there is one that can be
read, with what the loop made (`SpecState.verify`), and reads this build's file back
(`SpecState.readBack`).

The run is finished with an `Err` when a record of the old file holds and is not what
was made, when a build in `on` mode would keep the old file or copy a section of it
and the bytes are not those made here, or when the new file does not read back as it
was written. An old record that no longer holds is only counted.

-}
stageStateVerify : StageCtx -> BitSet.BitSet -> List Mono.SpecId -> S -> S -> S -> Staged
stageStateVerify ctx live liveIds s sDrained sLive =
    let
        written : SpecState.Written
        written =
            SpecState.write Nothing Nothing liveIds s

        bytes : Bytes
        bytes =
            SpecState.encode written.file

        ( definitions, definitionCounts ) =
            definitionsOut ctx s

        loaded : Result SpecState.Refusal ( SpecState.Warm, S )
        loaded =
            ctx.state.bytes
                |> Result.fromMaybe SpecState.Unreadable
                |> Result.andThen (\oldBytes -> loadStateFile Nothing oldBytes s)

        old : Maybe SpecState.Verdict
        old =
            Result.toMaybe loaded
                |> Maybe.map (\( warm, sLoaded ) -> SpecState.verify warm sLoaded liveIds written)

        -- Compared by hash: `==` on `Bytes` is always true on JavaScript.
        staleFile : List String
        staleFile =
            case ( loaded, ctx.state.bytes ) of
                ( Ok ( warm, _ ), Just oldBytes ) ->
                    if SpecState.unchanged warm liveIds && Eco.Hash.bytes128 oldBytes /= Eco.Hash.bytes128 bytes then
                        [ "the file: a build would leave it as it is, but one from nothing writes other bytes" ]

                    else
                        []

                _ ->
                    []
    in
    Stage "state file: read back"
        (\() ->
            let
                back : Maybe SpecState.ReadBack
                back =
                    SpecState.parse bytes |> Maybe.map (\file -> SpecState.readBack written file s)

                wrong : List String
                wrong =
                    staleFile
                        ++ Maybe.withDefault [] (Maybe.map .examples old)
                        ++ Maybe.withDefault [ "the file cannot be parsed" ] (Maybe.map .examples back)

                oldCounts : List ( String, Int )
                oldCounts =
                    case old of
                        Just v ->
                            [ ( "kept", v.kept ), ( "wrong", v.wrong ), ( "changed", v.changed ), ( "idle", v.idle ), ( "fresh", v.fresh ), ( "gone", v.gone ), ( "sameSections", v.sameSections ), ( "staleSections", v.staleSections ) ]

                        Nothing ->
                            case loaded of
                                Err refusal ->
                                    [ ( "duplicateKeys", duplicateKeysOf refusal ) ]

                                Ok _ ->
                                    []

                backCounts : List ( String, Int )
                backCounts =
                    case back of
                        Just r ->
                            [ ( "exact", r.exact ), ( "withVars", r.withVars ), ( "differ", r.differ ), ( "unread", r.unread ), ( "nodeBytes", r.nodeBytes ) ]

                        Nothing ->
                            []
            in
            if List.isEmpty wrong then
                stageLoopChecks
                    { ctx | stateOut = { bytes = Just bytes, definitions = definitions, computed = computedModules ctx, counts = [ ( "live", List.length liveIds ) ] ++ oldCounts ++ backCounts ++ fileCounts written bytes ++ definitionCounts } }
                    live
                    sDrained
                    sLive

            else
                Finished (Err ("names.specState verify: records that differ from what was translated (MONO_043):\n" ++ String.join "\n" wrong))
        )


{-| Runs the first check of the work loop, of the demand edges, when bit 1 of
`test.loopCheck` is set. The stages of the other checks follow, and then the settle
passes.
-}
stageLoopChecks : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageLoopChecks ctx live sDrained sLive =
    if LoopCheck.bit 1 ctx.test.loopCheck then
        Stage "loop check: edges"
            (\() ->
                stageAlone { ctx | loop = LoopCheck.edges ctx.roots live sDrained ctx.loop } live sDrained sLive
            )

    else
        stageAlone ctx live sDrained sLive


{-| Translates every spec, or a sample of them, again on its own
(`LoopCheck.alone`), when bit 2 or bit 16 of `test.loopCheck` is set.
-}
stageAlone : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageAlone ctx live sDrained sLive =
    if LoopCheck.bit 18 ctx.test.loopCheck then
        Stage "loop check: translated alone"
            (\() ->
                stageContributions { ctx | loop = LoopCheck.alone (translator ctx sDrained) (freshState ctx) sDrained ctx.loop }
                    live
                    sDrained
                    sLive
            )

    else
        stageContributions ctx live sDrained sLive


{-| Returns what `LoopCheck.alone` needs. With bit 16 of `test.loopCheck` its
translations are guarded: they may read only what the read set of the spec names.
-}
translator : StageCtx -> S -> LoopCheck.Translator
translator ctx sDrained =
    { seed = seedSpec
    , process = processItem
    , sample = ctx.test.loopSample
    , guard =
        if LoopCheck.bit 16 ctx.test.loopCheck then
            Just (ReadSet.guardFor (Id.toComparable ctx.initial.nextMVarId) sDrained)

        else
            Nothing
    }


{-| Rebuilds from the part of each spec the tables that the steps after the loop
read, and compares them (`LoopCheck.contributions`), when bit 4 of `test.loopCheck` is
set.
-}
stageContributions : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageContributions ctx live sDrained sLive =
    if LoopCheck.bit 4 ctx.test.loopCheck then
        Stage "loop check: contributions"
            (\() ->
                stageReadSets { ctx | loop = LoopCheck.contributions ctx.test.loopSample live (freshState ctx) sDrained sLive ctx.loop }
                    live
                    sDrained
                    sLive
            )

    else
        stageReadSets ctx live sDrained sLive


{-| Returns the state of a run that has translated nothing: before the seeds, with
every signature inferred.
-}
freshState : StageCtx -> S
freshState ctx =
    MonoKeys.drainLogs (inferAllSignatures ctx.initial)


{-| Adds the read sets of the specs (`ReadSet.rows`) to the rows of the checks, when
bit 8 of `test.loopCheck` is set.
-}
stageReadSets : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageReadSets ctx live sDrained sLive =
    if LoopCheck.bit 16 ctx.test.loopCheck && ctx.lssConfig.enabled then
        Stage "loop check: signature reads"
            (\() ->
                case DefFacts.guards (Id.toComparable ctx.initial.nextMVarId) (freshState ctx) of
                    [] ->
                        stageReadSetRows ctx live sDrained sLive

                    wrong ->
                        Finished (Err ("loop check: signatures that another inference changes: " ++ String.join ", " (List.take 20 wrong)))
            )

    else
        stageReadSetRows ctx live sDrained sLive


stageReadSetRows : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageReadSetRows ctx live sDrained sLive =
    if LoopCheck.bit 8 ctx.test.loopCheck then
        Stage "loop check: read sets"
            (\() ->
                stageFlows
                    { ctx | loop = LoopCheck.addRows (ReadSet.rows (MonoKeys.drainLogs (inferAllSignatures (Engine.resetItem sDrained)))) ctx.loop }
                    live
                    sDrained
                    sLive
            )

    else
        stageFlows ctx live sDrained sLive


{-| Checks the lambda sets of the reachable specs against the flows between them
(`FlowCheck.check`), when bit 32 of `test.loopCheck` is set.
-}
stageFlows : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageFlows ctx live sDrained sLive =
    if LoopCheck.bit 32 ctx.test.loopCheck then
        Stage "loop check: flows"
            (\() ->
                let
                    found : FlowCheck.Counts
                    found =
                        FlowCheck.check sLive
                in
                stageHidden
                    { ctx
                        | loop =
                            ctx.loop
                                |> LoopCheck.addCounts
                                    [ ( "lcFlows", found.flows ), ( "lcFlowBad", found.bad ), ( "lcFlowUnknown", found.unknown ), ( "lcFlowSkipped", found.skipped ) ]
                                |> LoopCheck.addRows found.rows
                    }
                    live
                    sDrained
                    sLive
            )

    else
        stageHidden ctx live sDrained sLive


{-| Runs the steps from the settle passes to the naming with the nodes of some specs
taken away, and compares what they decide with what they decide from all nodes
(`LoopCheck.hidden`), when bit 64 of `test.loopCheck` is set. A step that read a node,
not its part, would decide something else or fail. A settle pass can read a node and
change no type for it, so what the passes count is compared too
(`LoopCheck.hiddenCounts`).
-}
stageHidden : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageHidden ctx live sDrained sLive =
    if LoopCheck.bit 64 ctx.test.loopCheck then
        Stage "loop check: hidden nodes"
            (\() ->
                let
                    test : Config.TestConfig
                    test =
                        ctx.test

                    names : Config.NamesConfig
                    names =
                        ctx.names

                    lssConfig : Config.LssConfig
                    lssConfig =
                        ctx.lssConfig

                    plain : StageCtx
                    plain =
                        { ctx
                            | test = { test | loopCheck = 0, loopDump = "", staleCheck = False }
                            , names = { names | monoKeys = False, dump = "" }
                            , lssConfig = { lssConfig | report = False }
                        }

                    only : (Mono.SpecId -> Bool) -> S
                    only kept =
                        { sLive
                            | nodes =
                                Array.indexedMap
                                    (\sid entry ->
                                        if kept sid then
                                            entry

                                        else
                                            Nothing
                                    )
                                    sLive.nodes
                        }

                    withNodes : (Mono.SpecId -> Bool) -> Outcome
                    withNodes kept =
                        runStaged (stageSettle plain live sDrained (only kept))

                    -- The passes count only with `lss.report` on.
                    counting : S -> S
                    counting s =
                        let
                            env : Engine.Env
                            env =
                                s.env

                            lss : Config.LssConfig
                            lss =
                                env.lss
                        in
                        { s | env = { env | lss = { lss | report = True } } }

                    settled : (Mono.SpecId -> Bool) -> S
                    settled kept =
                        List.foldl (\( _, pass ) s -> runSettle ctx.parts sDrained.env.lambdaHolders pass s) (counting (only kept)) settlePasses

                    third : Int -> Mono.SpecId -> Bool
                    third n sid =
                        modBy 3 sid == n
                in
                case ( withNodes (always True), withNodes (third 0), withNodes (third 1) ) of
                    ( Ok ( whole, _, _ ), Ok ( some, _, _ ), Ok ( others, _, _ ) ) ->
                        stageSettle
                            { ctx
                                | loop =
                                    ctx.loop
                                        |> LoopCheck.hidden (third 0) whole some
                                        |> LoopCheck.hidden (third 1) whole others
                                        |> LoopCheck.hiddenCounts (settled (always True)) (settled (third 0))
                            }
                            live
                            sDrained
                            sLive

                    ( Err msg, _, _ ) ->
                        Finished (Err msg)

                    ( _, Err msg, _ ) ->
                        Finished (Err ("loop check: hidden nodes: " ++ msg))

                    ( _, _, Err msg ) ->
                        Finished (Err ("loop check: hidden nodes: " ++ msg))
            )

    else
        stageSettle ctx live sDrained sLive


{-| Returns the state with the signature of every global that has a node inferred, or
unchanged with LSS off.
-}
inferAllSignatures : S -> S
inferAllSignatures s =
    if s.env.lss.enabled then
        List.foldl (\g acc -> Tuple.second (LssInfer.signatureFor g acc)) s (Engine.nodeGlobals s.env)

    else
        s


{-| Runs the settle passes. Their order matters; see the module docstring.

They are a list, not calls of a local function that takes the next stage, because a
partial application of such a function passed to itself gets the wrong lambda set.

-}
stageSettle : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageSettle ctx live sDrained sLive =
    stageSettleGo ctx live sDrained settlePasses sLive


{-| The settle passes.

`SettleVarCtorRows` is `settleVarCtorRows`, which fills set variables in constructor
rows.

`SettleCtorRows` is `settleCtorRows`, which fills ⊤ annotations in constructor rows.

`SettleVarSuccessors` is `settleVarSuccessors`, which fills the results of partially
applied members.

`SettleVarLambda` is `settleVarLambda`, which fills in the results of closures.

-}
type SettlePass
    = SettleVarCtorRows
    | SettleCtorRows
    | SettleVarSuccessors
    | SettleVarLambda


{-| The settle passes in the order they run, each with the label of its stage.
-}
settlePasses : List ( String, SettlePass )
settlePasses =
    [ ( "settle: set variables in constructor rows", SettleVarCtorRows )
    , ( "settle: constructor rows", SettleCtorRows )
    , ( "settle: successors, first", SettleVarSuccessors )
    , ( "settle: closure results", SettleVarLambda )
    , ( "settle: successors, second", SettleVarSuccessors )
    ]


{-| Runs `passes` in turn, each a stage under its label, and goes on to `stageMerge`.
-}
stageSettleGo : StageCtx -> BitSet.BitSet -> S -> List ( String, SettlePass ) -> S -> Staged
stageSettleGo ctx live sDrained passes s =
    case passes of
        [] ->
            stageMerge ctx live sDrained s

        ( label, pass ) :: rest ->
            Stage label (\() -> stageSettleGo ctx live sDrained rest (runSettle ctx.parts sDrained.env.lambdaHolders pass s))


{-| Returns the state after one settle pass. `parts` are the parts of the live specs
and `holders` the names of the source lambdas (`FreeLocals.lambdaHolders`).
-}
runSettle : Array (Maybe Contribution.Part) -> Dict.Dict Int String -> SettlePass -> S -> S
runSettle parts holders pass s =
    case pass of
        SettleVarCtorRows ->
            settleVarCtorRows s

        SettleCtorRows ->
            settleCtorRows holders s

        SettleVarSuccessors ->
            settleVarSuccessors s

        SettleVarLambda ->
            settleVarLambda parts s


{-| Merges the specs that have become the same. With bit 4 of `test.loopCheck` the
inputs of the merge are checked first (`LoopCheck.mergeInputs`).
-}
stageMerge : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageMerge ctx live sDrained sSettled =
    if LoopCheck.bit 4 ctx.test.loopCheck then
        Stage "loop check: merge inputs"
            (\() ->
                let
                    ( remap, _ ) =
                        canonicalMergeRemap sDrained.env.lambdaHolders sSettled
                in
                stageMergeNow { ctx | loop = LoopCheck.mergeInputs sDrained.env.lambdaHolders remap sSettled ctx.loop } live sDrained sSettled
            )

    else
        stageMergeNow ctx live sDrained sSettled


{-| Merges the specs that have become the same (`mergeConvergedSpecs`), without the
check `stageMerge` can make.
-}
stageMergeNow : StageCtx -> BitSet.BitSet -> S -> S -> Staged
stageMergeNow ctx live sDrained sSettled =
    Stage "merge"
        (\() ->
            let
                ( remap, sFinal ) =
                    mergeConvergedSpecs sDrained.env.lambdaHolders sSettled

                keptFor : Mono.SpecId -> Mono.SpecId
                keptFor specId =
                    Maybe.withDefault specId (Dict.get specId remap)

                mergePart : Mono.SpecId -> Maybe Contribution.Part -> Maybe Contribution.Part
                mergePart specId part =
                    if Dict.member specId remap then
                        Nothing

                    else
                        Maybe.map (Contribution.mapRefs keptFor) part
            in
            stageAssemble
                (if Dict.isEmpty remap then
                    ctx

                 else
                    { ctx | parts = Array.indexedMap mergePart ctx.parts }
                )
                live
                sDrained
                ( keptFor ctx.mainSpecId, Maybe.map keptFor ctx.maybeFlagsSpecId )
                sFinal
        )


{-| Assembles the graph and prunes it, in two stages. The graph has a `flagsType` only
when the program's flags come from the host.
-}
stageAssemble : StageCtx -> BitSet.BitSet -> S -> ( Mono.SpecId, Maybe Mono.SpecId ) -> S -> Staged
stageAssemble ctx live sDrained ( finalMainSpecId, finalFlagsSpecId ) sFinal =
    Stage "assemble"
        (\() ->
            let
                flagsType =
                    case ctx.flags of
                        EntryPrep.FlagsFromHost ->
                            Mono.programFlagsType ctx.mainMonoType

                        _ ->
                            Nothing

                rawGraph =
                    assembleRawGraph ctx.parts sFinal finalMainSpecId finalFlagsSpecId flagsType
            in
            Stage "prune" (\() -> stageNames ctx live sDrained sFinal rawGraph (pruneGraph ctx.parts sFinal rawGraph))
        )


{-| Gives the specs of the pruned graph their stable symbols, with `names.stable` on,
and then finishes the run.
-}
stageNames : StageCtx -> BitSet.BitSet -> S -> S -> Mono.MonoGraph -> Mono.MonoGraph -> Staged
stageNames ctx live sDrained sFinal rawGraph pruned =
    let
        holders =
            sDrained.env.lambdaHolders
    in
    Stage "naming"
        (\() ->
            let
                named =
                    if ctx.names.stable then
                        MemberNames.nameSpecs holders sFinal.lssMemberTable rawGraph pruned

                    else
                        pruned
            in
            Stage "census and dumps" (\() -> Finished (stageFinish ctx live sDrained sFinal rawGraph named))
        )


{-| Returns the outcome of the run: the named graph with its counts, the LSS census
text if `lss.report` is on, and the dumps that the settings ask for.

With `names.monoKeys` on, a member key that contains itself makes it an `Err`.

-}
stageFinish : StageCtx -> BitSet.BitSet -> S -> S -> Mono.MonoGraph -> Mono.MonoGraph -> Outcome
stageFinish ctx live sDrained sFinal rawGraph named =
    let
        names =
            ctx.names

        ( staleCensus, staleRows ) =
            if ctx.test.staleCheck then
                StaleCheck.report ctx.roots live sDrained

            else
                ( Dict.empty, [] )

        graph =
            withSolverCensus (Dict.union ctx.loop.counts staleCensus) sFinal.lssStats named

        namesRows =
            if names.stable && names.dump /= "" then
                MemberNames.dumpRows sDrained.env.lambdaHolders sFinal.lssMemberTable rawGraph graph
                    ++ staleRows

            else
                []

        -- The filing key of each spec, by the number that the rows of `StageDump` give it.
        keyRows : List String
        keyRows =
            if LoopCheck.bit 128 ctx.test.loopCheck then
                Dict.foldr (\specId key acc -> ("key\t" ++ String.fromInt specId ++ "\t" ++ MonoKeys.showKey key) :: acc) [] sDrained.monoKeys.specKeys

            else
                []

        loopDump : Maybe String
        loopDump =
            if ctx.test.loopDump /= "" then
                Just (String.join "\n" (List.reverse ctx.loop.rows ++ keyRows) ++ "\n")

            else
                Nothing

        report =
            if ctx.lssConfig.report then
                Just (renderLssReport sFinal graph)

            else
                Nothing
    in
    if names.monoKeys then
        case MonoKeys.finish (names.monoKeysDump /= "") sDrained.registry sDrained.monoKeys of
            ( entries, dump ) ->
                case ( graph, Maybe.withDefault 0 (Dict.get "mkMemberCycles" entries) ) of
                    ( Mono.MonoGraph gr, 0 ) ->
                        Ok ( Mono.MonoGraph { gr | nameCensus = Dict.union entries gr.nameCensus }, report, { keys = dump, names = namesRows, loop = loopDump, state = ctx.stateOut } )

                    ( _, cycles ) ->
                        -- A cycle marker depends on where the cycle was entered.
                        Err ("names.monoKeys: " ++ String.fromInt cycles ++ " member-key cycle markers (mkMemberCycles; order-dependent, expected 0)")

    else
        Ok ( graph, report, { keys = Nothing, names = namesRows, loop = loopDump, state = ctx.stateOut } )


{-| What a run gives back beside the graph and the LSS census.

`keys` is the dump of the stable monomorphization keys, there with `names.monoKeys` on
and `names.monoKeysDump` set. `names` holds the monomorphizer's rows of the names dump
(`MemberNames.dumpRows`), with those of `StaleCheck.report` after them, and is empty
unless `names.stable` is on and `names.dump` set. `loop` is the text for the file
`test.loopDump` names. `state` holds the state file to write and its counts.

-}
type alias Dumps =
    { keys : Maybe String
    , names : List String
    , loop : Maybe String
    , state : SpecState.Output
    }


{-| Merges the specs whose registry entries have become the same specialization
into one of them, so that one (global, type) key has one SpecId. Returns the map from
merged spec to kept spec, which can hold the main spec and the flags init, and the state.

With LSS on, the stored type of a spec is first made from that of the demand that
created it, and can then move: when the spec is translated, its node's type is
joined in and the global's own spine stamped on the result (`processItem`), and the
settle passes fill in lambda sets. Two demands whose types differ only in lambda sets
can get two specs, and both stored types can end up equal.

Specs are equal when they have the same global and types that `Mono.eqKeySpec`
counts as one key, the equality the registry files keys under. Within each
class the spec that `canonicalMergeRemap` picks is kept. The node and registry entry
of every other spec become `Nothing`, and every `MonoVarGlobal` naming one is pointed
at the kept spec.

The specs of one class were translated from the same definition and have equal
stored types, so either one stands for the other. `LssStats.mergeBodiesDiffer` counts,
among the merged specs with both nodes at hand, those whose node still differs from the kept one as `canonMergedNode`
writes them. Merging changes no type, so one sweep finds every class.

-}
mergeConvergedSpecs : Dict.Dict Int String -> S -> ( Dict.Dict Int Int, S )
mergeConvergedSpecs holders s =
    let
        ( remap, ties ) =
            canonicalMergeRemap holders s
    in
    if Dict.isEmpty remap then
        ( remap, s )

    else
        let
            remapExpr =
                Traverse.mapExpr
                    (\expr ->
                        case expr of
                            Mono.MonoVarGlobal region specId monoType ->
                                Dict.get specId remap
                                    |> Maybe.map (\keptId -> Mono.MonoVarGlobal region keptId monoType)

                            _ ->
                                Nothing
                    )

            remapNode node =
                case node of
                    Mono.MonoDefine expr monoType ->
                        Mono.MonoDefine (remapExpr expr) monoType

                    Mono.MonoTailFunc params expr monoType ->
                        Mono.MonoTailFunc params (remapExpr expr) monoType

                    Mono.MonoPortIncoming expr monoType ->
                        Mono.MonoPortIncoming (remapExpr expr) monoType

                    Mono.MonoPortOutgoing expr monoType ->
                        Mono.MonoPortOutgoing (remapExpr expr) monoType

                    _ ->
                        node

            nodes1 =
                Array.indexedMap
                    (\specId maybeNode ->
                        if Dict.member specId remap then
                            Nothing

                        else
                            Maybe.map remapNode maybeNode
                    )
                    s.nodes

            -- Counts the merged bodies that differ from the kept one once references are
            -- merged and closures numbered in order of appearance.
            differ =
                Dict.foldl
                    (\victim kept n ->
                        case ( Array.get victim s.nodes, Array.get kept s.nodes ) of
                            ( Just (Just victimNode), Just (Just keptNode) ) ->
                                if canonMergedNode (remapNode victimNode) == canonMergedNode (remapNode keptNode) then
                                    n

                                else
                                    n + 1

                            _ ->
                                n
                    )
                    0
                    remap

            stats0 =
                s.lssStats

            registry0 =
                s.registry

            reverseMapping1 =
                Array.indexedMap
                    (\specId entry ->
                        if Dict.member specId remap then
                            Nothing

                        else
                            entry
                    )
                    registry0.reverseMapping
        in
        ( remap
        , { s
            | nodes = nodes1
            , registry = { registry0 | reverseMapping = reverseMapping1 }
            , lssStats = { stats0 | mergedSpecs = Dict.size remap, mergeBodiesDiffer = differ, mergeTies = ties }
          }
        )


{-| Returns the specs that `roots` reach through the references of the translated
nodes, the roots included.
-}
reachableSpecs : List Mono.SpecId -> S -> BitSet.BitSet
reachableSpecs roots s =
    let
        visit stack seen =
            case stack of
                [] ->
                    seen

                sid :: rest ->
                    if BitSet.member sid seen then
                        visit rest seen

                    else
                        let
                            edges =
                                case Array.get sid s.nodes of
                                    Just (Just node) ->
                                        Tuple.first (Contribution.refsAndEffects node)

                                    _ ->
                                        []
                        in
                        visit (edges ++ rest) (BitSet.insertGrowing sid seen)
    in
    visit roots BitSet.empty


{-| Returns the state with the node and registry entry of every spec outside `live`
set to `Nothing`.

It is for use before the settle passes and the merge, which read the registry: a spec
that was demanded, but that no reachable node refers to, must not take part in them.

`nodes` gets one entry for each registry entry. The loop can leave it shorter, when
the specs filed last were never scheduled, and a pass that adds specs numbers them
from `nextId` and appends their nodes.

-}
dropUnreachable : BitSet.BitSet -> S -> S
dropUnreachable live s =
    let
        registry0 =
            s.registry

        nodeOf : Int -> Maybe Mono.MonoNode
        nodeOf sid =
            if BitSet.member sid live then
                Maybe.andThen identity (Array.get sid s.nodes)

            else
                Nothing
    in
    { s
        | nodes = Array.initialize registry0.nextId nodeOf
        , registry =
            { registry0
                | reverseMapping =
                    Array.indexedMap
                        (\sid e ->
                            if BitSet.member sid live then
                                e

                            else
                                Nothing
                        )
                        registry0.reverseMapping
            }
    }


{-| Returns the merge map of `mergeConvergedSpecs`, from merged spec to kept spec, and
the number of classes in which the choice below had to look at SpecIds.

Each class keeps the spec whose filing key, the registry key it was created
under, renders least by `MemberNames.canonType`. The render does not follow
SpecIds or member ids, so the choice does not depend on the order in which specs were
made. Two renders of one class can be equal, for example when two different members
have the same token. SpecIds then decide, and the class is counted.

-}
canonicalMergeRemap : Dict.Dict Int String -> S -> ( Dict.Dict Int Int, Int )
canonicalMergeRemap holders s =
    let
        classes =
            Registry.foldlLive
                (\idx global monoType acc ->
                    let
                        key =
                            Mono.SpecKey global monoType
                    in
                    Mono.specKeyMapInsert key (idx :: Maybe.withDefault [] (Mono.specKeyMapGet key acc)) acc
                )
                Mono.specKeyMapEmpty
                s.registry
                |> Mono.specKeyMapToList
                |> List.filterMap
                    (\( _, ids ) ->
                        case ids of
                            _ :: _ :: _ ->
                                Just ids

                            _ ->
                                Nothing
                    )
    in
    if List.isEmpty classes then
        ( Dict.empty, 0 )

    else
        let
            filing =
                List.foldl
                    (\( Mono.SpecKey _ t, idx ) acc -> Dict.update idx (\v -> Just (t :: Maybe.withDefault [] v)) acc)
                    Dict.empty
                    (Mono.specKeyMapToList s.registry.mapping)

            rank idx canon =
                List.foldl
                    (\t ( best, c ) ->
                        let
                            ( str, c1 ) =
                                MemberNames.canonType (Mono.specKeyType t) c
                        in
                        ( case best of
                            Just b ->
                                Just (min b str)

                            Nothing ->
                                Just str
                        , c1
                        )
                    )
                    ( Nothing, canon )
                    (Maybe.withDefault [] (Dict.get idx filing))
                    |> Tuple.mapFirst (\b -> ( Maybe.withDefault "" b, idx ))
        in
        List.foldl
            (\ids ( ( acc, ties ), canon ) ->
                let
                    ( ranked, canon1 ) =
                        List.foldl (\idx ( rs, c ) -> rank idx c |> Tuple.mapFirst (\r -> r :: rs)) ( [], canon ) ids

                    ( kept, tie ) =
                        case List.sort ranked of
                            ( first, idx ) :: ( second, _ ) :: _ ->
                                ( idx
                                , if first == second then
                                    1

                                  else
                                    0
                                )

                            ( _, idx ) :: [] ->
                                ( idx, 0 )

                            [] ->
                                ( 0, 0 )
                in
                ( ( List.foldl
                        (\idx a ->
                            if idx == kept then
                                a

                            else
                                Dict.insert idx kept a
                        )
                        acc
                        ids
                  , ties + tie
                  )
                , canon1
                )
            )
            ( ( Dict.empty, 0 ), MemberNames.canonInit holders s.lssMemberTable s.registry )
            classes
            |> Tuple.first


{-| Returns the graph with the solver's counts added to its `nameCensus`, the `NAMES`
line of `--stats`.

They are `mergedSpecs`, `mergeBodiesDiffer`, `mergeTies`, `joinRounds` and
`retranslations` (`Engine.LssStats`), `tieChoice` and `tieEqual`
(`Engine.LayoutQualStats`), and the entries of `staleCensus`, which holds the counts of
`test.staleCheck` and `test.loopCheck`. Without a spec budget `joinRounds` and
`retranslations` are 0, unless a test injects dirty specs.

-}
withSolverCensus : Dict.Dict String Int -> Engine.LssStats -> Mono.MonoGraph -> Mono.MonoGraph
withSolverCensus staleCensus stats (Mono.MonoGraph g) =
    Mono.MonoGraph
        { g
            | nameCensus =
                Dict.union staleCensus g.nameCensus
                    |> Dict.insert "mergedSpecs" stats.mergedSpecs
                    |> Dict.insert "mergeBodiesDiffer" stats.mergeBodiesDiffer
                    |> Dict.insert "mergeTies" stats.mergeTies
                    |> Dict.insert "joinRounds" stats.joinRounds
                    |> Dict.insert "retranslations" stats.retranslations
                    |> Dict.insert "tieChoice" stats.layoutQual.tieChoice
                    |> Dict.insert "tieEqual" stats.layoutQual.tieEqual
        }


{-| Returns a node in a form in which two translations of one definition compare equal
under `==` when they differ only in the closure numbers and the ids of boxed type
variables they drew, or in where a ⊤ came from.

Closures are numbered 0, 1, ... in the order `Traverse.foldExpr` meets them, and boxed
type variables (`MVar _ CEcoValue`) in the order `Traverse.mapNodeTypesMaybe` does.
Every ⊤ lambda set gets the provenance code 0.

-}
canonMergedNode : Mono.MonoNode -> Mono.MonoNode
canonMergedNode node =
    let
        canon e =
            let
                order =
                    Traverse.foldExpr
                        (\x acc ->
                            case x of
                                Mono.MonoClosure info _ _ ->
                                    case info.lambdaId of
                                        Mono.AnonymousLambda _ u ->
                                            if Dict.member u acc then
                                                acc

                                            else
                                                Dict.insert u (Dict.size acc) acc

                                _ ->
                                    acc
                        )
                        Dict.empty
                        e
            in
            Traverse.mapExpr
                (\x ->
                    case x of
                        Mono.MonoClosure info b t ->
                            case info.lambdaId of
                                Mono.AnonymousLambda h u ->
                                    Just (Mono.MonoClosure { info | lambdaId = Mono.AnonymousLambda h (Maybe.withDefault u (Dict.get u order)) } b t)

                        _ ->
                            Nothing
                )
                e

        closuresDone =
            case node of
                Mono.MonoDefine e t ->
                    Mono.MonoDefine (canon e) t

                Mono.MonoTailFunc ps e t ->
                    Mono.MonoTailFunc ps (canon e) t

                Mono.MonoPortIncoming e t ->
                    Mono.MonoPortIncoming (canon e) t

                Mono.MonoPortOutgoing e t ->
                    Mono.MonoPortOutgoing (canon e) t

                _ ->
                    node
    in
    Traverse.mapNodeTypesMaybe (\t vars -> Tuple.mapFirst Just (canonBoxedVars t vars)) ( Dict.empty, Id.first ) closuresDone
        |> Tuple.first
        |> Maybe.withDefault closuresDone


{-| Returns one type with its boxed type variables renumbered for `canonMergedNode`,
and the numbers given so far. It also writes every ⊤ with one provenance code
(`canonTop`).
-}
canonBoxedVars : Mono.MonoType -> ( Dict.Dict Int TypeIds.MVarId, TypeIds.MVarId ) -> ( Mono.MonoType, ( Dict.Dict Int TypeIds.MVarId, TypeIds.MVarId ) )
canonBoxedVars t vars =
    let
        many ts acc =
            List.foldr
                (\a ( out, st ) ->
                    let
                        ( a1, st1 ) =
                            canonBoxedVars (Hash.value a) st
                    in
                    ( a1 :: out, st1 )
                )
                ( [], acc )
                ts
    in
    case t of
        Mono.MVar mid Mono.CEcoValue ->
            let
                ( seen, next ) =
                    vars
            in
            case Dict.get (Id.toComparable mid) seen of
                Just n ->
                    ( Mono.MVar n Mono.CEcoValue, vars )

                Nothing ->
                    ( Mono.MVar next Mono.CEcoValue, ( Dict.insert (Id.toComparable mid) next seen, Id.succ next ) )

        Mono.MFunction anno args r ->
            let
                ( args1, v1 ) =
                    many args vars

                ( r1, v2 ) =
                    canonBoxedVars (Hash.value r) v1
            in
            ( Mono.mFunction (canonTop anno) args1 r1, v2 )

        Mono.MList e ->
            Tuple.mapFirst Mono.mList (canonBoxedVars (Hash.value e) vars)

        Mono.MTuple es ->
            Tuple.mapFirst Mono.mTuple (Mono.tupleMapAccumR (\e st -> canonBoxedVars (Hash.value e) st) vars es)

        Mono.MCustom h n args ->
            Tuple.mapFirst (Mono.mCustom h n) (many args vars)

        Mono.MRecord fields ->
            Dict.foldr
                (\k v ( out, st ) ->
                    let
                        ( v1, st1 ) =
                            canonBoxedVars (Hash.value v) st
                    in
                    ( Dict.insert k v1 out, st1 )
                )
                ( Dict.empty, vars )
                fields
                |> Tuple.mapFirst Mono.mRecord

        _ ->
            ( t, vars )


{-| Returns a ⊤ lambda set with its provenance code replaced by 0, and any other
annotation as it is.
-}
canonTop : Mono.LambdaSetAnno -> Mono.LambdaSetAnno
canonTop anno =
    case anno of
        Mono.LTop _ ->
            Mono.LTop 0

        _ ->
            anno


{-| Returns the state with every constructor row of the registry that carries a
⊤ enriched from the other rows of the same constructor. Does nothing with LSS
off.

A constructor row is a registry entry whose global is a `Ctor` or `Box` node.
For each constructor, all of its rows are first folded into one type with
`Mono.enrichAnnotations`, so where the rows have the same shape the sets at one
position are united and a ⊤ or set variable gives way to a set another row has
there. Each row carrying a ⊤
anywhere is then enriched from that union with `Mono.enrichAnnotationsTopOnly`,
which replaces a ⊤ with the union's set where the union has one, adds the
union's members to `LPartial` and set annotations, a set becoming an `LPartial`
where the union is one, and leaves every `LVar` alone; set variables are
`settleVarCtorRows`'s concern. One sweep is enough, because every union is computed
before any row is rewritten.

The fold is not commutative, so each constructor's rows are folded in the order
of their `MemberNames.canonType` renders, and only rows that render alike in the order
of their SpecIds.

-}
settleCtorRows : Dict.Dict Int String -> S -> S
settleCtorRows holders s =
    if not s.env.lss.enabled then
        s

    else
        let
            -- The annotation is needed: without it the row id generalizes to `comparable`, and the subst
            -- engine (bootstrap Stage 5) compiles the one generic copy reading an unboxed Int as a pointer.
            canonSort : Dict.Dict String (List ( Mono.SpecId, Mono.MonoType )) -> Dict.Dict String (List ( Mono.SpecId, Mono.MonoType ))
            canonSort rowsDict =
                Dict.foldl
                    (\k rows ( acc, c ) ->
                        let
                            ( keyed, c1 ) =
                                List.foldl
                                    (\( idx, t ) ( ks, cc ) ->
                                        MemberNames.canonType t cc |> Tuple.mapFirst (\str -> ( ( str, idx ), ( idx, t ) ) :: ks)
                                    )
                                    ( [], c )
                                    rows
                        in
                        ( Dict.insert k (List.map Tuple.second (List.sortBy Tuple.first keyed)) acc, c1 )
                    )
                    ( Dict.empty, MemberNames.canonInit holders s.lssMemberTable s.registry )
                    rowsDict
                    |> Tuple.first

            -- Each constructor's rows, in canonical order, keyed by its comparable global.
            rowsByCtor : Dict.Dict String (List ( Mono.SpecId, Mono.MonoType ))
            rowsByCtor =
                SettleInputs.ctorRows s
                    |> canonSort

            enrichRows rows reg =
                case rows of
                    [] ->
                        reg

                    ( _, first ) :: rest ->
                        let
                            union =
                                List.foldl (\( _, monoType ) u -> Mono.enrichAnnotations u monoType) first rest
                        in
                        List.foldl
                            (\( idx, monoType ) r ->
                                if Mono.hasTopAnno monoType then
                                    let
                                        enriched =
                                            Mono.enrichAnnotationsTopOnly monoType union
                                    in
                                    if enriched == monoType then
                                        r

                                    else
                                        Registry.updateRegistryType idx enriched r

                                else
                                    r
                            )
                            reg
                            rows
        in
        { s | registry = Dict.foldl (\_ rows reg -> enrichRows rows reg) s.registry rowsByCtor }


{-| Returns the state with set variables in the constructor rows of the
registry replaced by the union of the sets the constructor's rows hold at the
same position, where those rows show the union is complete. Does nothing with
LSS off.

A constructor row is a registry entry whose global is a `Ctor` or `Box` node.
For each constructor, a cell is gathered at every position path over all of its
rows. Rows of one constructor can differ in shape, so cells are keyed by path
rather than by walking two types in step, and a ⊤ in a row of another shape
still reaches the cell. A cell is contaminated by a ⊤, by an `LPartial` (a
lower bound, so other members may exist), or by an `LVar` in a row whose spec
is in `flexCtorSpecs`, the constructions whose argument carried an unresolved
arrow. An `LVar` in an unmarked row contaminates nothing. An `LVar` is replaced
by its cell's union only when the cell is not contaminated and has seen a set.

Cells are keyed by the constructor's name and the path, without the module, so
constructors of the same name in different modules share cells.

The numbers of writes and of each kind of skip go to the census, and the writes
also by module.

-}
settleVarCtorRows : S -> S
settleVarCtorRows s =
    if not s.env.lss.enabled then
        s

    else
        let
            cells : Dict.Dict String SettleInputs.CtorCell
            cells =
                SettleInputs.ctorCells s

            rewriteWalk gname path t st =
                case t of
                    Mono.MFunction anno args result ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/a" ++ String.fromInt i) (Hash.value a) accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)

                            ( result1, st2 ) =
                                rewriteWalk gname (path ++ "/r") (Hash.value result) st1

                            ( anno1, st3 ) =
                                case anno of
                                    Mono.LVar _ ->
                                        let
                                            -- `SettleInputs.ctorCells` made a cell at every arrow of these rows, so the get always hits.
                                            cell =
                                                Maybe.withDefault SettleInputs.emptyCtorCell (Dict.get (gname ++ "|" ++ path) cells)
                                        in
                                        if cell.top then
                                            ( anno, { st2 | skipTop = st2.skipTop + 1 } )

                                        else if cell.flexVar then
                                            ( anno, { st2 | skipFlexVar = st2.skipFlexVar + 1 } )

                                        else
                                            case cell.sets of
                                                Just union ->
                                                    ( Mono.LSet union, { st2 | wrote = st2.wrote + 1 } )

                                                Nothing ->
                                                    ( anno, { st2 | skipNoInfo = st2.skipNoInfo + 1 } )

                                    _ ->
                                        ( anno, st2 )
                        in
                        ( Mono.mFunction anno1 args1 result1, st3 )

                    Mono.MList inner ->
                        let
                            ( inner1, st1 ) =
                                rewriteWalk gname (path ++ "/l") (Hash.value inner) st
                        in
                        ( Mono.mList inner1, st1 )

                    Mono.MTuple elems ->
                        let
                            ( elems1, st1 ) =
                                Mono.tupleMapAccumR
                                    (\( i, e ) accSt ->
                                        rewriteWalk gname (path ++ "/t" ++ String.fromInt i) (Hash.value e) accSt
                                    )
                                    st
                                    (Mono.tupleIndexedMap Tuple.pair elems)
                        in
                        ( Mono.mTuple elems1, st1 )

                    Mono.MRecord fields ->
                        let
                            ( fields1, st1 ) =
                                Dict.foldl
                                    (\fname ft ( accD, accSt ) ->
                                        let
                                            ( ft1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/f:" ++ fname) (Hash.value ft) accSt
                                        in
                                        ( Dict.insert fname ft1 accD, accSt1 )
                                    )
                                    ( Dict.empty, st )
                                    fields
                        in
                        ( Mono.mRecord fields1, st1 )

                    Mono.MCustom vcHome vcName args ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/c" ++ String.fromInt i) (Hash.value a) accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)
                        in
                        ( Mono.mCustom vcHome vcName args1, st1 )

                    _ ->
                        ( t, st )

            ( registry1, totals ) =
                Registry.foldlLive
                    (\idx key monoType ( reg, tAcc ) ->
                        case SettleInputs.ctorRowGlobal s key of
                            Just ( ModuleName.Canonical _ moduleName, name ) ->
                                let
                                    ( rewritten, stEnd ) =
                                        rewriteWalk name
                                            ""
                                            monoType
                                            { wrote = 0, skipTop = 0, skipFlexVar = 0, skipNoInfo = 0 }

                                    tAcc1 =
                                        { wrote = tAcc.wrote + stEnd.wrote
                                        , skipTop = tAcc.skipTop + stEnd.skipTop
                                        , skipFlexVar = tAcc.skipFlexVar + stEnd.skipFlexVar
                                        , skipNoInfo = tAcc.skipNoInfo + stEnd.skipNoInfo
                                        , byModule =
                                            if stEnd.wrote > 0 then
                                                Dict.update moduleName
                                                    (\c -> Just (stEnd.wrote + Maybe.withDefault 0 c))
                                                    tAcc.byModule

                                            else
                                                tAcc.byModule
                                        }
                                in
                                if stEnd.wrote > 0 then
                                    ( Registry.updateRegistryType idx rewritten reg, tAcc1 )

                                else
                                    ( reg, tAcc1 )

                            Nothing ->
                                ( reg, tAcc )
                    )
                    ( s.registry, { wrote = 0, skipTop = 0, skipFlexVar = 0, skipNoInfo = 0, byModule = Dict.empty } )
                    s.registry

            bumpN key n acc =
                List.foldl (\_ a -> Engine.bumpArgFlowCensus key a) acc (List.repeat n ())

            s1 =
                { s | registry = registry1 }
                    |> bumpN "varctor|wrote" totals.wrote
                    |> bumpN "varctor|skipTop" totals.skipTop
                    |> bumpN "varctor|skipFlexVar" totals.skipFlexVar
                    |> bumpN "varctor|skipNoInfo" totals.skipNoInfo
        in
        Dict.foldl (\m n acc -> bumpN ("varctor|mod|" ++ m) n acc) s1 totals.byModule


{-| Returns the state with set variables in registry types filled from the
result types of the closures in the translated nodes. Does nothing with LSS
off.

The sets of a closure's result are taken from the type of its body, inside the
node that contains the closure. Registry rows hold the types of specs, not of
values inside their bodies, so this pass reads the closures, from `parts`, through
`SettleInputs.ofParts`.

In each row, an arrow whose annotation is an `LSet` opens a context when every
member of the set is a closure member recorded with as many parameters as the
arrow takes arguments; the context is the merged cells of those closures'
bodies. Below that arrow, along its result and through lists, tuples, records
and custom types, an `LVar` is replaced by the union in the matching cell when
that cell has seen a set and has no ⊤, `LVar` or `LPartial`. Arguments get no
context from above. An `LSet` met below opens its own context or, if its members fail
the test, none; an arrow with any other annotation passes the context on to its
result.

-}
settleVarLambda : Array (Maybe Contribution.Part) -> S -> S
settleVarLambda parts s =
    if not s.env.lss.enabled then
        s

    else
        let
            homes =
                SettleInputs.ofParts parts

            -- Nothing unless every member has a closure entry of arity `nargs`.
            openCtx ms nargs =
                List.foldl
                    (\m acc ->
                        case acc of
                            Nothing ->
                                Nothing

                            Just cm ->
                                case Dict.get m homes of
                                    Just home ->
                                        if home.arity == Just nargs then
                                            Just (SettleInputs.mergeCells cm home.cells)

                                        else
                                            Nothing

                                    Nothing ->
                                        Nothing
                    )
                    (Just Dict.empty)
                    ms

            rewrite t ctx st =
                case t of
                    Mono.MFunction anno args result ->
                        let
                            ( anno1, st1 ) =
                                case ( anno, ctx ) of
                                    ( Mono.LVar _, Just ( cm, rp ) ) ->
                                        case Dict.get rp cm of
                                            Just cell ->
                                                if cell.top || cell.var then
                                                    ( anno, { st | blocked = st.blocked + 1 } )

                                                else
                                                    case cell.sets of
                                                        Just ss ->
                                                            ( Mono.LSet ss, { st | wrote = st.wrote + 1 } )

                                                        Nothing ->
                                                            ( anno, st )

                                            Nothing ->
                                                ( anno, st )

                                    _ ->
                                        ( anno, st )

                            -- Opened by the annotation as it was, so a set just written here does not reopen.
                            ctxR =
                                case anno of
                                    Mono.LSet ms ->
                                        Maybe.map (\cm -> ( cm, "/r" )) (openCtx ms (List.length args))

                                    _ ->
                                        Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/r" )) ctx

                            ( result1, st2 ) =
                                rewrite (Hash.value result) ctxR st1

                            ( args1, st3 ) =
                                List.foldr
                                    (\a ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewrite (Hash.value a) Nothing accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st2 )
                                    args
                        in
                        ( Mono.mFunction anno1 args1 result1, st3 )

                    Mono.MList inner ->
                        let
                            ( inner1, st1 ) =
                                rewrite (Hash.value inner) (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/l" )) ctx) st
                        in
                        ( Mono.mList inner1, st1 )

                    Mono.MTuple elems ->
                        let
                            ( elems1, st1 ) =
                                Mono.tupleMapAccumR
                                    (\( i, e ) accSt ->
                                        rewrite (Hash.value e)
                                            (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/t" ++ String.fromInt i )) ctx)
                                            accSt
                                    )
                                    st
                                    (Mono.tupleIndexedMap Tuple.pair elems)
                        in
                        ( Mono.mTuple elems1, st1 )

                    Mono.MRecord fields ->
                        let
                            ( fields1, st1 ) =
                                Dict.foldl
                                    (\fn ft ( accD, accSt ) ->
                                        let
                                            ( ft1, accSt1 ) =
                                                rewrite (Hash.value ft)
                                                    (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/f:" ++ fn )) ctx)
                                                    accSt
                                        in
                                        ( Dict.insert fn ft1 accD, accSt1 )
                                    )
                                    ( Dict.empty, st )
                                    fields
                        in
                        ( Mono.mRecord fields1, st1 )

                    Mono.MCustom vlHome vlName args ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewrite (Hash.value a)
                                                    (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/c" ++ String.fromInt i )) ctx)
                                                    accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)
                        in
                        ( Mono.mCustom vlHome vlName args1, st1 )

                    _ ->
                        ( t, st )

            ( registry1, totals ) =
                Registry.foldlLive
                    (\idx _ monoType ( reg, tAcc ) ->
                        let
                            ( rewritten, stEnd ) =
                                rewrite monoType Nothing { wrote = 0, blocked = 0 }

                            tAcc1 =
                                { wrote = tAcc.wrote + stEnd.wrote
                                , blocked = tAcc.blocked + stEnd.blocked
                                }
                        in
                        if stEnd.wrote > 0 then
                            ( Registry.updateRegistryType idx rewritten reg, tAcc1 )

                        else
                            ( reg, tAcc1 )
                    )
                    ( s.registry, { wrote = 0, blocked = 0 } )
                    s.registry

            bumpN key n acc =
                List.foldl (\_ a -> Engine.bumpArgFlowCensus key a) acc (List.repeat n ())
        in
        { s | registry = registry1 }
            |> bumpN "varlam|wrote" totals.wrote
            |> bumpN "varlam|blocked" totals.blocked
            |> bumpN "varlam|mids" (Dict.size homes)


{-| Returns the state with set variables below sets of partially applicable
members filled with the members' next partial applications. Does nothing with
LSS off.

A member is _pap-able_ when it is a global (`g|X`), a constructor (`c|X`) or a
partial application (`p|X|k`), and X has a node in the program. Applying it to `j`
more arguments, short of X's declared arity, can only give the partial application
`p|X|k+j`, with `k` taken as 0 for a global or constructor. So where an arrow's set
holds only pap-able members and its result arrow has an `LVar`, that result is given
the set of those successors, `j` being the number of arguments the arrow takes. It is
all or nothing: if any member is not pap-able, or `k + j` reaches
`LssInfer.declaredArityOf X`, the position is left alone, because the arrow past
the last parameter belongs to whatever the body returns.

The successor ids come from `Engine.papMemberIdFor`, so a partial application that
already has an id keeps it. Each row is walked from the top of its result spine down,
so a chain of any depth is filled in one pass. With `lss.report` on, a second pass
checks that nothing is left to do; its registry and member table are discarded, and
its census counts are kept.

-}
settleVarSuccessors : S -> S
settleVarSuccessors s0 =
    if not s0.env.lss.enabled then
        s0

    else
        let
            ( s1, _ ) =
                varSuccPass s0
        in
        if s0.env.lss.report then
            let
                ( s2, changed2 ) =
                    varSuccPass s1
            in
            Engine.bumpArgFlowCensus
                (if changed2 then
                    "varsucc|verifyCHANGED"

                 else
                    "varsucc|verifyClean"
                )
                (Engine.bumpArgFlowCensus "varsucc|rounds" { s1 | lssStats = s2.lssStats })

        else
            Engine.bumpArgFlowCensus "varsucc|rounds" s1


{-| Returns the state after one successor pass over every registry row, as
`settleVarSuccessors` describes, and whether any row changed.
-}
varSuccPass : S -> ( S, Bool )
varSuccPass s =
    let
        midKeys =
            Kv.foldUnordered (\k mid acc -> Dict.insert mid k acc) Dict.empty s.lssMemberTable.byKey

        -- A key's global counts only when it has a node, as `Engine.nodeGlobals` lists them.
        withNode vsG d =
            case Engine.nodeOf vsG s.env of
                Just _ ->
                    Just ( vsG, d )

                Nothing ->
                    Nothing

        -- Minted successors join the key map at once, so the walk can go on below them.
        succSetFor j ms sIn =
            List.foldl
                (\m ( maybeAcc, ( sAcc, keysAcc ) ) ->
                    case maybeAcc of
                        Nothing ->
                            ( Nothing, ( sAcc, keysAcc ) )

                        Just acc ->
                            case Dict.get m keysAcc of
                                Nothing ->
                                    ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipNoSucc" sAcc, keysAcc ) )

                                Just mkey ->
                                    let
                                        papable =
                                            case mkey of
                                                Engine.KeyPap vsG k ->
                                                    withNode vsG k

                                                Engine.KeyGlobal vsG ->
                                                    withNode vsG 0

                                                Engine.KeyGround vsG _ ->
                                                    withNode vsG 0

                                                Engine.KeyCtor vsG ->
                                                    withNode vsG 0

                                                _ ->
                                                    Nothing
                                    in
                                    case papable of
                                        Nothing ->
                                            ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipNoSucc" sAcc, keysAcc ) )

                                        Just ( vsG, d ) ->
                                            if d + j < LssInfer.declaredArityOf vsG sAcc then
                                                let
                                                    succKey =
                                                        LssInfer.papMemberKey vsG (d + j)
                                                in
                                                case Engine.papMemberIdFor vsG (d + j) sAcc of
                                                    ( mid, sAcc1 ) ->
                                                        ( Just (Mono.unionSortedInts [ mid ] acc)
                                                        , ( sAcc1, Dict.insert mid succKey keysAcc )
                                                        )

                                            else
                                                ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipBeyond" sAcc, keysAcc ) )
                )
                ( Just [], sIn )
                ms

        succType t sIn =
            case t of
                Mono.MFunction anno args result ->
                    let
                        ( resultW, sW, chW ) =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet ms, Mono.MFunction (Mono.LVar _) rArgs rRes ) ->
                                    case succSetFor (List.length args) ms sIn of
                                        ( Just succ, ( s1, k1 ) ) ->
                                            ( Mono.mFunction (Mono.LSet succ) (List.map Hash.value rArgs) (Hash.value rRes)
                                            , ( Engine.bumpArgFlowCensus
                                                    (if List.length ms == 1 then
                                                        "varsucc|wrote1"

                                                     else
                                                        "varsucc|wroteN"
                                                    )
                                                    s1
                                              , k1
                                              )
                                            , True
                                            )

                                        ( Nothing, sSkip ) ->
                                            ( Hash.value result, sSkip, False )

                                _ ->
                                    ( Hash.value result, sIn, False )

                        ( result1, sR, chR ) =
                            succType resultW sW

                        ( args1, sA, chA ) =
                            List.foldr
                                (\a ( accL, accS, accCh ) ->
                                    let
                                        ( a1, accS1, ch1 ) =
                                            succType (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1, accCh || ch1 )
                                )
                                ( [], sR, False )
                                args
                    in
                    -- An unchanged subtree is returned as it was rather than rebuilt.
                    if chW || chR || chA then
                        ( Mono.mFunction anno args1 result1, sA, True )

                    else
                        ( t, sA, False )

                Mono.MList inner ->
                    let
                        ( inner1, s1, ch ) =
                            succType (Hash.value inner) sIn
                    in
                    if ch then
                        ( Mono.mList inner1, s1, True )

                    else
                        ( t, s1, False )

                Mono.MTuple elems ->
                    let
                        ( elems1, ( s1, ch ) ) =
                            Mono.tupleMapAccumR
                                (\e ( accS, accCh ) ->
                                    let
                                        ( e1, accS1, ch1 ) =
                                            succType (Hash.value e) accS
                                    in
                                    ( e1, ( accS1, accCh || ch1 ) )
                                )
                                ( sIn, False )
                                elems
                    in
                    if ch then
                        ( Mono.mTuple elems1, s1, True )

                    else
                        ( t, s1, False )

                Mono.MRecord fields ->
                    let
                        ( fields1, s1, ch ) =
                            Dict.foldl
                                (\fname ft ( accD, accS, accCh ) ->
                                    let
                                        ( ft1, accS1, ch1 ) =
                                            succType (Hash.value ft) accS
                                    in
                                    if ch1 then
                                        ( Dict.insert fname (Mono.hashChild ft1) accD, accS1, True )

                                    else
                                        ( accD, accS1, accCh )
                                )
                                ( fields, sIn, False )
                                fields
                    in
                    if ch then
                        ( Mono.mRecord (Dict.map (\_ ft -> Hash.value ft) fields1), s1, True )

                    else
                        ( t, s1, False )

                Mono.MCustom vsHome vsName args ->
                    let
                        ( args1, s1, ch ) =
                            List.foldr
                                (\a ( accL, accS, accCh ) ->
                                    let
                                        ( a1, accS1, ch1 ) =
                                            succType (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1, accCh || ch1 )
                                )
                                ( [], sIn, False )
                                args
                    in
                    if ch then
                        ( Mono.mCustom vsHome vsName args1, s1, True )

                    else
                        ( t, s1, False )

                _ ->
                    ( t, sIn, False )

        ( ( sEnd, _ ), changed ) =
            Registry.foldlLive
                (\idx _ monoType ( stAcc, chAcc ) ->
                    let
                        ( rewritten, ( sAcc1, kAcc1 ), ch ) =
                            succType monoType stAcc
                    in
                    if ch then
                        ( ( { sAcc1 | registry = Registry.updateRegistryType idx rewritten sAcc1.registry }
                          , kAcc1
                          )
                        , True
                        )

                    else
                        ( ( sAcc1, kAcc1 ), chAcc )
                )
                ( ( s, midKeys ), False )
                s.registry
    in
    ( sEnd, changed )


{-| Returns the LSS census as text, from the final state and the pruned graph.

Among other things the lines count the members, the lambda sets read back by
size, the arrows in the pruned registry's types by the form of their annotation
(`coverage:`), and every set read-back by its outcome (`ledger:`, and
`ledger-settled:` for those that could be replayed when their item had
finished). Several lines check their own totals and print `RECONCILES=yes` or
`NO`. The lines from `stampwalk:` to the `pos|` rows appear only with
`lss.arrowCensus`, and the `Q-infer:` and `Q-shadow:` lines only with
`lss.qCensus`.

-}
renderLssReport : S -> Mono.MonoGraph -> String
renderLssReport sFinal (Mono.MonoGraph g) =
    let
        stats =
            sFinal.lssStats

        lambdaCount =
            sFinal.env.lambdaTotal

        internedCount =
            Kv.size sFinal.lssMemberTable.byKey

        -- Counts, so the order of the fold over ids does not matter.
        ( sigCount, trivialCount ) =
            Array.foldl
                (\maybeSig ( n, t ) ->
                    case maybeSig of
                        Just sig ->
                            if sig.trivial then
                                ( n + 1, t + 1 )

                            else
                                ( n + 1, t )

                        Nothing ->
                            ( n, t )
                )
                ( 0, 0 )
                sFinal.lssSignatures

        histLine =
            if Dict.isEmpty stats.sizeHist then
                "(none)"

            else
                String.join " "
                    (Dict.foldr (\size count acc -> (String.fromInt size ++ "->" ++ String.fromInt count) :: acc) [] stats.sizeHist)

        specCounts =
            Array.foldl
                (\maybeEntry acc ->
                    case maybeEntry of
                        Just ( global, _ ) ->
                            let
                                k =
                                    Mono.toComparableGlobal global
                            in
                            Dict.insert k (1 + Maybe.withDefault 0 (Dict.get k acc)) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        topSpecs =
            Dict.toList specCounts
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 5
                |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                |> String.join " "

        widenedHistLine =
            if Dict.isEmpty stats.widenedSizeHist then
                "(none)"

            else
                String.join " "
                    (Dict.foldr (\size count acc -> (String.fromInt size ++ "->" ++ String.fromInt count) :: acc) [] stats.widenedSizeHist)

        kernelMissLine =
            if Dict.isEmpty stats.kernelMissHist then
                "(none)"

            else
                Dict.toList stats.kernelMissHist
                    |> List.sortBy (\( _, n ) -> negate n)
                    |> List.take 12
                    |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                    |> String.join " "

        -- Every set read-back falls in one of five buckets, which must sum to `setsZonked`.
        censusAt key =
            Maybe.withDefault 0 (Dict.get key stats.sigStats.argFlowCensus)

        ledgerK1 =
            Maybe.withDefault 0 (Dict.get 1 stats.sizeHist)

        ledgerKN =
            Dict.foldl
                (\size count acc ->
                    if size >= 2 then
                        acc + count

                    else
                        acc
                )
                0
                stats.sizeHist

        ledgerTop =
            censusAt "zc|all|poison" + censusAt "zc|all|edgeTop"

        -- The read-backs that gave an `LVar`.
        ledgerUnknown =
            censusAt "zc|all|flex" + censusAt "zc|all|edgeEmpty"

        ledgerSum =
            ledgerK1 + ledgerKN + stats.widenedBySize + ledgerTop + ledgerUnknown

        multiSetArrowHist =
            let
                h =
                    Dict.foldl (\_ ms acc -> Dict.insert (List.length ms) (1 + Maybe.withDefault 0 (Dict.get (List.length ms) acc)) acc) Dict.empty stats.sigStats.multiSetsByArrow
            in
            if Dict.isEmpty h then
                "(none)"

            else
                String.join " " (Dict.foldr (\k v acc -> (String.fromInt k ++ "->" ++ String.fromInt v) :: acc) [] h)

        -- Read-backs replayed when their item had finished (`Store.rezonkSettled`).
        settled =
            stats.sigStats.settled

        settledK1 =
            Maybe.withDefault 0 (Dict.get 1 settled.hist)

        settledKN =
            Dict.foldl
                (\size count acc ->
                    if size >= 2 then
                        acc + count

                    else
                        acc
                )
                0
                settled.hist

        settledSum =
            settledK1 + settledKN + settled.widenedBySize + settled.causeTop + settled.causeVar

        q =
            stats.sigStats.qShadow

        qi =
            stats.sigStats.qInfer

        qiDiverge =
            qi.divergeSuper + qi.divergeSub + qi.divergeTop + qi.divergeOther

        qInferLine =
            "Q-infer: constraints="
                ++ String.fromInt (qi.members + qi.tops + qi.edges)
                ++ " (members="
                ++ String.fromInt qi.members
                ++ " tops="
                ++ String.fromInt qi.tops
                ++ " edges="
                ++ String.fromInt qi.edges
                ++ ") units="
                ++ String.fromInt qi.items
                ++ " classes="
                ++ String.fromInt qi.classes
                ++ " agree="
                ++ String.fromInt qi.agree
                ++ " diverge="
                ++ String.fromInt qiDiverge
                ++ "(super="
                ++ String.fromInt qi.divergeSuper
                ++ " sub="
                ++ String.fromInt qi.divergeSub
                ++ "[merged="
                ++ String.fromInt qi.subMerged
                ++ " unseen="
                ++ String.fromInt qi.subUnseen
                ++ "] top="
                ++ String.fromInt qi.divergeTop
                ++ " other="
                ++ String.fromInt qi.divergeOther
                ++ ") | partition reaching="
                ++ String.fromInt qi.reaching
                ++ " internal="
                ++ String.fromInt qi.internal
                ++ "(agree="
                ++ String.fromInt qi.internAgree
                ++ " diverge="
                ++ String.fromInt qi.internDiverge
                ++ ") REPRODUCES="
                ++ (if qiDiverge == 0 then
                        "yes"

                    else
                        "NO"
                   )

        qDiverge =
            q.divergeSuper + q.divergeSub + q.divergeTop + q.divergeOther

        qDefined =
            q.classes - q.unresolved

        qLine =
            "Q-shadow: constraints="
                ++ String.fromInt (q.members + q.tops + q.edges)
                ++ " (members="
                ++ String.fromInt q.members
                ++ " tops="
                ++ String.fromInt q.tops
                ++ " edges="
                ++ String.fromInt q.edges
                ++ ") items="
                ++ String.fromInt q.items
                ++ " classes="
                ++ String.fromInt q.classes
                ++ " defined="
                ++ String.fromInt qDefined
                ++ " agree="
                ++ String.fromInt q.agree
                ++ " diverge="
                ++ String.fromInt qDiverge
                ++ "(super="
                ++ String.fromInt q.divergeSuper
                ++ " sub="
                ++ String.fromInt q.divergeSub
                ++ "[merged="
                ++ String.fromInt q.subMerged
                ++ " unseen="
                ++ String.fromInt q.subUnseen
                ++ "]"
                ++ " top="
                ++ String.fromInt q.divergeTop
                ++ " other="
                ++ String.fromInt q.divergeOther
                ++ ") unresolved="
                ++ String.fromInt q.unresolved
                ++ " edgeOnly="
                ++ String.fromInt q.edgeClasses
                ++ " scratchDropped="
                ++ String.fromInt q.scratchDropped
                ++ " | partition sigRoots="
                ++ String.fromInt q.sigRoots
                ++ " reaching="
                ++ String.fromInt q.reaching
                ++ " internal="
                ++ String.fromInt q.internal
                ++ "(agree="
                ++ String.fromInt q.internAgree
                ++ " diverge="
                ++ String.fromInt q.internDiverge
                ++ ")"
                ++ " REPRODUCES="
                ++ (if qDiverge == 0 then
                        "yes"

                    else
                        "NO"
                   )

        qSampleLines =
            String.join "\n" q.divergeSamples

        settledLine =
            "ledger-settled: k1="
                ++ String.fromInt settledK1
                ++ " kN="
                ++ String.fromInt settledKN
                ++ " overcap="
                ++ String.fromInt settled.widenedBySize
                ++ " top="
                ++ String.fromInt settled.causeTop
                ++ " var="
                ++ String.fromInt settled.causeVar
                ++ " total="
                ++ String.fromInt settled.zonked
                ++ " items="
                ++ String.fromInt settled.items
                ++ " RECONCILES="
                ++ (if settledSum == settled.zonked then
                        "yes"

                    else
                        "NO(" ++ String.fromInt settledSum ++ ")"
                   )
                ++ " MATCHES="
                ++ (if settled.zonked == stats.setsZonked then
                        "yes"

                    else
                        -- Scratch-store read-backs cannot be replayed; `scratchCalls` counts some.
                        "NO(inflight="
                            ++ String.fromInt stats.setsZonked
                            ++ " short="
                            ++ String.fromInt (stats.setsZonked - settled.zonked)
                            ++ " scratchCalls="
                            ++ String.fromInt settled.scratchDropped
                            ++ ")"
                   )
                ++ " dVar="
                ++ String.fromInt (settled.causeVar - ledgerUnknown)
                ++ " dK1="
                ++ String.fromInt (settledK1 - ledgerK1)
                ++ " dKN="
                ++ String.fromInt (settledKN - ledgerKN)

        -- Settled `LVar` arrows, by whether the same arrow gave a set in any replay.
        settledKnownElsewhere =
            Dict.foldl
                (\akey n ( known, unknown ) ->
                    if Dict.member akey settled.setArrows then
                        ( known + n, unknown )

                    else
                        ( known, unknown + n )
                )
                ( 0, 0 )
                settled.varArrows

        settledArrowLine =
            let
                ( known, unknown ) =
                    settledKnownElsewhere

                knownArrows =
                    Dict.foldl
                        (\akey _ n ->
                            if Dict.member akey settled.setArrows then
                                n + 1

                            else
                                n
                        )
                        0
                        settled.varArrows
            in
            "settled-var-arrows: varArrows="
                ++ String.fromInt (Dict.size settled.varArrows)
                ++ " setArrows="
                ++ String.fromInt (Dict.size settled.setArrows)
                ++ " attributed="
                ++ String.fromInt (known + unknown)
                ++ " ofVar="
                ++ String.fromInt settled.causeVar
                ++ " knownElsewhere="
                ++ String.fromInt known
                ++ "/"
                ++ String.fromInt knownArrows
                ++ "arr unknownEverywhere="
                ++ String.fromInt unknown
                ++ "/"
                ++ String.fromInt (Dict.size settled.varArrows - knownArrows)
                ++ "arr"

        -- One count per arrow of each type in the pruned registry, however often it was read.
        coverage =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( _, monoType ) ->
                            Mono.annoCoverage monoType acc

                        Nothing ->
                            acc
                )
                Mono.emptyAnnoCoverage
                g.registry.reverseMapping

        coverageLine =
            let
                concrete =
                    coverage.k1 + coverage.kN

                -- An `LPartial` is counted as a position but not as covered.
                positions =
                    concrete + coverage.var + coverage.top + coverage.part + coverage.row
            in
            "coverage: positions="
                ++ String.fromInt positions
                ++ " k1="
                ++ String.fromInt coverage.k1
                ++ " kN="
                ++ String.fromInt coverage.kN
                ++ " var="
                ++ String.fromInt coverage.var
                ++ " top="
                ++ String.fromInt coverage.top
                ++ " part="
                ++ String.fromInt coverage.part
                ++ " row="
                ++ String.fromInt coverage.row
                ++ " coveredBp="
                ++ String.fromInt
                    (if positions == 0 then
                        0

                     else
                        (10000 * concrete) // positions
                    )

        -- One `pos|` row per arrow: global, path, annotation form, registry index.
        memberKeyOf =
            Kv.foldUnordered (\k mid acc -> Dict.insert mid (Engine.memberKeyToString k) acc) Dict.empty sFinal.lssMemberTable.byKey

        posWalk path monoType acc =
            case monoType of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case anno of
                                Mono.LSet [ m ] ->
                                    ( path
                                      -- `|` in a member key becomes `;`, keeping five fields per row.
                                    , "k1:"
                                        ++ (case Dict.get m memberKeyOf of
                                                Just mk ->
                                                    String.replace "|" ";" mk

                                                Nothing ->
                                                    "m" ++ String.fromInt m
                                           )
                                    )
                                        :: acc

                                Mono.LSet _ ->
                                    ( path, "kN" ) :: acc

                                Mono.LPartial ms ->
                                    ( path, "part@" ++ String.fromInt (List.length ms) ) :: acc

                                Mono.LVar vn ->
                                    ( path, "var@" ++ String.fromInt vn ) :: acc

                                Mono.LTop tpK ->
                                    ( path, "top@" ++ Mono.topKindLabel tpK ) :: acc

                        accR =
                            posWalk (path ++ "/r") (Hash.value result) acc1
                    in
                    List.foldl
                        (\( i, a ) accA ->
                            posWalk (path ++ "/a" ++ String.fromInt i) (Hash.value a) accA
                        )
                        accR
                        (List.indexedMap Tuple.pair args)

                Mono.MList inner ->
                    posWalk (path ++ "/l") (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl
                        (\( i, e ) accE ->
                            posWalk (path ++ "/t" ++ String.fromInt i) (Hash.value e) accE
                        )
                        acc
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl (\fname t a -> posWalk (path ++ "/f:" ++ fname) (Hash.value t) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl
                        (\( i, a ) accA ->
                            posWalk (path ++ "/c" ++ String.fromInt i) (Hash.value a) accA
                        )
                        acc
                        (List.indexedMap Tuple.pair args)

                _ ->
                    acc

        posRows =
            Tuple.second
                (Array.foldl
                    (\entry ( idx, acc ) ->
                        case entry of
                            Just ( key, monoType ) ->
                                let
                                    gname =
                                        case key of
                                            Mono.Global _ n ->
                                                n

                                            _ ->
                                                "?"

                                    -- An `LVar` number is only meaningful within the type it was read from.
                                    qualify kind =
                                        if String.startsWith "var@" kind then
                                            "var@" ++ String.fromInt idx ++ "." ++ String.dropLeft 4 kind

                                        else
                                            kind
                                in
                                ( idx + 1
                                , List.map (\( pth, kind ) -> "pos|" ++ gname ++ "|" ++ pth ++ "|" ++ qualify kind ++ "|" ++ String.fromInt idx)
                                    (posWalk "" monoType [])
                                    ++ acc
                                )

                            Nothing ->
                                ( idx + 1, acc )
                    )
                    ( 0, [] )
                    g.registry.reverseMapping
                )

        posLine =
            String.join "\n" (List.sort posRows)

        varfixComparableGlobals =
            List.foldl
                (\vfG acc -> Dict.insert (TOpt.toComparableGlobal vfG) vfG acc)
                Dict.empty
                (Engine.nodeGlobals sFinal.env)

        -- The global and arguments supplied, for a `p|`, `g|` or `c|` member.
        varfixPapable mid =
            case Dict.get mid memberKeyOf of
                Nothing ->
                    Nothing

                Just mkey ->
                    case String.split "|" mkey of
                        "p" :: gstr :: dstr :: _ ->
                            Maybe.map2 Tuple.pair
                                (Dict.get gstr varfixComparableGlobals)
                                (String.toInt dstr)

                        "g" :: gstr :: _ ->
                            Maybe.map (\vfG -> ( vfG, 0 )) (Dict.get gstr varfixComparableGlobals)

                        "c" :: gstr :: _ ->
                            Maybe.map (\vfG -> ( vfG, 0 )) (Dict.get gstr varfixComparableGlobals)

                        _ ->
                            Nothing

        -- Set arrows whose result is an `LVar`: 0 successor writable, 1 past arity, 2 no successor.
        varfixWalk rowG t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        accCand =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet ms, Mono.MFunction (Mono.LVar _) _ _ ) ->
                                    let
                                        j =
                                            List.length args

                                        verdict m =
                                            case varfixPapable m of
                                                Nothing ->
                                                    2

                                                Just ( vfG, d ) ->
                                                    if d + j < LssInfer.declaredArityOf vfG sFinal then
                                                        0

                                                    else
                                                        1

                                        worst =
                                            List.foldl (\m w -> max w (verdict m)) 0 ms
                                    in
                                    if worst == 0 then
                                        if List.length ms == 1 then
                                            { acc
                                                | would1 = acc.would1 + 1
                                                , byG = Dict.update rowG (\c -> Just (1 + Maybe.withDefault 0 c)) acc.byG
                                            }

                                        else
                                            { acc
                                                | wouldN = acc.wouldN + 1
                                                , byG = Dict.update rowG (\c -> Just (1 + Maybe.withDefault 0 c)) acc.byG
                                            }

                                    else if worst == 1 then
                                        { acc | beyond = acc.beyond + 1 }

                                    else
                                        { acc | noSucc = acc.noSucc + 1 }

                                _ ->
                                    acc
                    in
                    varfixWalk rowG (Hash.value result) (List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) accCand args)

                Mono.MList inner ->
                    varfixWalk rowG (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft a -> varfixWalk rowG (Hash.value ft) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) acc args

                _ ->
                    acc

        -- The `LVar` slots, in rows with a ⊤, that an ungated union over constructor rows would fill.
        varfixIsCtor rowKey =
            case rowKey of
                Mono.Global _ _ ->
                    case Engine.nodeOfMono rowKey sFinal.env of
                        Just (TOpt.Ctor _ _ _) ->
                            True

                        Just (TOpt.Box _) ->
                            True

                        _ ->
                            False

                _ ->
                    False

        varfixGname rowKey =
            case rowKey of
                Mono.Global _ vfName ->
                    vfName

                _ ->
                    "?"

        varfixCtorUnions =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( rowKey, mt ) ->
                            if varfixIsCtor rowKey then
                                Dict.update (varfixGname rowKey)
                                    (\v ->
                                        Just
                                            (case v of
                                                Just u ->
                                                    Mono.enrichAnnotations u mt

                                                Nothing ->
                                                    mt
                                            )
                                    )
                                    acc

                            else
                                acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        varfixCountFlips ta tb =
            case ( ta, tb ) of
                ( Mono.MFunction annoA argsA resA, Mono.MFunction annoB argsB resB ) ->
                    (case ( annoA, annoB ) of
                        ( Mono.LVar _, Mono.LSet _ ) ->
                            1

                        _ ->
                            0
                    )
                        + varfixCountFlips (Hash.value resA) (Hash.value resB)
                        + List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) argsA argsB)

                ( Mono.MList xa, Mono.MList xb ) ->
                    varfixCountFlips (Hash.value xa) (Hash.value xb)

                ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
                    List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) (Mono.tupleToList xsa) (Mono.tupleToList xsb))

                ( Mono.MRecord fa, Mono.MRecord fb ) ->
                    Dict.foldl
                        (\fk fta n ->
                            n
                                + (case Dict.get fk fb of
                                    Just ftb ->
                                        varfixCountFlips (Hash.value fta) (Hash.value ftb)

                                    Nothing ->
                                        0
                                  )
                        )
                        0
                        fa

                ( Mono.MCustom _ _ xsa, Mono.MCustom _ _ xsb ) ->
                    List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) xsa xsb)

                _ ->
                    0

        varfixLine =
            let
                mA =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    varfixWalk (varfixGname rowKey) mt acc

                                Nothing ->
                                    acc
                        )
                        { would1 = 0, wouldN = 0, beyond = 0, noSucc = 0, byG = Dict.empty }
                        g.registry.reverseMapping

                flips =
                    Array.foldl
                        (\entry n ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    if varfixIsCtor rowKey && Mono.hasTopAnno mt then
                                        case Dict.get (varfixGname rowKey) varfixCtorUnions of
                                            Just u ->
                                                n + varfixCountFlips mt (Mono.enrichAnnotations mt u)

                                            Nothing ->
                                                n

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        g.registry.reverseMapping

                topG =
                    Dict.toList mA.byG
                        |> List.sortBy (\( _, n ) -> negate n)
                        |> List.take 10
                        |> List.map (\( gn, n ) -> gn ++ "=" ++ String.fromInt n)
                        |> String.join " "
            in
            "varfix: mA|would1="
                ++ String.fromInt mA.would1
                ++ " mA|wouldN="
                ++ String.fromInt mA.wouldN
                ++ " mA|beyond="
                ++ String.fromInt mA.beyond
                ++ " mA|noSucc="
                ++ String.fromInt mA.noSucc
                ++ " hazard|fixBvarflip="
                ++ String.fromInt flips
                ++ "\nvarfixg: "
                ++ topG

        -- For each `LVar` under a set arrow: could the set's members' rows or closures fill it?
        vf3RowsByG =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( Mono.Global vHome vName, mt ) ->
                            Dict.update (TOpt.toComparableGlobal (TOpt.Global vHome vName))
                                (\v -> Just (mt :: Maybe.withDefault [] v))
                                acc

                        _ ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        vf3EmptyCell =
            { top = False, var = False, varShared = False, sets = Nothing }

        -- `LVar` ids met under an argument; one also met result-side is a parameter passed through.
        vf3ArgIds underArg t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case ( underArg, anno ) of
                                ( True, Mono.LVar n ) ->
                                    Dict.insert n () acc

                                _ ->
                                    acc
                    in
                    List.foldl (\a aa -> vf3ArgIds True (Hash.value a) aa) (vf3ArgIds underArg (Hash.value result) acc1) args

                Mono.MList inner ->
                    vf3ArgIds underArg (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\e aa -> vf3ArgIds underArg (Hash.value e) aa) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft aa -> vf3ArgIds underArg (Hash.value ft) aa) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a aa -> vf3ArgIds underArg (Hash.value a) aa) acc args

                _ ->
                    acc

        vf3CellWalk argIds path t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            Dict.update path
                                (\v ->
                                    let
                                        c =
                                            Maybe.withDefault vf3EmptyCell v
                                    in
                                    Just
                                        (case anno of
                                            Mono.LTop _ ->
                                                { c | top = True }

                                            Mono.LVar n ->
                                                { c | var = True, varShared = c.varShared || Dict.member n argIds }

                                            Mono.LPartial _ ->
                                                { c | var = True }

                                            Mono.LSet ms ->
                                                { c | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] c.sets)) }
                                        )
                                )
                                acc

                        accR =
                            vf3CellWalk argIds (path ++ "/r") (Hash.value result) acc1
                    in
                    List.foldl (\( i, a ) aa -> vf3CellWalk argIds (path ++ "/a" ++ String.fromInt i) (Hash.value a) aa)
                        accR
                        (List.indexedMap Tuple.pair args)

                Mono.MList inner ->
                    vf3CellWalk argIds (path ++ "/l") (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\( i, e ) aa -> vf3CellWalk argIds (path ++ "/t" ++ String.fromInt i) (Hash.value e) aa)
                        acc
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl (\fn ft aa -> vf3CellWalk argIds (path ++ "/f:" ++ fn) (Hash.value ft) aa) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\( i, a ) aa -> vf3CellWalk argIds (path ++ "/c" ++ String.fromInt i) (Hash.value a) aa)
                        acc
                        (List.indexedMap Tuple.pair args)

                _ ->
                    acc

        vf3MergeCell ca cb =
            { top = ca.top || cb.top
            , var = ca.var || cb.var
            , varShared = ca.varShared || cb.varShared
            , sets =
                case ( ca.sets, cb.sets ) of
                    ( Just xs, Just ys ) ->
                        Just (Mono.unionSortedInts xs ys)

                    ( Just xs, Nothing ) ->
                        Just xs

                    ( Nothing, s ) ->
                        s
            }

        vf3MergeMaps a b =
            Dict.foldl
                (\k cell d -> Dict.update k (\v -> Just (vf3MergeCell (Maybe.withDefault vf3EmptyCell v) cell)) d)
                a
                b

        -- The path in a row of `X` where a `p|X|k` value's own type starts, after `k` arguments.
        vf3AlignPrefix t k prefix =
            if k <= 0 then
                Just ( prefix, False )

            else
                case t of
                    Mono.MFunction _ args result ->
                        let
                            j =
                                List.length args
                        in
                        if k >= j then
                            vf3AlignPrefix (Hash.value result) (k - j) (prefix ++ "/r")

                        else
                            Just ( prefix, True )

                    _ ->
                        Nothing

        -- The cells of `gstr`'s rows as seen by a value with `k` arguments supplied, cached.
        vf3OffsetFor gstr k cache0 =
            let
                ck =
                    gstr ++ "#" ++ String.fromInt k
            in
            case Dict.get ck cache0 of
                Just cached ->
                    ( cached, cache0 )

                Nothing ->
                    let
                        built =
                            case Dict.get gstr vf3RowsByG of
                                Nothing ->
                                    Err "headNoRows"

                                Just rows ->
                                    List.foldl
                                        (\row acc ->
                                            case acc of
                                                Err e ->
                                                    Err e

                                                Ok ( cm, partial ) ->
                                                    case vf3AlignPrefix row k "" of
                                                        Nothing ->
                                                            Err "alignFail"

                                                        Just ( prefix, isPartial ) ->
                                                            let
                                                                plen =
                                                                    String.length prefix

                                                                rekeyed =
                                                                    Dict.foldl
                                                                        (\key cell d ->
                                                                            if String.startsWith prefix key then
                                                                                Dict.insert (String.dropLeft plen key) cell d

                                                                            else
                                                                                d
                                                                        )
                                                                        Dict.empty
                                                                        (vf3CellWalk (vf3ArgIds False row Dict.empty) "" row Dict.empty)
                                                            in
                                                            Ok ( vf3MergeMaps cm rekeyed, partial || isPartial )
                                        )
                                        (Ok ( Dict.empty, False ))
                                        rows
                    in
                    ( built, Dict.insert ck built cache0 )

        -- Closure body cells by member, as `SettleInputs.ofParts` builds them, with pass-through marked.
        vf3RecordLambda info body t acc =
            case info.lssMember of
                Just mid ->
                    let
                        bodyType =
                            Mono.typeOf body

                        argIds =
                            vf3ArgIds False t (vf3ArgIds False bodyType Dict.empty)

                        cells =
                            vf3CellWalk argIds "/r" bodyType Dict.empty
                    in
                    Dict.update mid
                        (\v ->
                            Just
                                (case v of
                                    Just cur ->
                                        vf3MergeMaps cur cells

                                    Nothing ->
                                        cells
                                )
                        )
                        acc

                Nothing ->
                    acc

        vf3DeciderExprs d acc =
            case d of
                Mono.Leaf (Mono.Inline e) ->
                    e :: acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ success failure ->
                    vf3DeciderExprs failure (vf3DeciderExprs success acc)

                Mono.FanOut _ tests fallback ->
                    vf3DeciderExprs fallback
                        (List.foldl (\( _, dd ) aa -> vf3DeciderExprs dd aa) acc (NE.toList tests))

        vf3ExprClosures e acc =
            case e of
                Mono.MonoClosure info body t ->
                    vf3ExprClosures body (vf3RecordLambda info body t acc)

                Mono.MonoList _ items _ ->
                    List.foldl vf3ExprClosures acc items

                Mono.MonoCall _ f args _ _ ->
                    List.foldl vf3ExprClosures (vf3ExprClosures f acc) args

                Mono.MonoTailCall _ entries _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) acc entries

                Mono.MonoIf branches final _ ->
                    vf3ExprClosures final
                        (List.foldl (\( c, th ) aa -> vf3ExprClosures th (vf3ExprClosures c aa)) acc branches)

                Mono.MonoLet def body _ ->
                    vf3ExprClosures body
                        (case def of
                            Mono.MonoDef _ bound ->
                                vf3ExprClosures bound acc

                            Mono.MonoTailDef _ _ bound ->
                                vf3ExprClosures bound acc
                        )

                Mono.MonoDestruct _ inner _ ->
                    vf3ExprClosures inner acc

                Mono.MonoCase _ _ decider branches _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa)
                        (List.foldl vf3ExprClosures acc (vf3DeciderExprs decider []))
                        branches

                Mono.MonoRecordCreate fields _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) acc fields

                Mono.MonoRecordAccess inner _ _ ->
                    vf3ExprClosures inner acc

                Mono.MonoRecordUpdate inner updates _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) (vf3ExprClosures inner acc) updates

                Mono.MonoTupleCreate _ items _ ->
                    List.foldl vf3ExprClosures acc (Mono.tupleToList items)

                _ ->
                    acc

        vf3SettleInputs =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just (Mono.MonoDefine expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoTailFunc _ expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoPortIncoming expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoPortOutgoing expr _) ->
                            vf3ExprClosures expr acc

                        _ ->
                            acc
                )
                Dict.empty
                g.nodes

        -- Which kind of member supplied the cells: "" global or constructor, "p"/"pp", "l", or "mix".
        vf3TagJoin mtag t =
            case mtag of
                Nothing ->
                    Just t

                Just cur ->
                    if cur == t then
                        mtag

                    else
                        Just "mix"

        vf3AddRows gstr k cm mtag c0 =
            case vf3OffsetFor gstr k c0 of
                ( Err e, c1 ) ->
                    ( Err e, c1 )

                ( Ok ( rowCells, isPartial ), c1 ) ->
                    ( Ok
                        ( vf3MergeMaps cm rowCells
                        , vf3TagJoin mtag
                            (if k == 0 then
                                ""

                             else if isPartial then
                                "pp"

                             else
                                "p"
                            )
                        )
                    , c1
                    )

        vf3HeadCtx ms cache0 =
            let
                ( res, cacheEnd ) =
                    List.foldl
                        (\m ( acc, c ) ->
                            case acc of
                                Err e ->
                                    ( Err e, c )

                                Ok ( cm, mtag ) ->
                                    case Dict.get m memberKeyOf of
                                        Nothing ->
                                            ( Err "otherHead", c )

                                        Just mkey ->
                                            case String.split "|" mkey of
                                                "g" :: gstr :: _ ->
                                                    vf3AddRows gstr 0 cm mtag c

                                                "c" :: gstr :: _ ->
                                                    vf3AddRows gstr 0 cm mtag c

                                                "p" :: gstr :: dstr :: _ ->
                                                    case String.toInt dstr of
                                                        Just d ->
                                                            vf3AddRows gstr d cm mtag c

                                                        Nothing ->
                                                            ( Err "otherHead", c )

                                                "l" :: _ ->
                                                    case Dict.get m vf3SettleInputs of
                                                        Just lcells ->
                                                            ( Ok ( vf3MergeMaps cm lcells, vf3TagJoin mtag "l" ), c )

                                                        Nothing ->
                                                            ( Err "lNoRecord", c )

                                                _ ->
                                                    ( Err "otherHead", c )
                        )
                        ( Ok ( Dict.empty, Nothing ), cache0 )
                        ms
            in
            ( Result.map (\( cm, mtag ) -> ( cm, Maybe.withDefault "" mtag )) res, cacheEnd )

        vf3Bump cls tally =
            { tally | cls = Dict.update cls (\v -> Just (1 + Maybe.withDefault 0 v)) tally.cls }

        vf3Scan rowG t ctx ( tally, cache ) =
            case t of
                Mono.MFunction anno args result ->
                    let
                        tally1 =
                            case anno of
                                Mono.LVar _ ->
                                    case ctx of
                                        Nothing ->
                                            vf3Bump "noHead" tally

                                        Just ( Err cls, _ ) ->
                                            vf3Bump cls tally

                                        Just ( Ok ( cm, tag ), rp ) ->
                                            case Dict.get rp cm of
                                                Nothing ->
                                                    vf3Bump (tag ++ "shapeMiss") tally

                                                Just cell ->
                                                    if cell.top then
                                                        vf3Bump (tag ++ "contamTop") tally

                                                    else if cell.var then
                                                        -- Shared: the same variable also appears under an argument of the row.
                                                        vf3Bump
                                                            (tag
                                                                ++ (if cell.varShared then
                                                                        "contamVarShared"

                                                                    else
                                                                        "contamVarIso"
                                                                   )
                                                            )
                                                            tally

                                                    else
                                                        case cell.sets of
                                                            Just _ ->
                                                                let
                                                                    t2 =
                                                                        vf3Bump (tag ++ "would") tally
                                                                in
                                                                { t2 | byG = Dict.update (tag ++ "|" ++ rowG) (\v -> Just (1 + Maybe.withDefault 0 v)) t2.byG }

                                                            Nothing ->
                                                                vf3Bump (tag ++ "noInfo") tally

                                _ ->
                                    tally

                        ( resultCtx, cache1 ) =
                            case anno of
                                Mono.LSet ms ->
                                    let
                                        ( r, c ) =
                                            vf3HeadCtx ms cache
                                    in
                                    ( Just ( r, "/r" ), c )

                                _ ->
                                    ( Maybe.map (\( r, p ) -> ( r, p ++ "/r" )) ctx, cache )

                        acc2 =
                            vf3Scan rowG (Hash.value result) resultCtx ( tally1, cache1 )
                    in
                    List.foldl (\a aa -> vf3Scan rowG (Hash.value a) Nothing aa) acc2 args

                Mono.MList inner ->
                    vf3Scan rowG (Hash.value inner) (Maybe.map (\( r, p ) -> ( r, p ++ "/l" )) ctx) ( tally, cache )

                Mono.MTuple elems ->
                    List.foldl
                        (\( i, e ) aa -> vf3Scan rowG (Hash.value e) (Maybe.map (\( r, p ) -> ( r, p ++ "/t" ++ String.fromInt i )) ctx) aa)
                        ( tally, cache )
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl
                        (\fn ft aa -> vf3Scan rowG (Hash.value ft) (Maybe.map (\( r, p ) -> ( r, p ++ "/f:" ++ fn )) ctx) aa)
                        ( tally, cache )
                        fields

                Mono.MCustom _ _ args ->
                    List.foldl
                        (\( i, a ) aa -> vf3Scan rowG (Hash.value a) (Maybe.map (\( r, p ) -> ( r, p ++ "/c" ++ String.fromInt i )) ctx) aa)
                        ( tally, cache )
                        (List.indexedMap Tuple.pair args)

                _ ->
                    ( tally, cache )

        -- Singleton `l|` arrows whose result is still an `LVar`, by the closure's parameter count.
        m2Homes =
            SettleInputs.ofParts (Contribution.ofNodes g.nodes)

        m2StageWalk t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet [ m ], Mono.MFunction (Mono.LVar _) _ _ ) ->
                                    case Dict.get m memberKeyOf of
                                        Just mk ->
                                            if String.startsWith "l|" mk then
                                                case Dict.get m m2Homes of
                                                    Just home ->
                                                        case home.arity of
                                                            Just a2 ->
                                                                if a2 >= 2 then
                                                                    { acc | stageVar = acc.stageVar + 1 }

                                                                else
                                                                    { acc | bodyVar = acc.bodyVar + 1 }

                                                            Nothing ->
                                                                { acc | arityMix = acc.arityMix + 1 }

                                                    Nothing ->
                                                        { acc | noHome = acc.noHome + 1 }

                                            else
                                                acc

                                        Nothing ->
                                            acc

                                _ ->
                                    acc
                    in
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) (m2StageWalk (Hash.value result) acc1) args

                Mono.MList inner ->
                    m2StageWalk (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft a -> m2StageWalk (Hash.value ft) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) acc args

                _ ->
                    acc

        m2StageLine =
            let
                t =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( _, mt ) ->
                                    m2StageWalk mt acc

                                Nothing ->
                                    acc
                        )
                        { stageVar = 0, bodyVar = 0, arityMix = 0, noHome = 0 }
                        g.registry.reverseMapping
            in
            "m2stage: stageVar="
                ++ String.fromInt t.stageVar
                ++ " bodyVar="
                ++ String.fromInt t.bodyVar
                ++ " arityMix="
                ++ String.fromInt t.arityMix
                ++ " noHome="
                ++ String.fromInt t.noHome

        varfix3Line =
            let
                ( vf3T, _ ) =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    vf3Scan
                                        (case rowKey of
                                            Mono.Global _ vf3n ->
                                                vf3n

                                            _ ->
                                                "?"
                                        )
                                        mt
                                        Nothing
                                        acc

                                Nothing ->
                                    acc
                        )
                        ( { cls = Dict.empty, byG = Dict.empty }, Dict.empty )
                        g.registry.reverseMapping

                clsLine =
                    Dict.toList vf3T.cls
                        |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                        |> String.join " "

                gLine =
                    Dict.toList vf3T.byG
                        |> List.sortBy (\( _, n ) -> negate n)
                        |> List.take 12
                        |> List.map (\( gn, n ) -> gn ++ "=" ++ String.fromInt n)
                        |> String.join " "
            in
            "varfix3: "
                ++ clsLine
                ++ "\nvarfix3g: "
                ++ gLine
                ++ "\nvarlam: midsRecorded="
                ++ String.fromInt (Dict.size vf3SettleInputs)
                ++ " withArrowResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            if Dict.member "/r" cm then
                                n + 1

                            else
                                n
                        )
                        0
                        vf3SettleInputs
                    )
                ++ " cleanResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            case Dict.get "/r" cm of
                                Just cell ->
                                    if not cell.top && not cell.var && cell.sets /= Nothing then
                                        n + 1

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        vf3SettleInputs
                    )
                ++ " contamResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            case Dict.get "/r" cm of
                                Just cell ->
                                    if cell.top || cell.var then
                                        n + 1

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        vf3SettleInputs
                    )

        -- Each remaining `LVar` position against its global's signature: trivial, or fewer arrows.
        sigArrowCountOf t n =
            case t of
                Mono.MFunction _ args result ->
                    List.foldl (\a acc -> sigArrowCountOf (Hash.value a) acc)
                        (sigArrowCountOf (Hash.value result) (n + 1))
                        args

                Mono.MList inner ->
                    sigArrowCountOf (Hash.value inner) n

                Mono.MTuple elems ->
                    List.foldl (\e acc -> sigArrowCountOf (Hash.value e) acc) n (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft acc -> sigArrowCountOf (Hash.value ft) acc) n fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a acc -> sigArrowCountOf (Hash.value a) acc) n args

                _ ->
                    n

        sigVarCountOf t n =
            case t of
                Mono.MFunction anno args result ->
                    List.foldl (\a acc -> sigVarCountOf (Hash.value a) acc)
                        (sigVarCountOf (Hash.value result)
                            (case anno of
                                Mono.LVar _ ->
                                    n + 1

                                _ ->
                                    n
                            )
                        )
                        args

                Mono.MList inner ->
                    sigVarCountOf (Hash.value inner) n

                Mono.MTuple elems ->
                    List.foldl (\e acc -> sigVarCountOf (Hash.value e) acc) n (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft acc -> sigVarCountOf (Hash.value ft) acc) n fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a acc -> sigVarCountOf (Hash.value a) acc) n args

                _ ->
                    n

        sigfactLine =
            let
                tallied =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( Mono.Global sfHome sfName, mt ) ->
                                    let
                                        nvar =
                                            sigVarCountOf mt 0
                                    in
                                    if nvar == 0 then
                                        acc

                                    else
                                        let
                                            nRowArrows =
                                                sigArrowCountOf mt 0

                                            bump k n a =
                                                Dict.update k (\v -> Just (n + Maybe.withDefault 0 v)) a

                                            perG =
                                                Dict.update sfName
                                                    (\v ->
                                                        let
                                                            cur =
                                                                Maybe.withDefault { vars = 0, rows = 0 } v
                                                        in
                                                        Just { vars = cur.vars + nvar, rows = cur.rows + 1 }
                                                    )
                                                    acc.perG
                                        in
                                        case Maybe.andThen (\gid -> Engine.lssSignatureOf gid sFinal) (Engine.globalIdOf (TOpt.Global sfHome sfName) sFinal) of
                                            Nothing ->
                                                { acc | cells = bump "noSig" nvar acc.cells, perG = perG }

                                            Just sig ->
                                                let
                                                    nSigArrows =
                                                        Array.length sig.arrows

                                                    factArrows =
                                                        Array.foldl
                                                            (\f n ->
                                                                if f.members /= [] || f.top then
                                                                    n + 1

                                                                else
                                                                    n
                                                            )
                                                            0
                                                            sig.arrows

                                                    shapeTag =
                                                        if nRowArrows > nSigArrows then
                                                            "|extra"

                                                        else
                                                            "|eq"

                                                    sigTag =
                                                        if sig.trivial then
                                                            "trivial"

                                                        else
                                                            "facts"

                                                    cells1 =
                                                        bump (sigTag ++ shapeTag) nvar acc.cells

                                                    cells2 =
                                                        if not sig.trivial && List.isEmpty sig.residual then
                                                            bump "factsNoQ" nvar cells1

                                                        else
                                                            cells1

                                                    cells3 =
                                                        if not sig.trivial && factArrows == 0 then
                                                            bump "factsRepOnly" nvar cells2

                                                        else
                                                            cells2
                                                in
                                                { acc | cells = cells3, perG = perG }

                                Just ( Mono.Accessor _, mt ) ->
                                    let
                                        nvar =
                                            sigVarCountOf mt 0
                                    in
                                    if nvar == 0 then
                                        acc

                                    else
                                        { acc
                                            | cells =
                                                Dict.update "accessorRow"
                                                    (\v -> Just (nvar + Maybe.withDefault 0 v))
                                                    acc.cells
                                        }

                                Nothing ->
                                    acc
                        )
                        { cells = Dict.empty, perG = Dict.empty }
                        g.registry.reverseMapping

                cellsLine =
                    Dict.toList tallied.cells
                        |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                        |> String.join " "

                topLine =
                    Dict.toList tallied.perG
                        |> List.sortBy (\( _, r ) -> negate r.vars)
                        |> List.take 10
                        |> List.map
                            (\( gn, r ) ->
                                let
                                    -- Detail comes from the signature with the smallest global key
                                    -- ending in the name, whatever order the fold takes (here
                                    -- global id order).
                                    sigDesc =
                                        Array.foldl
                                            (\maybeSig ( gid, ( bestKey, found ) as best ) ->
                                                ( gid + 1
                                                , case ( maybeSig, GlobalIds.globalAt gid sFinal.globalIds ) of
                                                    ( Just sig, Just (Mono.Global kHome kName) ) ->
                                                        let
                                                            key =
                                                                TOpt.toComparableGlobal (TOpt.Global kHome kName)
                                                        in
                                                        if String.endsWith ("." ++ gn) key && (found == "" || key < bestKey) then
                                                            ( key
                                                            , (if sig.trivial then
                                                                "triv"

                                                               else
                                                                "facts"
                                                              )
                                                                ++ ":"
                                                                ++ String.fromInt (Array.length sig.arrows)
                                                                ++ "a/"
                                                                ++ String.fromInt (List.length sig.residual)
                                                                ++ "q"
                                                            )

                                                        else
                                                            best

                                                    _ ->
                                                        best
                                                )
                                            )
                                            ( 0, ( "", "" ) )
                                            sFinal.lssSignatures
                                            |> Tuple.second
                                            |> Tuple.second
                                in
                                gn
                                    ++ "="
                                    ++ String.fromInt r.vars
                                    ++ "("
                                    ++ (if sigDesc == "" then
                                            "noSig"

                                        else
                                            sigDesc
                                       )
                                    ++ ")"
                            )
                        |> String.join " "
            in
            "sigfact: " ++ cellsLine ++ "\nsigfactg: " ++ topLine

        -- Each ⊤ position of the final registry, classified by the kind of node its global is.
        topSiteClassOf key =
            case key of
                Mono.Global tsHome tsName ->
                    topSiteClassOfGlobal (TOpt.Global tsHome tsName)

                _ ->
                    "accessor"

        topSiteClassOfGlobal tsGlobal =
            case Engine.nodeOf tsGlobal sFinal.env of
                Nothing ->
                    "none"

                Just node ->
                    case LssInfer.kernelAliasOf tsGlobal sFinal of
                        Just ( kPrefix, kHome, kName ) ->
                            if licensedKernelAliasNode node sFinal then
                                "licAlias"

                            else
                                case KernelSetFacts.factFor kPrefix kHome kName of
                                    Just _ ->
                                        "refAlias"

                                    Nothing ->
                                        "unlicAlias"

                        Nothing ->
                            case node of
                                TOpt.Define _ _ _ ->
                                    "elm"

                                TOpt.TrackedDefine _ _ _ _ ->
                                    "elm"

                                TOpt.Cycle _ _ _ _ ->
                                    "cycle"

                                TOpt.Ctor _ _ _ ->
                                    "ctor"

                                TOpt.Enum _ _ ->
                                    "ctor"

                                TOpt.Box _ ->
                                    "ctor"

                                TOpt.Manager ->
                                    "manager"

                                TOpt.PortIncoming _ ->
                                    "port"

                                TOpt.PortOutgoing _ ->
                                    "port"

                                TOpt.Link target ->
                                    topSiteClassOfGlobal target

        topPosClassOf pth =
            if pth == "" then
                "head"

            else if List.all (\seg -> seg == "r") (List.filter (\x -> x /= "") (String.split "/" pth)) then
                "spine"

            else
                "nested"

        topSiteAndKindCounts =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case List.filter (\( _, kind ) -> String.startsWith "top" kind) (posWalk "" monoType []) of
                                [] ->
                                    acc

                                tops ->
                                    let
                                        cls =
                                            topSiteClassOf key
                                    in
                                    List.foldl
                                        (\( pth, kindTag ) ( accSite, accKind ) ->
                                            let
                                                kindLabel =
                                                    String.dropLeft 4 kindTag

                                                bump k d =
                                                    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d
                                            in
                                            ( bump (cls ++ "|" ++ topPosClassOf pth) accSite
                                            , bump (kindLabel ++ "|" ++ cls) accKind
                                            )
                                        )
                                        acc
                                        tops

                        Nothing ->
                            acc
                )
                ( Dict.empty, Dict.empty )
                g.registry.reverseMapping

        -- Each ⊤ in a constructor row, against what the union of that constructor's rows holds.
        ctorGlobalKeyOf key =
            case key of
                Mono.Global cgHome cgName ->
                    if topSiteClassOf key == "ctor" then
                        Just (TOpt.toComparableGlobal (TOpt.Global cgHome cgName))

                    else
                        Nothing

                _ ->
                    Nothing

        ctorUnions =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case ctorGlobalKeyOf key of
                                Just gk ->
                                    Dict.update gk
                                        (\v ->
                                            Just
                                                (case v of
                                                    Just u ->
                                                        Mono.enrichAnnotations u monoType

                                                    Nothing ->
                                                        monoType
                                                )
                                        )
                                        acc

                                Nothing ->
                                    acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        destrBendCounts =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case ctorGlobalKeyOf key of
                                Just gk ->
                                    case Dict.get gk ctorUnions of
                                        Just u ->
                                            countTopCells monoType u acc

                                        Nothing ->
                                            acc

                                Nothing ->
                                    acc

                        Nothing ->
                            acc
                )
                ( 0, 0, 0 )
                g.registry.reverseMapping

        countTopCells a b acc =
            case ( a, b ) of
                ( Mono.MFunction annoA argsA retA, Mono.MFunction annoB argsB retB ) ->
                    if List.length argsA == List.length argsB then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac)
                            (countTopCells (Hash.value retA) (Hash.value retB) (countTopCell annoA annoB acc))
                            (List.map2 Tuple.pair argsA argsB)

                    else
                        acc

                ( Mono.MList xa, Mono.MList xb ) ->
                    countTopCells (Hash.value xa) (Hash.value xb) acc

                ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
                    if Mono.tupleArity xsa == Mono.tupleArity xsb then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac) acc (List.map2 Tuple.pair (Mono.tupleToList xsa) (Mono.tupleToList xsb))

                    else
                        acc

                ( Mono.MRecord fa, Mono.MRecord fb ) ->
                    Dict.foldl
                        (\k va ac ->
                            case Dict.get k fb of
                                Just vb ->
                                    countTopCells (Hash.value va) (Hash.value vb) ac

                                Nothing ->
                                    ac
                        )
                        acc
                        fa

                ( Mono.MCustom _ _ xsa, Mono.MCustom _ _ xsb ) ->
                    if List.length xsa == List.length xsb then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac) acc (List.map2 Tuple.pair xsa xsb)

                    else
                        acc

                _ ->
                    acc

        countTopCell annoA annoB acc =
            let
                ( nK1, nKN, nNo ) =
                    acc
            in
            case ( annoA, annoB ) of
                ( Mono.LTop _, Mono.LSet [ _ ] ) ->
                    ( nK1 + 1, nKN, nNo )

                ( Mono.LTop _, Mono.LSet _ ) ->
                    ( nK1, nKN + 1, nNo )

                ( Mono.LTop _, _ ) ->
                    ( nK1, nKN, nNo + 1 )

                _ ->
                    acc

        destrBendLine =
            let
                ( bK1, bKN, bNo ) =
                    destrBendCounts
            in
            "destrBend: k1=" ++ String.fromInt bK1 ++ " kN=" ++ String.fromInt bKN ++ " no=" ++ String.fromInt bNo

        topSiteLine =
            "top sites: "
                ++ String.join " "
                    (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                        (Dict.toList (Tuple.first topSiteAndKindCounts))
                    )

        topKindLine =
            "top kinds: "
                ++ String.join " "
                    (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                        (Dict.toList (Tuple.second topSiteAndKindCounts))
                    )

        -- How many settled `LVar` arrows some call applies; `controlBp` is the same for set arrows.
        livenessLine =
            let
                applied =
                    stats.sigStats.appliedArrows

                countIn arrows =
                    Dict.foldl
                        (\akey _ n ->
                            if Dict.member akey applied then
                                n + 1

                            else
                                n
                        )
                        0
                        arrows

                varApplied =
                    countIn settled.varArrows

                setApplied =
                    countIn settled.setArrows

                bp num den =
                    if den <= 0 then
                        0

                    else
                        (10000 * num) // den
            in
            "liveness: attempts="
                ++ String.fromInt (censusAt "apply|attempt")
                ++ " hit="
                ++ String.fromInt (censusAt "apply|hit")
                ++ " noSlot="
                ++ String.fromInt (censusAt "apply|noSlot")
                ++ " noArrowId="
                ++ String.fromInt (censusAt "apply|noArrowId")
                ++ " hitBp="
                ++ String.fromInt (bp (censusAt "apply|hit") (censusAt "apply|attempt"))
                ++ " | appliedArrows="
                ++ String.fromInt (Dict.size applied)
                ++ " varArrows="
                ++ String.fromInt (Dict.size settled.varArrows)
                ++ " varApplied="
                ++ String.fromInt varApplied
                ++ " setArrows="
                ++ String.fromInt (Dict.size settled.setArrows)
                ++ " setApplied="
                ++ String.fromInt setApplied
                ++ " liveBp="
                ++ String.fromInt (bp varApplied (Dict.size settled.varArrows))
                ++ " controlBp="
                ++ String.fromInt (bp setApplied (Dict.size settled.setArrows))

        -- Arrows that got no solver-root stamp; RECONCILES compares them with all `ArrowId`s drawn.
        stampWalkLine =
            let
                lost =
                    sFinal.env.stampArrowsInNone + sFinal.env.stampArrowsUnstampedInPartial

                expected =
                    sFinal.env.arrowTotal
            in
            "stampwalk: types="
                ++ String.fromInt
                    (sFinal.env.stampTypesAll + sFinal.env.stampTypesNone + sFinal.env.stampTypesPartial)
                ++ " all="
                ++ String.fromInt sFinal.env.stampTypesAll
                ++ " none="
                ++ String.fromInt sFinal.env.stampTypesNone
                ++ " partial="
                ++ String.fromInt sFinal.env.stampTypesPartial
                ++ " | arrowsNone="
                ++ String.fromInt sFinal.env.stampArrowsInNone
                ++ " arrowsPartialUnstamped="
                ++ String.fromInt sFinal.env.stampArrowsUnstampedInPartial
                ++ " lostTotal="
                ++ String.fromInt lost
                ++ " expected="
                ++ String.fromInt expected
                ++ " RECONCILES="
                ++ (if lost == expected then
                        "yes"

                    else
                        "NO"
                   )

        ledgerLine =
            "ledger: k1="
                ++ String.fromInt ledgerK1
                ++ " kN="
                ++ String.fromInt ledgerKN
                ++ " overcap="
                ++ String.fromInt stats.widenedBySize
                ++ " top="
                ++ String.fromInt ledgerTop
                ++ " var="
                ++ String.fromInt ledgerUnknown
                ++ " total="
                ++ String.fromInt stats.setsZonked
                ++ " RECONCILES="
                ++ (if ledgerSum == stats.setsZonked then
                        "yes"

                    else
                        "NO(" ++ String.fromInt ledgerSum ++ ")"
                   )
    in
    String.join "\n"
        ([ "=== LSS census ==="
         , "members: " ++ String.fromInt sFinal.nextMemberId ++ " total (" ++ String.fromInt lambdaCount ++ " source lambdas, " ++ String.fromInt internedCount ++ " interned)"
         , "signatures: " ++ String.fromInt sigCount ++ " memoized (" ++ String.fromInt trivialCount ++ " trivial)"
         , "sets zonked: " ++ String.fromInt stats.setsZonked ++ "; size histogram: " ++ histLine
         , coverageLine
         , ledgerLine
         , settledLine
         ]
            -- Each block is printed only when its flag is on (lss.arrowCensus, lss.qCensus).
            ++ (if sFinal.env.lss.arrowCensus then
                    [ stampWalkLine, livenessLine, topSiteLine, topKindLine, destrBendLine, varfixLine, varfix3Line, sigfactLine, m2StageLine, posLine ]

                else
                    []
               )
            ++ (if sFinal.env.lss.qCensus then
                    [ qInferLine, qLine, qSampleLines ]

                else
                    []
               )
            ++ [ settledArrowLine
               , "widened: bySize=" ++ String.fromInt stats.widenedBySize ++ " byKernel=" ++ String.fromInt stats.widenedByKernel ++ " byBudget=" ++ String.fromInt stats.widenedByBudget ++ " bySigSize=" ++ String.fromInt stats.sigStats.widenedBySigSize
               , "widened sizes: " ++ widenedHistLine
               , "join flush: rounds=" ++ String.fromInt stats.joinRounds ++ " retranslations=" ++ String.fromInt stats.retranslations
               , "set-writes: skip=" ++ String.fromInt stats.setWriteSkip ++ " flex=" ++ String.fromInt stats.setWriteFlex ++ " topJoin=" ++ String.fromInt stats.setWriteTopJoin ++ " union=" ++ String.fromInt stats.setWriteUnion ++ " slotsMinted=" ++ String.fromInt stats.slotsMinted
               , "joins: identical=" ++ String.fromInt stats.joinIdenticalHit ++ " noop=" ++ String.fromInt stats.joinNoop ++ " changed=" ++ String.fromInt stats.joinChanged ++ " completion=" ++ String.fromInt stats.completionJoins ++ " completionNoop=" ++ String.fromInt stats.completionJoinNoop
               , "devirtDirect=" ++ String.fromInt stats.devirtDirect ++ " devirtKernel=" ++ String.fromInt stats.devirtKernel ++ " unqualifiedLambdaMints=" ++ String.fromInt stats.unqualifiedLambdaMints
               , "muTie: tied=" ++ String.fromInt (Dict.size sFinal.lssMemberTable.muTied) ++ " qualifiedRecorded=" ++ String.fromInt (Kv.size sFinal.lssMemberTable.lambdaQualified)
               , "grounding: grounded=" ++ String.fromInt stats.grounding.grounded ++ " deferred=" ++ String.fromInt stats.grounding.deferred
               , "layoutQual: mints=" ++ String.fromInt stats.layoutQual.mints ++ " shared=" ++ String.fromInt stats.layoutQual.shared ++ " fallback=" ++ String.fromInt stats.layoutQual.fallback ++ " tieBypass=" ++ String.fromInt stats.layoutQual.tieBypass ++ " tieChoice=" ++ String.fromInt stats.layoutQual.tieChoice ++ " capQual=" ++ String.fromInt stats.layoutQual.capQualified ++ " capOpaque=" ++ String.fromInt stats.layoutQual.capOpaque ++ " capMissing=" ++ String.fromInt stats.layoutQual.capMissing ++ " memoHit=" ++ String.fromInt stats.layoutQual.memoHit ++ " sigDrift=" ++ String.fromInt stats.layoutQual.sigDrift ++ " capFamiliesSplit=" ++ String.fromInt (capFamiliesSplit sFinal.lssMemberTable)
               , "instanceQual: applied=" ++ String.fromInt stats.layoutQual.instApplied ++ " capped=" ++ String.fromInt stats.layoutQual.instCapped ++ " rootSkip=" ++ String.fromInt stats.layoutQual.instRootSkip
               , "sigflow: widenedByCf=" ++ String.fromInt stats.sigStats.widenedByCf ++ " kernelFactHits=" ++ String.fromInt stats.sigStats.kernelFactHits ++ " kernelLicensed=" ++ String.fromInt stats.sigStats.kernelLicensed ++ " edges=" ++ String.fromInt stats.sigStats.edgesInstalled ++ " degraded=" ++ String.fromInt stats.sigStats.flowDegraded
               , "honestSources: topMixedFlex=" ++ String.fromInt stats.sigStats.topMixedFlexSig ++ "/" ++ String.fromInt stats.sigStats.topMixedFlexDemand

               -- Distinct arrows with a multi-member set, beside the number of such read-backs.
               , "multisets: arrows=" ++ String.fromInt (Dict.size stats.sigStats.multiSetsByArrow) ++ " readbacks=" ++ String.fromInt ledgerKN ++ " byK=" ++ multiSetArrowHist
               , argFlowCensusBlock stats.sigStats.argFlowCensus
               , multiSetCensusBlock stats.sigStats.multiSetsByArrow sFinal.lssMemberTable
               , "kernel declines: shape=" ++ String.fromInt stats.declinedKernelShape ++ " cnumber=" ++ String.fromInt stats.declinedKernelCNumber ++ " emission=" ++ String.fromInt stats.declinedKernelEmission ++ " arity=" ++ String.fromInt stats.declinedKernelArity
               , "kernel whitelist misses: " ++ kernelMissLine
               , "kernel licenses REFUSED at the occurrence: "
                    ++ (if Dict.isEmpty stats.kernelUnsolvedHist then
                            "(none)"

                        else
                            String.join " "
                                (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                                    (List.sortBy (\( _, v ) -> -v) (Dict.toList stats.kernelUnsolvedHist))
                                )
                       )
               , "top specs/global: " ++ topSpecs
               , "=================="
               ]
        )


{-| Returns one `MSET` line per arrow in `byArrow`, a table of arrow ids to the
members of the multi-member sets read back at them: the arrow id, the number of
members and their keys joined by `|`, tab-separated, in arrow-id order. A member
with no key is shown as `?` and its id. An empty table gives the single line
`MSET`, `(none)`, `0`, tab-separated with a trailing tab.

Members are shown by key rather than by id because ids are numbered in the
order they are minted.

-}
multiSetCensusBlock : Dict.Dict Int (List Int) -> Engine.LssMemberTable -> String
multiSetCensusBlock byArrow memberTable =
    if Dict.isEmpty byArrow then
        "MSET\t(none)\t0\t"

    else
        let
            keyOf =
                Kv.foldUnordered (\k mid acc -> Dict.insert mid (Engine.memberKeyToString k) acc) Dict.empty memberTable.byKey
        in
        String.join "\n"
            (List.map
                (\( akey, members ) ->
                    "MSET\t"
                        ++ String.fromInt akey
                        ++ "\t"
                        ++ String.fromInt (List.length members)
                        ++ "\t"
                        ++ String.join "|" (List.map (\m -> Maybe.withDefault ("?" ++ String.fromInt m) (Dict.get m keyOf)) members)
                )
                (Dict.toList byArrow)
            )


{-| Returns one `ARGF` line per census key, with its count, tab-separated and
sorted by key, or the single line `ARGF (none) 0` for an empty census.
-}
argFlowCensusBlock : Dict.Dict String Int -> String
argFlowCensusBlock census =
    if Dict.isEmpty census then
        "ARGF\t(none)\t0"

    else
        String.join "\n"
            (List.map (\( k, v ) -> "ARGF\t" ++ k ++ "\t" ++ String.fromInt v)
                (List.sortBy Tuple.first (Dict.toList census))
            )



-- ====== INITIAL STATE ======


{-| Returns the engine state before any spec exists, for an entry point in
`currentModule`. The type-variable supply continues from the assignment's next
id and the member-id supply from its next source-lambda id, so no id minted for a
member equals a source lambda's id. `Env.superStatic` is the assignment's super table.
-}
initState : Config.LssConfig -> Config.SpecLimits -> ModuleName.Canonical -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> TOpt.AnnotationsByGlobal TypeIds.MVarId -> TypeEnv.GlobalTypeEnv -> AssignMVarIds.GlobalMVarState -> S
initState lssConfig limits currentModule nodes annotations globalTypeEnv mvarState =
    let
        seeded =
            seedGlobalIds nodes annotations
    in
    { worklist = []
    , nodes = Array.empty
    , scheduled = BitSet.empty
    , registry = Registry.emptyRegistry
    , ports = []
    , lambdaCounter = 0
    , kernelArgCounter = 0
    , nextMVarId = mvarState.nextId
    , globalIds = seeded.globalIds
    , lssSignatures = Array.empty
    , lssInProgress = BitSet.empty
    , lssMemberTable = Engine.emptyMemberTable
    , nextMemberId = Id.toComparable mvarState.nextLam
    , lssStats = Engine.emptyLssStats
    , monoMemo = Engine.emptyMonoMemo
    , intern = Intern.empty
    , env =
        { globalIds = seeded.globalIds
        , nodesById = seeded.nodesById
        , annotationsById = seeded.annotationsById
        , globalTypeEnv = globalTypeEnv
        , currentModule = currentModule
        , superStatic = mvarState.superVars
        , lss = lssConfig

        -- How many source-lambda ids the assignment drew.
        , lambdaTotal =
            Id.toComparable mvarState.nextLam - Id.toComparable TypeIds.firstSrcLambdaId

        -- How many `ArrowId`s the assignment drew.
        , arrowTotal =
            Id.toComparable mvarState.nextArrow - Id.toComparable TypeIds.firstArrowId
        , stampTypesAll = mvarState.typesAll
        , stampTypesNone = mvarState.typesNone
        , stampTypesPartial = mvarState.typesPartial
        , stampArrowsInNone = mvarState.arrowsInNone
        , stampArrowsUnstampedInPartial = mvarState.arrowsUnstampedInPartial
        , limits = limits
        , lambdaFreeLocals =
            if lssConfig.enabled then
                -- Ascending ids, so each insert is a push or a short pad.
                Dict.foldl (\raw names acc -> arraySetGrowing raw (Just names) acc)
                    Array.empty
                    (FreeLocals.lambdaTable nodes)

            else
                Array.empty
        , kernelAliasArities = LssInfer.kernelAliasArities (DMap.toList nodes)
        , shuffleSeed = 0
        , test = Config.default.test
        , lambdaHolders = FreeLocals.lambdaHolders nodes
        , guard = Nothing
        }
    , currentGlobal = Nothing
    , monoKeys = Engine.disabledMonoKeys
    , staleLog = Engine.emptyStaleLog False
    , store = Engine.freshStore
    , memo = Dict.empty
    , revMemo = Array.empty
    , varEnv = Dict.empty
    , numberMulti = []
    , localMulti = []
    , derivedDestructors = Dict.empty
    , localCanTypes = Dict.empty
    , dirtySpecs = BitSet.empty
    , dirtyList = []
    , specCountByGlobal = Array.empty
    , scheduledByGlobal = Kv.empty
    , specParent = Array.empty
    , itemAux = Engine.emptyItemAux
    }


{-| Numbers the program's globals for `Engine.Env`: the globals of `nodes` in
their sorted order, so that each one's id is its index in `nodesById`, then
those of `annotations` that have no node, in their sorted order. Both maps are
sorted by `TOpt.toComparableGlobal`.
-}
seedGlobalIds :
    DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
    -> TOpt.AnnotationsByGlobal TypeIds.MVarId
    ->
        { globalIds : GlobalIds.GlobalIds
        , nodesById : Array (TOpt.Node TypeIds.MVarId)
        , annotationsById : Array (Maybe (Can.Annotation TypeIds.MVarId))
        }
seedGlobalIds nodes annotations =
    let
        nodeList =
            DMap.toList nodes

        nodeIds =
            GlobalIds.fromSorted (List.map (\( TOpt.Global home name, _ ) -> Mono.Global home name) nodeList)

        ( globalIds, annotationsById ) =
            DMap.foldl
                (\(TOpt.Global home name) anno ( ids, arr ) ->
                    case GlobalIds.mint (Mono.Global home name) ids of
                        ( id, ids1 ) ->
                            ( ids1, arraySetGrowing id (Just anno) arr )
                )
                ( nodeIds, Array.repeat (GlobalIds.size nodeIds) Nothing )
                annotations
    in
    { globalIds = globalIds
    , nodesById = Array.fromList (List.map Tuple.second nodeList)
    , annotationsById = annotationsById
    }


{-| Returns the `SpecId` of `global` at `monoType`, and the state with that spec
scheduled at the head of the worklist.

The spec is created in the registry directly, not through
`Engine.enqueueSpec`, so no spec limit is checked for it. With LSS on its
annotation-widened key is recorded, which the lambdas minted in its body are
qualified by (see `Engine.lambdaInstanceMemberId`).

-}
seedSpec : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
seedSpec global monoType s =
    let
        ( specId, reg1 ) =
            Registry.getOrCreateSpecId global monoType s.registry

        s1 =
            if s.env.lss.enabled then
                Engine.recordSpecWidenedKey specId
                    (Engine.specWidenedKeyOf (Mono.widenSets monoType))
                    (Engine.recordFilingType specId monoType s)

            else
                Engine.recordFilingType specId monoType s
    in
    ( specId
    , Engine.recordDemand specId
        monoType
        { s1
            | registry = reg1
            , worklist = SpecializeGlobal specId :: s1.worklist
            , scheduled = BitSet.insertGrowing specId s1.scheduled
        }
    )


{-| Returns the flags init's `SpecId`, seeded like the entry point at its
annotation type with its own spine stamped, and the state with it scheduled.
Returns `Nothing` when the program's flags are not eco/system's `Environment`,
which is the only kind with a flags init.
-}
seedFlagsInit : EntryPrep.Flags -> S -> ( Maybe Mono.SpecId, S )
seedFlagsInit flags s =
    case flags of
        EntryPrep.FlagsEnvironment flagsInit ->
            let
                initMonoType =
                    Zonk.canTypeToMono flagsInit.tipe

                ( specId, s1 ) =
                    case Translate.stampSelfSpine flagsInit.global initMonoType s of
                        ( stampedInit, sb ) ->
                            seedSpec (toptToMonoGlobal flagsInit.global) stampedInit sb
            in
            ( Just specId, s1 )

        _ ->
            ( Nothing, s )



-- ====== WORKLIST DRAIN ======


{-| Returns the state once every work item has been translated, or the first
failure.

Items are taken from the head of the worklist, so the spec scheduled last is
translated first, unless `test.shuffleSolver` picks another order. After each item, a
watchdog failure the item recorded ends the drain. When the worklist is empty and some
specs are dirty, a flush round puts all of them back on the worklist; starting a round
once `maxJoinRounds` have run is an `EngineBug`, which names up to five of the dirty
specs. Demands make a spec dirty only under a spec budget (`lss.maxSpecsPerGlobal`,
`Engine.enqueueSpecKeyed`), so without one there is no flush round, except under the
fault injection `test.inject`.

With `warm`, the state file of the last build, a spec whose record holds is
taken from it (`finishItem`).

-}
drain : Maybe SpecState.Warm -> S -> Result Failure S
drain warm s =
    case drainStep warm s of
        DrainMore s1 ->
            drain warm s1

        DrainDone s1 ->
            Ok s1

        DrainFailed failure ->
            Err failure


{-| What one step of the drain leaves.

`DrainMore` holds the state to take the next step from.

`DrainDone` holds the drained state, with no work item and no dirty spec left.

`DrainFailed` holds the failure that ends the drain.

-}
type DrainStep
    = DrainMore S
    | DrainDone S
    | DrainFailed Failure


{-| Takes one step of `drain`: finishes one work item, or starts a flush round.
-}
drainStep : Maybe SpecState.Warm -> S -> DrainStep
drainStep warm s =
    case s.worklist of
        [] ->
            case s.dirtyList of
                [] ->
                    DrainDone s

                dirty ->
                    if s.lssStats.joinRounds >= maxJoinRounds then
                        DrainFailed
                            (EngineBug
                                ("LSS_010 join flush exceeded "
                                    ++ String.fromInt maxJoinRounds
                                    ++ " rounds ("
                                    ++ String.fromInt (List.length dirty)
                                    ++ " specs still dirty: "
                                    ++ String.join ", "
                                        (List.map
                                            (\sid ->
                                                case Registry.lookupSpecKey sid s.registry of
                                                    Just ( g, _ ) ->
                                                        Mono.toComparableGlobal g ++ "#" ++ String.fromInt sid

                                                    Nothing ->
                                                        "#" ++ String.fromInt sid
                                            )
                                            (List.take 5 dirty)
                                        )
                                    ++ ") — non-monotone join or registry/actualType oscillation"
                                )
                            )

                    else
                        let
                            stats0 =
                                s.lssStats
                        in
                        DrainMore
                            { s
                                | worklist =
                                    if s.env.shuffleSeed >= 1001 then
                                        List.map SpecializeGlobal dirty

                                    else
                                        List.map SpecializeGlobal (Shuffle.permuteList (s.env.shuffleSeed * 101 + stats0.joinRounds) dirty)
                                , dirtyList = []
                                , lssStats = { stats0 | joinRounds = stats0.joinRounds + 1 }
                            }

        first :: others ->
            let
                ( SpecializeGlobal specId, rest ) =
                    if s.env.shuffleSeed == 0 then
                        ( first, others )

                    else
                        pickWork first others s
            in
            case finishItem warm specId { s | worklist = rest } of
                Err e ->
                    DrainFailed e

                Ok s1 ->
                    case s1.itemAux.pendingFailure of
                        Just f ->
                            DrainFailed f

                        Nothing ->
                            DrainMore s1


{-| Finishes a work item: installs the spec's record in `warm` when there is one
that holds (`SpecState.install`), and leaves the item to `processItem` otherwise. With
`warm`, a spec that already has a node is skipped.
-}
finishItem : Maybe SpecState.Warm -> Mono.SpecId -> S -> Result Failure S
finishItem maybeWarm specId s =
    case maybeWarm of
        Nothing ->
            processItem specId s

        Just warm ->
            if nodeAlreadyDone specId s then
                Ok s

            else
                case SpecState.install warm specId s of
                    Nothing ->
                        processItem specId s

                    Just (Ok s1) ->
                        Ok s1

                    Just (Err message) ->
                        Err (EngineBug message)


{-| Takes the next work item of the worklist `first :: others` under
`test.shuffleSolver`, and returns it with the rest. The seed names the order: 1001 and
1002 `pickAdversarial`, 1003 the oldest pending spec (breadth first), and any other
seed `pickShuffled`.

The worklist is a set of pending specs, so every order is one the algorithm allows,
and the output is meant to be the same under all of them. For tests only.

-}
pickWork : WorkItem -> List WorkItem -> S -> ( WorkItem, List WorkItem )
pickWork first others s =
    if s.env.shuffleSeed == 1001 || s.env.shuffleSeed == 1002 then
        pickAdversarial (s.env.shuffleSeed == 1001) first others s

    else if s.env.shuffleSeed == 1003 then
        takeOldest first others

    else
        pickShuffled s.env.shuffleSeed first others


{-| Takes the next work item in one of two orders that keep apart the specs whose
stored type has a type variable or an arrow annotated with anything but ⊤ and those
whose type does not.

With `mentionsFirst` (seed 1001) the newest pending spec that mentions one is taken
first; otherwise (seed 1002) those specs wait until nothing else is pending, and are
then taken oldest first. What the solver keeps from the first demand it meets (a boxed
variable's id, a member's first mint) can so be met in different orders under the two.

-}
pickAdversarial : Bool -> WorkItem -> List WorkItem -> S -> ( WorkItem, List WorkItem )
pickAdversarial mentionsFirst first others s =
    let
        wanted (SpecializeGlobal sid) =
            case Registry.lookupSpecKey sid s.registry of
                Just ( _, t ) ->
                    StaleCheck.mentionsOpen t == mentionsFirst

                Nothing ->
                    False

        go before rest =
            case rest of
                [] ->
                    if mentionsFirst then
                        ( first, others )

                    else
                        takeOldest first others

                w :: more ->
                    if wanted w then
                        ( w, List.reverse before ++ more )

                    else
                        go (w :: before) more
    in
    go [] (first :: others)


{-| Takes the last item of `first :: others`.
-}
takeOldest : WorkItem -> List WorkItem -> ( WorkItem, List WorkItem )
takeOldest first others =
    case List.reverse others of
        [] ->
            ( first, [] )

        w :: restRev ->
            ( w, first :: List.reverse restRev )


{-| Takes the item of `first :: others` drawn from `seed` and the SpecIds of the
items it draws among: the first eight for a seed up to 50, all of them above.
-}
pickShuffled : Int -> WorkItem -> List WorkItem -> ( WorkItem, List WorkItem )
pickShuffled seed first others =
    let
        work =
            first :: others

        front =
            if seed > 50 then
                work

            else
                List.take 8 work

        mix =
            List.foldl (\(SpecializeGlobal sid) h -> modBy 2147483647 ((h + sid + 1) * 48271)) (modBy 2147483647 (abs seed * 7919 + 1)) front

        i =
            modBy (List.length front) mix
    in
    case List.drop i work of
        w :: after ->
            ( w, List.take i work ++ after )

        [] ->
            ( first, others )


{-| The number of flush rounds a drain may run; needing another is an
`EngineBug`.
-}
maxJoinRounds : Int
maxJoinRounds =
    100


{-| Returns the state after translating the spec `specId`: its node stored and
its registry type updated.

A spec that already has a node is skipped unless it is dirty, and so is one without
a registry entry. A dirty one is translated again with its stored type, except one
whose node has no body (see `nodeSupportsRetranslation`), which keeps its node. An
accessor spec becomes a one-parameter function reading the field from its record
argument. A global with no node in the graph becomes a `MonoExtern`.

After translation, accessor values in the node are resolved where their context
allows (`ResolveAccessorValues.rewriteNode`). A `number` constraint the item's store
learnt is a fact of this spec alone and is dropped with the store.

Where `nodeSupportsRetranslation` holds the registry type becomes the node's type, or
with LSS on the join of the node's type with the stored type, so that no member a
demand brought is dropped, with the global's own spine stamped on it again. At a
licensed kernel alias (`licensedKernelAliasNode`) a ⊤ the join produced where the
stored type had a set first takes that set back. A constructor's stored type is left as
it is, because its node's type is the value it builds, not the function type that was
demanded.

-}
processItem : Mono.SpecId -> S -> Result Failure S
processItem specId s =
    if nodeAlreadyDone specId s && not (BitSet.member specId s.dirtySpecs) then
        -- Already translated and not dirty: a repeated work item.
        Ok s

    else
        case Registry.lookupSpecKey specId s.registry of
            Nothing ->
                Ok s

            Just ( global, monoType ) ->
                let
                    stats0 =
                        s.lssStats

                    stats1 =
                        if nodeAlreadyDone specId s then
                            { stats0 | retranslations = stats0.retranslations + 1 }

                        else
                            stats0

                    sItemR =
                        Engine.resetItem
                            { s
                                | currentGlobal = Just global
                                , lssStats = stats1

                                -- A join made during this translation marks the spec dirty again.
                                , dirtySpecs = BitSet.removeGrowing specId s.dirtySpecs
                            }

                    auxR =
                        sItemR.itemAux

                    ( demandQ, tieChoices, tieEqual ) =
                        demandQualifiedFor global monoType sItemR

                    -- Set after `resetItem`, which rebuilds `itemAux`.
                    sItem =
                        { sItemR
                            | staleLog = StaleCheck.startItem specId monoType sItemR.staleLog
                            , itemAux =
                                { auxR
                                    | currentSpecId = Just specId
                                    , demandQualified = demandQ
                                }
                            , lssStats =
                                if tieChoices > 0 then
                                    let
                                        st =
                                            sItemR.lssStats

                                        lq =
                                            st.layoutQual
                                    in
                                    { st | layoutQual = { lq | tieChoice = lq.tieChoice + 1, tieEqual = lq.tieEqual + tieEqual } }

                                else
                                    sItemR.lssStats
                        }
                in
                case global of
                    Mono.Accessor fieldName ->
                        case monoType of
                            Mono.MFunction _ [ param ] fieldType ->
                                case Hash.value param of
                                    Mono.MRecord fields ->
                                        let
                                            recordType =
                                                Mono.mRecord (Dict.map (\_ t -> Hash.value t) fields)
                                        in
                                        Ok
                                            (finishNode specId
                                                (Mono.MonoTailFunc
                                                    [ ( "record", recordType ) ]
                                                    (Mono.MonoRecordAccess (Mono.MonoVarLocal "record" recordType) fieldName (Hash.value fieldType))
                                                    monoType
                                                )
                                                sItem
                                            )

                                    _ ->
                                        Err (EngineBug ("accessor global " ++ fieldName ++ ": expected Mono.mFunction [Mono.mRecord] fieldType"))

                            _ ->
                                Err (EngineBug ("accessor global " ++ fieldName ++ ": expected Mono.mFunction [Mono.mRecord] fieldType"))

                    Mono.Global home name ->
                        let
                            maybeNode =
                                Engine.nodeOfMono global sItem.env
                        in
                        case maybeNode of
                            Nothing ->
                                Ok (finishNode specId (Mono.MonoExtern monoType) sItem)

                            Just node ->
                                if nodeAlreadyDone specId s && not (nodeSupportsRetranslation node) then
                                    -- A node without a body keeps its node; the dirty mark is already consumed.
                                    Ok
                                        (let
                                            aux2 =
                                                sItem.itemAux
                                         in
                                         { sItem
                                            | currentGlobal = Nothing
                                            , itemAux = { aux2 | currentSpecId = Nothing }
                                         }
                                        )

                                else
                                    case specializeNodeSaturating 1 name name home node monoType sItem of
                                        Err e ->
                                            Err e

                                        Ok ( monoNode0, s1 ) ->
                                            let
                                                ( monoNode, newLambdaCounter ) =
                                                    ResolveAccessorValues.rewriteNode home s1.lambdaCounter monoNode0

                                                actualType =
                                                    Mono.nodeType monoNode

                                                completionJoin : Maybe CompletionJoin
                                                completionJoin =
                                                    if s1.env.lss.enabled && nodeSupportsRetranslation node then
                                                        case Registry.lookupSpecKey specId s1.registry of
                                                            Just ( _, storedT ) ->
                                                                let
                                                                    ( changedJ, joined0 ) =
                                                                        Mono.joinAnnotationsChanged actualType storedT

                                                                    -- Report only: positions where the body's type and the stored type disagree.
                                                                    censusCells =
                                                                        if s1.env.lss.report then
                                                                            Mono.joinCollisionCells
                                                                                (LssInfer.declaredArityOf (TOpt.Global home name) s1)
                                                                                actualType
                                                                                storedT

                                                                        else
                                                                            []

                                                                    -- At a licensed kernel alias, a ⊤ the join made over a stored set takes the set back.
                                                                    ( joinedR, recoveredN ) =
                                                                        if licensedKernelAliasNode node s1 then
                                                                            Mono.recoverStoredSets joined0 storedT

                                                                        else
                                                                            ( joined0, 0 )

                                                                    -- The global's own spine, stamped again on the joined type; `changedJ` stays as it was.
                                                                    -- The state is kept: the stamp can mint the global's own member, which the demand
                                                                    -- that filed the spec has minted in the loop but not in a spec translated alone.
                                                                    ( joined1, sStamped ) =
                                                                        Translate.stampSelfSpine (TOpt.Global home name) joinedR s1

                                                                    censusCells1 =
                                                                        List.repeat recoveredN "rsTop|recovered" ++ censusCells
                                                                in
                                                                Just { changed = changedJ, joined = joined1, cells = censusCells1, members = sStamped.lssMemberTable, nextMemberId = sStamped.nextMemberId }

                                                            Nothing ->
                                                                Just { changed = False, joined = actualType, cells = [], members = s1.lssMemberTable, nextMemberId = s1.nextMemberId }

                                                    else
                                                        Nothing

                                                registry2 =
                                                    if nodeSupportsRetranslation node then
                                                        case completionJoin of
                                                            Just join ->
                                                                Registry.updateRegistryType specId join.joined s1.registry

                                                            Nothing ->
                                                                Registry.updateRegistryType specId actualType s1.registry

                                                    else
                                                        s1.registry

                                                s2 =
                                                    { s1
                                                        | registry = registry2
                                                        , lambdaCounter = newLambdaCounter
                                                        , lssMemberTable = Maybe.withDefault s1.lssMemberTable (Maybe.map .members completionJoin)
                                                        , nextMemberId = Maybe.withDefault s1.nextMemberId (Maybe.map .nextMemberId completionJoin)
                                                    }

                                                s3 =
                                                    case completionJoin of
                                                        Just join ->
                                                            if join.changed then
                                                                Engine.bumpCompletionJoin s2

                                                            else
                                                                Engine.bumpCompletionJoinNoop s2

                                                        Nothing ->
                                                            s2

                                                s4 =
                                                    case completionJoin of
                                                        Just join ->
                                                            List.foldl Engine.bumpArgFlowCensus s3 join.cells

                                                        Nothing ->
                                                            s3
                                            in
                                            Ok (finishNode specId monoNode s4)


{-| The join of a finished spec's result into its stored type.

`changed` is whether the join differs from the type of the spec's node, and `joined`
is the type to store. `cells` are the keys to count in the census. `members` and
`nextMemberId` are the member table and the member-id supply after the stamp of the
global's own spine, which can mint a member.

-}
type alias CompletionJoin =
    { changed : Bool
    , joined : Mono.MonoType
    , cells : List String
    , members : Engine.LssMemberTable
    , nextMemberId : Int
    }


{-| Returns, for each lambda key, the member id that the sets in `monoType`
carry for a qualified instance of that lambda, according to the member table's
`lambdaQualified`; empty with LSS off. It becomes `ItemAux.demandQualified`,
which the μ-tie in `Engine.lambdaInstanceMemberId` consults. Also returns how
many lambda keys the type carries two or more ids for, and for how many of them the
least token belongs to two ids, which should be none.

A ground member of `current` itself is the member its root lambda takes, and it
goes under `Engine.rootTieKey` instead of the root lambda's key: it is known
from the demand alone, where `lambdaQualified` knows it only once some spec of
`current` has minted it, which depends on the work order.

When the type carries several ids for one lambda, the one taken is the one
with the least stable token (`MemberNames.canonMember`), not the smallest id,
because member ids are handed out in the order the solver meets the members.
The root lambda of another global counts here only once some spec has minted it,
so the number of keys with several ids can differ between work orders.

-}
demandQualifiedFor : Mono.Global -> Mono.MonoType -> S -> ( Dict.Dict Int Int, Int, Int )
demandQualifiedFor current monoType s =
    if not s.env.lss.enabled then
        ( Dict.empty, 0, 0 )

    else
        let
            qualifiedAs mid =
                if isOwnGround mid then
                    Just Engine.rootTieKey

                else
                    Maybe.map Tuple.first (Kv.get mid s.lssMemberTable.lambdaQualified)

            isOwnGround mid =
                case ( Kv.get mid s.lssMemberTable.sources, current ) of
                    ( Just (Engine.SourceGlobal (TOpt.Global h n)), Mono.Global ch cn ) ->
                        n == cn && h == ch && not (Kv.member mid s.lssMemberTable.provisionalStandalone)

                    _ ->
                        False

            idsByRaw : Dict.Dict Int (List Int)
            idsByRaw =
                List.foldl
                    (\mid acc ->
                        case qualifiedAs mid of
                            Just raw ->
                                Dict.update raw
                                    (\cur ->
                                        case cur of
                                            Nothing ->
                                                Just [ mid ]

                                            Just ids ->
                                                if List.member mid ids then
                                                    Just ids

                                                else
                                                    Just (mid :: ids)
                                    )
                                    acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    (Mono.collectAnnoMembers monoType)

            pick ids =
                case ids of
                    [ only ] ->
                        ( only, False )

                    _ ->
                        List.foldl
                            (\mid ( acc, c ) ->
                                MemberNames.canonMember mid c |> Tuple.mapFirst (\tok -> ( tok, mid ) :: acc)
                            )
                            ( [], MemberNames.canonInit s.env.lambdaHolders s.lssMemberTable s.registry )
                            ids
                            |> Tuple.first
                            |> List.sort
                            |> least

            least : List ( String, Int ) -> ( Int, Bool )
            least sorted =
                case sorted of
                    ( tok, mid ) :: ( tok2, _ ) :: _ ->
                        ( mid, tok == tok2 )

                    ( _, mid ) :: [] ->
                        ( mid, False )

                    [] ->
                        ( 0, False )

            picked =
                Dict.map (\_ ids -> pick ids) idsByRaw
        in
        ( Dict.map (\_ ( mid, _ ) -> mid) picked
        , Dict.foldl
            (\_ ids n ->
                if List.length ids > 1 then
                    n + 1

                else
                    n
            )
            0
            idsByRaw
        , Dict.size (Dict.filter (\_ ( _, equal ) -> equal) picked)
        )


{-| Returns how many lambda families hold two or more member ids
(`LssMemberTable.familyOf`): those whose instances differ in their capture
signatures.
-}
capFamiliesSplit : Engine.LssMemberTable -> Int
capFamiliesSplit table =
    Kv.foldUnordered (\_ fam acc -> Dict.update fam (\n -> Just (Maybe.withDefault 0 n + 1)) acc) Dict.empty table.familyOf
        |> Dict.filter (\_ n -> n >= 2)
        |> Dict.size


{-| Returns the node `specializeNode` gives, translating again against the same
store for as long as a recorded read-back of an erased type variable has been
bound since (`staleResidualRead`).

The next pass starts from the store this one left, so it reads the binding. It
has to happen here, with the store in hand, because a later flush round would
start from a fresh store and repeat the same read. When pass `attempt` reaches
`maxSaturationPasses` with a stale read left, the result is an `EngineBug`.
A spec that only an earlier pass demanded keeps its registry entry, and is translated
only if some finished node refers to it.

-}
specializeNodeSaturating : Int -> Name -> Name -> ModuleName.Canonical -> TOpt.Node TypeIds.MVarId -> Mono.MonoType -> S -> Result Failure ( Mono.MonoNode, S )
specializeNodeSaturating attempt reqName name home node monoType sIn =
    let
        -- Stale-demand check: demands of an earlier, discarded pass of this item are never final.
        s =
            if attempt > 1 && sIn.staleLog.on then
                { sIn | staleLog = StaleCheck.discardPass sIn.itemAux.currentSpecId sIn.staleLog }

            else
                sIn
    in
    case specializeNode reqName name home node monoType s of
        ( monoNode, s1 ) ->
            if not (staleResidualRead s1) then
                Ok ( monoNode, s1 )

            else if attempt >= maxSaturationPasses then
                Err
                    (EngineBug
                        ("MONO_029 stale-read saturation exceeded "
                            ++ String.fromInt maxSaturationPasses
                            ++ " passes for "
                            ++ name
                            ++ " — residual reads keep preceding their bindings"
                        )
                    )

            else
                specializeNodeSaturating (attempt + 1) reqName name home node monoType (Engine.clearResidualReads s1)


{-| The most translation passes `specializeNodeSaturating` makes for one item.
-}
maxSaturationPasses : Int
maxSaturationPasses =
    5


{-| Returns the node for one spec of the global `name` of `home` at `monoType`,
by the kind of the global's node. `reqName` is the name of the global the spec
demands: `name` itself, or the global whose link led here.

A definition is translated by `defineFrom`; a constructor, enum or box by
`Translate`, with its tag from `CtorTag.effective`, a box being a one-field
constructor with tag 0. A cycle is translated for the member the spec demands,
`reqName` rather than `name`. A port goes to `portNode`. A link is followed to its
target. A link to a global with no node becomes a `MonoExtern`, and an effect manager
a `MonoManagerLeaf` named after its module.

-}
specializeNode : Name -> Name -> ModuleName.Canonical -> TOpt.Node TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
specializeNode reqName name home node monoType s =
    case node of
        TOpt.Define expr _ meta ->
            defineFrom meta.tipe expr monoType s

        TOpt.TrackedDefine _ expr _ meta ->
            defineFrom meta.tipe expr monoType s

        TOpt.Ctor index arity canType ->
            Translate.specializeCtorViaScheme home name (CtorTag.effective home name index) arity canType monoType s

        TOpt.Enum index canType ->
            Translate.enumNode home name (CtorTag.effective home name index) canType monoType s

        TOpt.Box canType ->
            -- A box is a one-field constructor with tag 0.
            Translate.specializeCtorViaScheme home name 0 1 canType monoType s

        TOpt.Link linkedGlobal ->
            case Engine.nodeOf linkedGlobal s.env of
                Nothing ->
                    ( Mono.MonoExtern monoType, s )

                Just linkedNode ->
                    case linkedGlobal of
                        TOpt.Global linkedHome linkedName ->
                            specializeNode reqName linkedName linkedHome linkedNode monoType s

        TOpt.Manager ->
            ( Mono.MonoManagerLeaf home monoType, s )

        TOpt.Cycle _ valueDefs funcDefs _ ->
            -- `name` is the cycle's own; the member demanded is `reqName`.
            Translate.specializeCycle reqName valueDefs funcDefs monoType s

        TOpt.PortIncoming meta ->
            portNode True home name meta.tipe monoType s

        TOpt.PortOutgoing meta ->
            portNode False home name meta.tipe monoType s


{-| Returns the node of the port `name` of `home` demanded at the function type
`monoType`, by `Translate.specializePort`. A port's type is a function of one
argument, so any other demand is an engine bug and crashes the compiler.
-}
portNode : Bool -> ModuleName.Canonical -> Name -> Can.Type TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
portNode incoming home name canType monoType s =
    case monoType of
        Mono.MFunction _ [ paramType ] resultType ->
            Translate.specializePort incoming home name canType monoType (Hash.value paramType) (Hash.value resultType) s

        _ ->
            ( Engine.crashFailure
                (EngineBug
                    ("port '"
                        ++ Name.toElmString name
                        ++ "' must have a single-parameter function type; got "
                        ++ Mono.monoTypeToDebugString monoType
                    )
                )
            , s
            )


{-| Returns a `MonoDefine` of `expr` at `demand`. The definition's annotation is
unified with `demand` first (`Translate.demandUnifyRoot`), so the body is read
at that instantiation, and the node's type is the translated body's type.
-}
defineFrom : Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
defineFrom annCanType expr demand s =
    case Translate.demandUnifyRoot annCanType demand expr s of
        s1 ->
            case Translate.translate expr s1 of
                ( monoExpr, s2 ) ->
                    ( Mono.MonoDefine monoExpr (Mono.typeOf monoExpr), s2 )


{-| Tells whether a spec of `node` can be translated again with a joined stored
type: true for definitions, cycles, ports and links, false for constructors,
enums, boxes and effect managers.

A node of the second kind has no body that reads lambda sets, and `processItem` leaves
its registry type as it was stored. A link is accepted whatever its target, also when it
leads to an effect manager.

-}
nodeSupportsRetranslation : TOpt.Node TypeIds.MVarId -> Bool
nodeSupportsRetranslation node =
    case node of
        TOpt.Define _ _ _ ->
            True

        TOpt.TrackedDefine _ _ _ _ ->
            True

        TOpt.Cycle _ _ _ _ ->
            True

        TOpt.PortIncoming _ ->
            True

        TOpt.PortOutgoing _ ->
            True

        TOpt.Link _ ->
            True

        _ ->
            False


{-| Tells whether `nd` is a kernel alias, a definition whose whole body is a
kernel reference (following links), whose kernel has a `TypeFaithful` fact that
`KernelSetFacts.licenseApplies` accepts at the reference's type.

At such a node `processItem` lets a stored set replace a ⊤ that the join
produced. The alias adds no members of its own, and the license says the kernel
returns no function value of its own making where its type shows one, so the
stored set is taken as complete.

-}
licensedKernelAliasNode : TOpt.Node TypeIds.MVarId -> S -> Bool
licensedKernelAliasNode nd s =
    let
        licensed kPrefix kHome kName kMeta =
            case KernelSetFacts.factFor kPrefix kHome kName of
                Just (KernelSetFacts.TypeFaithful license) ->
                    KernelSetFacts.licenseApplies (Engine.isScalarVar s) license kMeta.tipe

                _ ->
                    False
    in
    case nd of
        TOpt.Define (TOpt.VarKernel _ kPrefix kHome kName kMeta) _ _ ->
            licensed kPrefix kHome kName kMeta

        TOpt.TrackedDefine _ (TOpt.VarKernel _ kPrefix kHome kName kMeta) _ _ ->
            licensed kPrefix kHome kName kMeta

        TOpt.Link target ->
            case Engine.nodeOf target s.env of
                Just nd2 ->
                    licensedKernelAliasNode nd2 s

                Nothing ->
                    False

        _ ->
            False


{-| Returns the state with `monoNode` stored as the node of `specId`, the specs it
references scheduled (`Engine.scheduleReferenced`) and the item closed: no global
or spec is current, and `qLog` is empty. With the stable monomorphization keys on, the
item's record is taken (`MonoKeys.endItem`).

First, where the census settings ask for it, the item's read-backs are replayed
(`Store.rezonkSettled`) and its constraints checked against the store
(`Store.qShadowCensus`). Both only add to the census, and both must run now, since the
next item starts with a fresh store.

-}
finishNode : Mono.SpecId -> Mono.MonoNode -> S -> S
finishNode specId monoNode s =
    let
        -- Before `itemAux` is changed below: the replay reads its logs.
        sSettled =
            Store.rezonkSettled s

        sQ =
            StaleCheck.inject specId (Store.qShadowCensus sSettled)

        -- Before the item is closed: the item is the parent of the specs it leads to.
        sScheduled =
            Engine.scheduleReferenced (Tuple.first (Contribution.refsAndEffects monoNode)) sQ

        aux =
            sScheduled.itemAux
    in
    -- With the stable monomorphization keys on, the item's record is taken here.
    MonoKeys.endItem specId
        monoNode
        { sScheduled
            | nodes = arraySetGrowing specId (Just monoNode) sScheduled.nodes
            , staleLog = StaleCheck.commit specId monoNode sScheduled
            , currentGlobal = Nothing

            -- So a member minted between items is not qualified by this spec.
            , itemAux = { aux | currentSpecId = Nothing, qLog = [] }
        }


{-| Tells whether a read-back recorded in this item, which gave an erased type
variable, has since been bound, so that translating again against the same
store would read it bound.

A read recorded by Point counts when the variable is now bound (`varResolvedNow`)
and is still equivalent to the item memo's Point for its MVarId. A Point not
equivalent to the memo's, such as one loaded for a single call site, does not
count. A read recorded by MVarId counts when the memo now holds a bound Point
for it.

-}
staleResidualRead : S -> Bool
staleResidualRead s =
    List.any (staleVarRead s) s.itemAux.ecoResidualReads
        || List.any
            (\key ->
                case Dict.get key s.memo of
                    Just pt ->
                        varResolvedNow s.store pt

                    Nothing ->
                        False
            )
            s.itemAux.ecoResidualKeyReads


{-| Tells whether the read of `var` counts as stale, as `staleResidualRead`
describes for reads recorded by Point.
-}
staleVarRead : S -> Vars.Variable -> Bool
staleVarRead s var =
    varResolvedNow s.store var
        && (case Maybe.andThen identity (Array.get (Engine.pointKey var) s.revMemo) of
                Nothing ->
                    False

                Just mid ->
                    case Dict.get (Engine.mvarIdKey mid) s.memo of
                        Nothing ->
                            False

                        Just memoPoint ->
                            let
                                ( _, eq ) =
                                    UF.equivalent memoPoint var s.store
                            in
                            eq
           )


{-| Tells whether `var` is bound in `store`: to a structure, an alias, or the
`number` super type, flexible or rigid.
-}
varResolvedNow : IO.State -> Vars.Variable -> Bool
varResolvedNow store var =
    let
        ( _, desc ) =
            UF.get var store
    in
    case desc.content of
        Vars.Structure _ ->
            True

        Vars.Alias _ _ _ _ ->
            True

        Vars.FlexSuper Vars.Number _ ->
            True

        Vars.RigidSuper Vars.Number _ ->
            True

        _ ->
            False


{-| Tells whether a node has been stored for `specId`.
-}
nodeAlreadyDone : Mono.SpecId -> S -> Bool
nodeAlreadyDone specId s =
    case Array.get specId s.nodes of
        Just (Just _) ->
            True

        _ ->
            False



-- ====== ASSEMBLY ======


{-| Returns the unpruned graph of the drained state, with `mainSpecId` as its
main, `flagsDecoderSpecId` as its flags init and `flagsType` as its host flags'
type.

The call edges of a node are the specs it references, and a node that
references a kernel of the `Debug` module is marked as having effects. Every
referenced spec, and main, is marked as used as a value. The registry's `mapping` and
`countByGlobal` are empty, and so is `ctorShapes`. `lssMemberKinds`, member id
to full key, is filled only with `lss.report`. `lssBlockedMembers` are the ids
the μ-tie reused.

-}
assembleRawGraph : Array (Maybe Contribution.Part) -> S -> Mono.SpecId -> Maybe Mono.SpecId -> Maybe Mono.MonoType -> Mono.MonoGraph
assembleRawGraph parts s mainSpecId flagsDecoderSpecId flagsType =
    let
        nextId : Int
        nextId =
            s.registry.nextId

        -- `dropUnreachable` gave `nodes` an entry for every SpecId below `nextId`.
        nodesArray : Array (Maybe Mono.MonoNode)
        nodesArray =
            s.nodes

        ( callEdgesArray, specHasEffects, specValueUsed ) =
            Array.foldl
                (\maybePart ( specId, ( edgesAcc, effectsAcc, valueUsedAcc ) ) ->
                    case maybePart of
                        Nothing ->
                            ( specId + 1, ( edgesAcc, effectsAcc, valueUsedAcc ) )

                        Just part ->
                            let
                                neighbors =
                                    part.refs

                                newEdges =
                                    Array.set specId (Just neighbors) edgesAcc

                                newEffects =
                                    if part.effects then
                                        BitSet.insertGrowing specId effectsAcc

                                    else
                                        effectsAcc

                                newValueUsed =
                                    List.foldl (\calleeId acc -> BitSet.insertGrowing calleeId acc) valueUsedAcc neighbors
                            in
                            ( specId + 1, ( newEdges, newEffects, newValueUsed ) )
                )
                ( 0, ( Array.repeat nextId Nothing, BitSet.empty, BitSet.empty ) )
                parts
                |> Tuple.second

        valueUsedWithMain : BitSet.BitSet
        valueUsedWithMain =
            BitSet.insertGrowing mainSpecId specValueUsed
    in
    Mono.MonoGraph
        { nodes = nodesArray
        , registry = { nextId = nextId, mapping = Mono.specKeyMapEmpty, reverseMapping = s.registry.reverseMapping, countByGlobal = Kv.empty, symbols = s.registry.symbols }
        , main = Mono.StaticMain mainSpecId
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = s.lambdaCounter
        , callEdges = callEdgesArray
        , specHasEffects = specHasEffects
        , specValueUsed = valueUsedWithMain
        , -- By key, not in the order the solver met them.
          ports = List.sortBy .key s.ports
        , flagsDecoder = flagsDecoderSpecId
        , flagsType = flagsType
        , lssMemberOrigins = buildMemberOrigins s.env s.lssMemberTable
        , lssMemberKinds =
            if s.env.lss.report then
                Kv.foldUnordered (\key mid acc -> Dict.insert mid (Engine.memberKeyToString key) acc) Dict.empty s.lssMemberTable.byKey

            else
                Dict.empty
        , lssBlockedMembers = s.lssMemberTable.muTied
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , repr = Mono.emptyReprInfo
        }


{-| Returns what each member that is not a lambda stands for, by member id, from
its key's form (`Engine.MemberKey`) and its recorded source: a `g|` member is a
global, or a constructor when `globalOrigin` finds one behind it; `c|` a constructor;
`k|` a kernel; `a|` an accessor, named by the rest of its key; `p|` a partial
application. Lambda (`l|`) members, and members whose recorded source is not of
the kind the prefix calls for, are left out.
-}
buildMemberOrigins : Engine.Env -> Engine.LssMemberTable -> Dict.Dict Int Mono.MemberOrigin
buildMemberOrigins env table =
    -- One entry per member id (`byKey` is injective), so the fold order does
    -- not reach the result.
    Kv.foldUnordered
        (\key mid acc ->
            case key of
                Engine.KeyGlobal _ ->
                    globalMemberOrigin env table mid acc

                Engine.KeyGround _ _ ->
                    globalMemberOrigin env table mid acc

                Engine.KeyCtor _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourceGlobal (TOpt.Global home name)) ->
                            Dict.insert mid (Mono.OriginCtor home name) acc

                        _ ->
                            acc

                Engine.KeyKernel _ _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourceKernel ( prefix, home, name )) ->
                            Dict.insert mid (Mono.OriginKernel prefix home name) acc

                        _ ->
                            acc

                Engine.KeyAccessor field ->
                    Dict.insert mid (Mono.OriginAccessor field) acc

                Engine.KeyPap _ _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourcePap (TOpt.Global home name) supplied) ->
                            Dict.insert mid (Mono.OriginPap home name supplied) acc

                        _ ->
                            acc

                Engine.KeyLambda _ _ ->
                    acc
        )
        Dict.empty
        table.byKey


{-| Adds the origin of member `mid`, a `g|` member, when its recorded source is
a global: `globalOrigin` of that global.
-}
globalMemberOrigin : Engine.Env -> Engine.LssMemberTable -> Int -> Dict.Dict Int Mono.MemberOrigin -> Dict.Dict Int Mono.MemberOrigin
globalMemberOrigin env table mid acc =
    case Kv.get mid table.sources of
        Just (Engine.SourceGlobal g) ->
            Dict.insert mid (globalOrigin env g) acc

        _ ->
            acc


{-| Returns `OriginCtor` for a global that is a constructor or box, through
links and aliases (`ctorBackedGlobal`), and `OriginGlobal` otherwise.

A constructor can be a `g|` member, not only a `c|` one: a reference to it as
an ordinary global, such as `Just`, is minted under `g|`.

-}
globalOrigin : Engine.Env -> TOpt.Global -> Mono.MemberOrigin
globalOrigin env ((TOpt.Global home name) as g) =
    if ctorBackedGlobal env 8 g then
        Mono.OriginCtor home name

    else
        Mono.OriginGlobal home name


{-| Tells whether `g` is a constructor or box node, following links, and
source definitions (`TrackedDefine`) whose whole body is a reference to another
global or a box, for at most `fuel` steps. An untracked `Define` is a
record-alias constructor or the flags init, neither of which refers to a
constructor.
-}
ctorBackedGlobal : Engine.Env -> Int -> TOpt.Global -> Bool
ctorBackedGlobal env fuel g =
    if fuel <= 0 then
        False

    else
        case Engine.nodeOf g env of
            Just (TOpt.Ctor _ _ _) ->
                True

            Just (TOpt.Box _) ->
                True

            Just (TOpt.Link target) ->
                ctorBackedGlobal env (fuel - 1) target

            Just (TOpt.TrackedDefine _ (TOpt.VarBox _ target _) _ _) ->
                ctorBackedGlobal env (fuel - 1) target

            Just (TOpt.TrackedDefine _ (TOpt.VarGlobal _ target _) _ _) ->
                ctorBackedGlobal env (fuel - 1) target

            _ ->
                False


{-| Returns `rawGraph` pruned and closed by `Prune.pruneUnreachableSpecs`, given
the type-variable supply and the super table of `s`.
-}
pruneGraph : Array (Maybe Contribution.Part) -> S -> Mono.MonoGraph -> Mono.MonoGraph
pruneGraph parts s rawGraph =
    Prune.pruneUnreachableSpecs
        (State.initMVarEnv s.nextMVarId s.env.superStatic)
        s.env.globalTypeEnv
        parts
        rawGraph



-- ====== HELPERS ======


{-| Returns the same global as a `Mono.Global`.
-}
toptToMonoGlobal : TOpt.Global -> Mono.Global
toptToMonoGlobal (TOpt.Global home name) =
    Mono.Global home name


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
