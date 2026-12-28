module Compiler.Pipeline.Steps exposing
    ( assignFlagsFor, prepareRoot
    , PreMono, preMono, checkMinted
    , monomorphize, monomorphizeEntry, monomorphizeWithDump, monomorphizeStaged, monomorphizeWithState, checkStageArity, checkDynamic, checkPortTypes, checkLayout
    , representation
    , inline, knownCtorCase, prune, checkPruned
    , GlobalOptResult, globalOptCore, cse, dedupe, hoist, checkClosureStaging, checkForms
    )

{-| The compiler's middle end as plain functions, so that anything that
compiles a program can run the same steps under the same configuration.

The middle end takes the typed global graph that local optimization produces to the
monomorphized graph that MLIR is generated from. Most steps take the `EcoConfig`,
which says whether an optional pass runs and with what limits. Nothing in this
module reads the environment or writes output: the metrics, statistics and report
texts are returned.

The steps, in order:

1.  `prepareRoot` gives the typed graph its ids and classifies the entry's flags.
2.  `preMono` runs the passes that come before monomorphization, among them alias
    forwarding, η-expansion and the pre-mono inliner.
3.  `monomorphize` runs the configured engine.
4.  `representation` chooses cheaper forms for some custom types.
5.  `inline` runs the post-monomorphization inliner, `knownCtorCase` folds `case`
    expressions on constructors built nearby, and `prune` removes the
    specializations left unreferenced.
6.  `globalOptCore` runs global optimization, then `cse`, `dedupe` and `hoist` run
    common subexpression elimination, the merging of equal definitions, and the
    hoisting of constants.

The `check*` functions return `Err` with a message when they
find a violation. `checkStageArity`, `checkDynamic` and `checkPortTypes` check
whatever the configuration, and `checkDynamic` also records types in the graph that
code generation needs. The others look for mistakes of the compiler's own, and check
only under `mono.validate`, `checkForms` also under `repr.validate`.


# Preparation

@docs assignFlagsFor, prepareRoot


# Pre-monomorphization

@docs PreMono, preMono, checkMinted


# Monomorphization

@docs monomorphize, monomorphizeEntry, monomorphizeWithDump, monomorphizeStaged, monomorphizeWithState, checkStageArity, checkDynamic, checkPortTypes, checkLayout


# Representation

@docs representation


# Post-monomorphization inlining

@docs inline, knownCtorCase, prune, checkPruned


# Global optimization

@docs GlobalOptResult, globalOptCore, cse, dedupe, hoist, checkClosureStaging, checkForms

-}

import Array
import Bitwise
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.CafCensus as CafCensus
import Compiler.MonoOpt.CafDedupe as CafDedupe
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.Cse as MonoCse
import Compiler.MonoOpt.CseCensus as CseCensus
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.FloatMinMax as FloatMinMax
import Compiler.MonoOpt.GlobalOptimize as MonoGlobalOptimize
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.LetGroup as LetGroup
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.MonoOpt.TaggedUnions as TaggedUnions
import Compiler.MonoOpt.Representation as Representation
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.MonoOpt.Staging as Staging
import Compiler.Monomorphize.Diff as MonoDiff
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.Monomorphize.Solver.Monomorphize as MonoSolver
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Subst.Monomorphize as Monomorphize
import Compiler.Monomorphize.ValidateForms as ValidateForms
import Compiler.Monomorphize.ValidateLayout as ValidateLayout
import Compiler.Monomorphize.DynamicTypes as DynamicTypes
import Compiler.Monomorphize.PortTypes as PortTypes
import Compiler.Monomorphize.ValidateLimits as ValidateLimits
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.PreMono.EtaExpand as EtaExpand
import Compiler.PreMono.Fresh as Fresh
import Compiler.PreMono.InlineSimplify as InlineSimplify
import Compiler.PreMono.TypedDebugValues as TypedDebugValues
import Compiler.PreMono.TypedKernelValues as TypedKernelValues
import Dict
import Set
import System.Crash exposing (crash)



-- ============================================================================
-- PREPARATION
-- ============================================================================


{-| Returns the `( useSolverRoots, censusOn )` flags that id assignment
(`Compiler.PreMono.EntryPrep.assignIn`) takes for the configured engine.

The solver engine gets `True` and `mono.lss.arrowCensus`. The subst and diff
engines get `( False, False )`.

-}
assignFlagsFor : Config.EcoConfig -> ( Bool, Bool )
assignFlagsFor ecoConfig =
    case ecoConfig.mono.engine of
        Config.EngineSolver ->
            ( True, ecoConfig.mono.lss.arrowCensus )

        Config.EngineSubst ->
            ( False, False )

        Config.EngineDiff ->
            ( False, False )


{-| Returns the typed graph with its ids assigned. When the `main` of module
`rootHome` is a `Program`, its flags are classified too, and an eco/system
`Environment` program gets its flags init, as
`Compiler.PreMono.EntryPrep.assignIn` describes.

Ids exist from here on, so a pre-mono pass that creates or copies a node must
mint fresh ids for it through `Compiler.PreMono.Fresh`.

-}
prepareRoot : Config.EcoConfig -> ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> EntryPrep.Assigned
prepareRoot ecoConfig rootHome typedGraph =
    EntryPrep.assignIn (assignFlagsFor ecoConfig) rootHome "main" typedGraph



-- ============================================================================
-- PRE-MONOMORPHIZATION
-- ============================================================================


{-| What `preMono` returns: the rewritten graph with its id state, and each
pass's metrics. A pass that was not run reports its `emptyMetrics`.

`etaFacts` is what the η-expansion read of a global that a body names
(`EtaExpand.runWithFacts`). It is `Nothing` when a pass ran whose reads of other
definitions are not known: the pre-mono inliner, which copies their bodies.

-}
type alias PreMono =
    { assigned : EntryPrep.Assigned
    , aliasForward : AliasForward.Metrics
    , etaExpand : EtaExpand.Metrics
    , debugValues : TypedDebugValues.Metrics
    , kernelValues : TypedKernelValues.Metrics
    , inline : InlineSimplify.Metrics
    , etaFacts : Maybe (TOpt.Global -> List Int)
    }


{-| Returns the prepared graph after the pre-monomorphization passes, with
each pass's metrics.

The passes run in this order, each on the output of the one before:

  - Alias forwarding (`Compiler.PreMono.AliasForward`), which points
    references to a definition that only names another global at that global.
    It runs first because η-expansion reads a callee's declared arity, and
    after forwarding that is the target's arity.
  - η-expansion to declared arity (`Compiler.PreMono.EtaExpand`).
    It runs before the inliner, so that the inliner sees more saturated calls.
  - Typed `Debug` values (`Compiler.PreMono.TypedDebugValues`), always run. It is
    for `Debug.toString` and `Debug.log` used as function values: a lambda around a
    full call is compiled with the type of the value to print.
  - Typed kernel values (`Compiler.PreMono.TypedKernelValues`), always run. It
    does the same, by rules of its own, for a polymorphic kernel used as a function
    value, so that the closure takes and returns values in the representation of
    its Elm type.
    `inline.etaKernels` extends it to some other kernels.
  - The pre-mono inliner (`Compiler.PreMono.InlineSimplify`), run only when
    `inline.preMono` is on.

Alias forwarding runs when `inline.aliasForward` or `inline.report` is on, and
η-expansion when `inline.etaExpand` or `inline.report` is on. With only
`inline.report` on, the pass is run for its metrics and leaves the graph and
id state unchanged.

-}
preMono : Config.EcoConfig -> EntryPrep.Assigned -> PreMono
preMono ecoConfig assignedRaw =
    let
        ( assigned0, afwdMetrics ) =
            if ecoConfig.inline.aliasForward || ecoConfig.inline.report then
                let
                    ( gAfwd, stateAfwd, metrics ) =
                        AliasForward.run ecoConfig.inline assignedRaw.mvarState assignedRaw.graph
                in
                ( { assignedRaw | graph = gAfwd, mvarState = stateAfwd }, metrics )

            else
                ( assignedRaw, AliasForward.emptyMetrics )

        ( assignedEta, etaMetrics, etaFacts ) =
            if ecoConfig.inline.etaExpand || ecoConfig.inline.report then
                let
                    done =
                        EtaExpand.runWithFacts ecoConfig.names.stable ecoConfig.inline assigned0.mvarState assigned0.graph
                in
                ( { assigned0 | graph = done.graph, mvarState = done.state }, done.metrics, done.facts )

            else
                ( assigned0, EtaExpand.emptyMetrics, \_ -> [] )

        ( assignedDebug, debugMetrics ) =
            let
                ( gDebug, stateDebug, metrics ) =
                    TypedDebugValues.run assignedEta.mvarState assignedEta.graph
            in
            ( { assignedEta | graph = gDebug, mvarState = stateDebug }, metrics )

        ( assignedKernel, kernelMetrics ) =
            let
                ( gKernel, stateKernel, metrics ) =
                    TypedKernelValues.runWith ecoConfig.names.stable ecoConfig.inline.etaKernels assignedDebug.mvarState assignedDebug.graph
            in
            ( { assignedDebug | graph = gKernel, mvarState = stateKernel }, metrics )

        ( assigned1, preInlineMetrics ) =
            if ecoConfig.inline.preMono then
                let
                    ( g1, state1, metrics ) =
                        InlineSimplify.optimizeWith ecoConfig.names.stable ecoConfig.inline assignedKernel.mvarState assignedKernel.graph
                in
                ( { assignedKernel | graph = g1, mvarState = state1 }, metrics )

            else
                ( assignedKernel, InlineSimplify.emptyMetrics )
    in
    { assigned = assigned1
    , aliasForward = afwdMetrics
    , etaExpand = etaMetrics
    , debugValues = debugMetrics
    , kernelValues = kernelMetrics
    , inline = preInlineMetrics
    , etaFacts =
        if ecoConfig.inline.preMono then
            Nothing

        else
            Just etaFacts
    }


{-| Under `mono.validate`, checks the bodies of the `Define` and `TrackedDefine`
nodes for missing or repeated lambda and arrow ids, with
`Compiler.PreMono.Fresh.assertMinted`. Returns `Ok ()` when
`mono.validate` is off.

A repeated id is the failure this exists for: a copy that kept its ids leaves
two bodies under one id. Nodes of other kinds are not checked. Arrows that share
a solver root, and so one arrow id, also fail.

-}
checkMinted : Config.EcoConfig -> EntryPrep.Assigned -> Result String ()
checkMinted ecoConfig assigned =
    if ecoConfig.mono.validate then
        Fresh.assertMinted assigned.graph
            |> Result.mapError (\message -> "pre-mono identity validator: " ++ message)

    else
        Ok ()



-- ============================================================================
-- MONOMORPHIZATION
-- ============================================================================


{-| Returns the monomorphized graph for the program whose entry is `main`,
using the engine `mono.engine` selects, together with the LSS census text.

`EngineSubst` and `EngineSolver` each run one engine. `EngineDiff` runs both and
compares their graphs as `Compiler.Monomorphize.Diff` describes, without using
`mono.limits` or `mono.lss`. It returns the subst engine's graph, or `Err` on a
difference. The census is present only when `EngineSolver` ran and produced one,
which `mono.lss.report` controls.

A `test.shuffle` other than 0 renumbers the graph (`Compiler.Monomorphize.Shuffle`).
The result is `Err` when `names.monoKeys` is on and `names.stable` off.

-}
monomorphize : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String )
monomorphize ecoConfig globalTypeEnv assigned =
    monomorphizeEntry ecoConfig "main" globalTypeEnv assigned


{-| Returns what `monomorphize` does, but taking the top-level value named
`entry` as the entry point instead of `main`.
-}
monomorphizeEntry : Config.EcoConfig -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String )
monomorphizeEntry ecoConfig entry globalTypeEnv assigned =
    monomorphizeEntryWithKeys ecoConfig entry globalTypeEnv assigned
        |> Result.map (\( g, report, _ ) -> ( g, report ))


{-| Returns what `monomorphize` does, with the engine's other output
(`MonoSolver.Dumps`), such as the dump of the monomorphization keys. Only the
solver engine gives any.
-}
monomorphizeWithDump : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, MonoSolver.Dumps )
monomorphizeWithDump ecoConfig globalTypeEnv assigned =
    monomorphizeEntryWithKeys ecoConfig "main" globalTypeEnv assigned


{-| Returns the work of `monomorphizeWithDump` cut into the stages of the solver
engine (`MonoSolver.Staged`), so that they can be run and timed one by one. The run
of another engine is not divided. `state` is the state file of the last build
(`names.specState`), which only the solver engine reads.
-}
monomorphizeStaged : SpecState.Input -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> MonoSolver.Staged
monomorphizeStaged state ecoConfig globalTypeEnv assigned =
    monomorphizeEntryStaged state ecoConfig "main" globalTypeEnv assigned
        -- With `test.shuffle` set, renumber the SpecIds and closures.
        |> MonoSolver.mapStaged (Result.map (\( g, report, dumps ) -> ( Shuffle.shuffleGraph ecoConfig.test.shuffle g, report, dumps )))


{-| Runs `monomorphizeStaged` to its end, and returns the graph with what the run
gives back about the state file.
-}
monomorphizeWithState : SpecState.Input -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, SpecState.Output )
monomorphizeWithState state ecoConfig globalTypeEnv assigned =
    MonoSolver.runStaged (monomorphizeStaged state ecoConfig globalTypeEnv assigned)
        |> Result.map (\( g, _, dumps ) -> ( g, dumps.state ))


{-| Returns what `monomorphizeWithDump` does, with the entry point `entry` in place
of `main`. No state file is read.
-}
monomorphizeEntryWithKeys : Config.EcoConfig -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, MonoSolver.Dumps )
monomorphizeEntryWithKeys ecoConfig entry globalTypeEnv assigned =
    MonoSolver.runStaged (monomorphizeEntryStaged SpecState.noInput ecoConfig entry globalTypeEnv assigned)
        |> Result.map (\( g, report, dumps ) -> ( Shuffle.shuffleGraph ecoConfig.test.shuffle g, report, dumps ))


{-| Returns the stages of the configured engine's run on the entry point `entry`.
The renumbering of `test.shuffle` is left to the callers.
-}
monomorphizeEntryStaged : SpecState.Input -> Config.EcoConfig -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> MonoSolver.Staged
monomorphizeEntryStaged state ecoConfig entry globalTypeEnv assigned =
    if ecoConfig.names.monoKeys && not ecoConfig.names.stable then
        MonoSolver.Finished (Err "names.monoKeys requires names.stable (NAME_002)")

    else
        case ecoConfig.mono.engine of
            Config.EngineSubst ->
                singleStage (\() -> Monomorphize.monomorphizeWithLimitsAssigned ecoConfig.names.stable ecoConfig.mono.limits entry globalTypeEnv assigned)

            Config.EngineSolver ->
                -- test.shuffleSolver and the solver's checks and probes are read there.
                MonoSolver.monomorphizeStaged state ecoConfig.test ecoConfig.names ecoConfig.mono.lss ecoConfig.mono.limits entry globalTypeEnv assigned

            Config.EngineDiff ->
                singleStage (\() -> MonoDiff.runAssigned ecoConfig.names.stable ecoConfig.mono.diffDump entry globalTypeEnv assigned)


{-| Returns `run` as the one stage of an engine that gives no census and no dumps.
-}
singleStage : (() -> Result String Mono.MonoGraph) -> MonoSolver.Staged
singleStage run =
    MonoSolver.Stage "monomorphization" (\() -> MonoSolver.Finished (Result.map (\g -> ( g, Nothing, noDumps )) (run ())))


{-| The dumps of an engine that gives none.
-}
noDumps : MonoSolver.Dumps
noDumps =
    { keys = Nothing, names = [], loop = Nothing, state = SpecState.noOutput }


{-| Returns the graph unchanged, or `Err` with a `STAGE ARITY LIMIT` message
listing every closure whose parameters plus captured variables are more than a
closure stage can hold (`Compiler.Monomorphize.ValidateLimits.check`).

The check does not depend on `mono.validate`.

-}
checkStageArity : Mono.MonoGraph -> Result String Mono.MonoGraph
checkStageArity g =
    case ValidateLimits.check g of
        [] ->
            Ok g

        violations ->
            Err ("STAGE ARITY LIMIT\n" ++ String.join "\n" violations)


{-| Returns the graph with the type at each call of the kernels `from` and
`witnessFor` of eco/experimental's `Dynamic` recorded in the call's
`CallInfo.printType` (`Compiler.Monomorphize.DynamicTypes`).

Returns `Err` with a `DYNAMIC TYPE` message when a witness is asked for a type that
cannot have one, such as a type with a function in it or with a type variable that
nothing fixed. The check does not depend on `mono.validate`.

It must run before `representation`, so that the types it records are those of the
program.

-}
checkDynamic : Mono.MonoGraph -> Result String Mono.MonoGraph
checkDynamic =
    DynamicTypes.run


{-| Returns the graph unchanged, or `Err` with a `PORT TYPE` message listing the port
payload types and the host flags type that cannot cross a port, as
`Compiler.Monomorphize.PortTypes` describes. It must run after monomorphization and
before `representation`. The check does not depend on `mono.validate`.
-}
checkPortTypes : Mono.MonoGraph -> Result String Mono.MonoGraph
checkPortTypes =
    PortTypes.check


{-| Under `mono.validate`, returns the graph unchanged or `Err` with every
layout disagreement `Compiler.Monomorphize.ValidateLayout.validate` finds.
Returns the graph unchanged when `mono.validate` is off.
-}
checkLayout : Config.EcoConfig -> Mono.MonoGraph -> Result String Mono.MonoGraph
checkLayout ecoConfig g =
    if ecoConfig.mono.validate then
        case ValidateLayout.validate g of
            [] ->
                Ok g

            violations ->
                Err
                    ("ECO_VALIDATE_MONO: "
                        ++ String.fromInt (List.length violations)
                        ++ " MONO_029 layout violations\n"
                        ++ String.join "\n" violations
                    )

    else
        Ok g



-- ============================================================================
-- REPRESENTATION
-- ============================================================================


{-| Chooses cheaper forms for some custom types and rewrites the graph to them, and
returns it with report lines. Each choice has its switch:

  - `repr.eraseWrappers` replaces wrapper types by the type of their one field
    (`Compiler.MonoOpt.EraseWrappers`).
  - `repr.nullableMaybe` represents a nullable type, `Maybe` or with
    `repr.nullableUser` a type of the same shape, without a constructor object
    (`Compiler.MonoOpt.NullableMaybe`).
  - `repr.taggedUnions` records the types whose values are to be tagged words
    (`Compiler.MonoOpt.TaggedUnions`).

The first two are applied in one rewrite of the graph, and the third is chosen on
the result. With `repr.census` set, the data of the constructor census is recorded
too.

A value can reach a place that knows it by another type than the one it was built
with. Such a pair of types is a _meet_
(`Compiler.Monomorphize.RepresentationMeets`), and is a fault when the two are
represented differently in a way the module rules out. Under `mono.validate` or
`repr.validate` the meets are checked. When erasure or the nullable choice is on,
the result is `Err` for a fault that is reported after the passes and not before them.
It is also `Err` when `EraseWrappers.check` finds a fault, or when the meets of the erased
graph, or a choice made from them, are not what the passes worked with. When both are
off, the faults found are a report line. Last, `Compiler.Monomorphize.ValidateForms` checks,
without the meets, that every value has one form, where `checksForms` says so.

With all these settings off, the graph is returned unchanged.

-}
representation : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Result String ( Mono.MonoGraph, List String )
representation ecoConfig typeEnv graph =
    let
        anyPass =
            ecoConfig.repr.eraseWrappers || ecoConfig.repr.nullableMaybe

        checks =
            ecoConfig.mono.validate || ecoConfig.repr.validate

        tagNeeded =
            ecoConfig.repr.taggedUnions || ecoConfig.repr.census /= Nothing
    in
    if not anyPass && not checks && not tagNeeded then
        Ok ( graph, [] )

    else
        let
            (Mono.MonoGraph given) =
                graph

            program : RepresentationChoice.Program
            program =
                { ctorShapes = given.ctorShapes, flagsDecoder = given.flagsDecoder }

            facts : Array.Array (Maybe RepresentationChoice.Facts)
            facts =
                Array.map (Maybe.map RepresentationChoice.factsOfNode) given.nodes

            -- The decisions first, from the facts alone, then one rewrite of the nodes for the erasure and
            -- the nullable types (`Representation.run`).
            inputs : RepresentationChoice.Inputs
            inputs =
                RepresentationChoice.inputsOf program facts

            decide : RepresentationChoice.Inputs -> RepresentationChoice.Choices
            decide given1 =
                RepresentationChoice.choose ecoConfig typeEnv program given1 (Array.map (Maybe.andThen .ctor) facts)

            choices : RepresentationChoice.Choices
            choices =
                decide inputs

            plan =
                choices.plan

            erasing =
                not (EraseWrappers.erasableIsEmpty plan.erasable)

            nullOpts =
                { userTypes = ecoConfig.repr.nullableUser }

            ( nulled, eraseStats, nullStats ) =
                Representation.run plan choices.nullable graph

            -- Built only under `inline.report`, since the census walks every meet.
            -- The passes never see a move-only meet (`RepresentationMeets.ofFacts`); the report counts
            -- them from a collection that keeps them.
            eraseReport =
                if ecoConfig.repr.eraseWrappers && ecoConfig.inline.report then
                    let
                        allMeets =
                            RepresentationMeets.ofFacts True (Array.map (Maybe.map .meets) facts)
                    in
                    [ EraseWrappers.renderStats { eraseStats | skippedMoveOnly = List.length (List.filter RepresentationMeets.movesOnly allMeets) }
                        ++ "; kernel-visible type constructors "
                        ++ String.fromInt (KernelVisible.size choices.kernelVisible)
                        ++ " (from "
                        ++ String.fromInt (KernelVisible.rootCount choices.kernelVisible)
                        ++ " root types); meets "
                        ++ String.fromInt (List.length allMeets)
                    , meetsVarCensus allMeets
                    ]

                else
                    []

            nullReport =
                case nullStats of
                    Just st ->
                        [ NullableMaybe.renderStats st ]

                    Nothing ->
                        []

            -- The carried-over meets against a second collection on the erased graph: every meet of the
            -- second must be among the carried ones (by layout keys and `root`), and the nullable and
            -- tagged-union decisions taken from the two must be the same. The carried list may hold more,
            -- those of an expression that the erasure removed (`RepresentationMeets.translate`). The kernel-visibility set is not compared: a
            -- second collection can hold more (it descends into the field of an erased wrapper
            -- standing for a kernel's type variable, e.g. `Maybe String` in `Bytes.decode`'s `Maybe W`,
            -- `type W = W (Maybe String)`), so each comparison uses one set on both sides.
            carryViolations =
                case ( checks, erasing ) of
                    ( True, True ) ->
                        let
                            ( erased, _, _ ) =
                                Representation.run plan Nothing graph

                            kvRecollected =
                                KernelVisible.compute typeEnv erased

                            meetsRecollected =
                                RepresentationMeets.collect erased

                            meetKeys ms =
                                List.map
                                    (\m ->
                                        Mono.toComparableLayoutType m.a
                                            ++ " | "
                                            ++ Mono.toComparableLayoutType m.b
                                            ++ (if m.root then
                                                    " | root"

                                                else
                                                    " | interior"
                                               )
                                    )
                                    ms
                                    |> Set.fromList

                            carriedKeys =
                                meetKeys choices.meetsErased

                            missing =
                                Set.diff (meetKeys meetsRecollected) carriedKeys

                            nullableKeys (Mono.MonoGraph r) =
                                Mono.layoutMapFoldl (\t _ acc -> Mono.toComparableLayoutType t :: acc) [] r.repr.nullable
                                    |> Set.fromList

                            decisionDiffers =
                                ecoConfig.repr.nullableMaybe
                                    && (nullableKeys (Tuple.first (NullableMaybe.run nullOpts choices.kernelVisibleErased meetsRecollected erased))
                                            /= nullableKeys nulled
                                       )

                            tagKeys kvX meetsX =
                                Mono.layoutMapFoldl
                                    (\t decision acc ->
                                        case decision of
                                            Ok _ ->
                                                Mono.toComparableLayoutType t :: acc

                                            Err _ ->
                                                acc
                                    )
                                    []
                                    (TaggedUnions.choose kvX meetsX ((\(Mono.MonoGraph r) -> r.repr.nullable) nulled) ((\(Mono.MonoGraph r) -> r.ctorShapes) nulled))
                                    |> Set.fromList

                            tagDiffers =
                                tagNeeded && tagKeys kvRecollected choices.meetsErased /= tagKeys kvRecollected meetsRecollected

                            sample keys =
                                Set.toList keys |> List.take 5 |> String.join "; "
                        in
                        List.filterMap identity
                            [ if Set.isEmpty missing then
                                Nothing

                              else
                                Just ("representation: the meets carried over the erasure lack some of a second collection: " ++ sample missing)
                            , if decisionDiffers then
                                Just "representation: the nullable types chosen from the kernel-visibility set and meets carried over the erasure differ from those chosen from a second collection"

                              else
                                Nothing
                            , if KernelVisible.sameAs kvRecollected (RepresentationChoice.kernelVisibleAfter typeEnv inputs plan) then
                                Nothing

                              else
                                Just "representation: the kernel-visible types closed from the erased roots differ from those of the erased graph"
                            , if tagDiffers then
                                Just "representation: the tagged unions chosen with the meets carried over the erasure differ from those chosen with a second collection"

                              else
                                Nothing
                            ]

                    _ ->
                        []

            -- The decisions may not depend on the order of the inputs or on how often each is given: a build that
            -- keeps the inputs of the last one has neither.
            orderViolations : List String
            orderViolations =
                if checks then
                    List.map ((++) "representation: decided otherwise from the same inputs, each once and in reverse: ")
                        (RepresentationChoice.differences choices (decide (RepresentationChoice.distinct inputs)))

                else
                    []

            -- RepresentationMeets reports the meets of the graph as it is. Some exist before any pass
            -- (a spec that keeps a type variable nothing fixed, reached by a concrete view whose values
            -- it never reads), so with a pass on only the violations it introduced count.
            ( violations, baselineReport ) =
                if checks then
                    let
                        after =
                            RepresentationMeets.validate nulled
                    in
                    if anyPass then
                        let
                            before =
                                Set.fromList (RepresentationMeets.validate graph)
                        in
                        ( orderViolations ++ carryViolations ++ EraseWrappers.check nulled ++ List.filter (\v -> not (Set.member v before)) after, [] )

                    else
                        ( [], [ "repr-validate: " ++ String.fromInt (List.length after) ++ " pre-existing interior meets of differing slot kinds" ++ String.concat (List.map (\v -> "\n  " ++ v) after) ] )

                else
                    ( [], [] )
        in
        case violations of
            [] ->
                let
                    ( final, tagReport ) =
                        case choices.tagged of
                            Just tagged ->
                                recordTagged ecoConfig choices.kernelVisibleFinal tagged nulled

                            Nothing ->
                                ( nulled, [] )
                in
                (if checksForms ecoConfig then
                    ValidateForms.check "after the choice of the forms" final

                 else
                    Ok final
                )
                    |> Result.map (\checked -> ( checked, eraseReport ++ nullReport ++ tagReport ++ baselineReport ))

            _ ->
                Err
                    ("ECO_VALIDATE_REPR: "
                        ++ String.fromInt (List.length violations)
                        ++ " representation violations\n"
                        ++ String.join "\n" violations
                    )



{-| Records the tagged unions in the graph, if they are used, and what the census of the
constructors needs, if there is one. The strings are report lines.
-}
recordTagged : Config.EcoConfig -> KernelVisible.KvSet -> TaggedUnions.TagChoice -> Mono.MonoGraph -> ( Mono.MonoGraph, List String )
recordTagged ecoConfig kernelVisible tagged (Mono.MonoGraph r) =
    let
        repr =
            r.repr

        withTagged =
            if ecoConfig.repr.taggedUnions then
                { repr | tagged = TaggedUnions.taggedForms tagged }

            else
                repr

        withCensus =
            case ecoConfig.repr.census of
                Just _ ->
                    { withTagged
                        | kernelVisible = KernelVisible.ctorList kernelVisible
                        , tagCensus = TaggedUnions.censusLabels r.ctorShapes tagged
                    }

                Nothing ->
                    withTagged
    in
    ( Mono.MonoGraph { r | repr = withCensus }
    , if ecoConfig.repr.taggedUnions && ecoConfig.inline.report then
        [ TaggedUnions.renderStats tagged ]

      else
        []
    )


-- ============================================================================
-- POST-MONOMORPHIZATION INLINING
-- ============================================================================


{-| Returns the graph after the post-monomorphization inliner
(`Compiler.MonoOpt.InlineSimplify`), with its metrics.

First, `Compiler.MonoOpt.FloatMinMax` gives the `Float` specializations of `max`,
`min` and `clamp` their own bodies, so that inlined copies have them. With
`inline.postMono` off, that is the only change and the metrics are empty.

With `list.chunks` on, the `List` functions that `Compiler.MonoOpt.ListTemplate`
compiles to template ops are added to the inliner's blacklist. Code generation
replaces the bodies of their specializations, and a copy already inlined into a
caller would escape that. The blacklist goes by name, so it covers every
specialization of a function on it.

Before anything is copied, `LetGroup.orderGroupCaptures` puts the captures of each closure in
the order they will be stored in, so that every copy holds them in that order (invariant
LSS_047), and `LambdaHome.recordFrom` notes which specialization each closure was written in.

-}
inline : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics )
inline ecoConfig given =
    let
        ordered =
            LetGroup.orderGroupCaptures given
    in
    inlineBodies ecoConfig ordered
        |> Tuple.mapFirst (LambdaHome.recordFrom ordered)


{-| Does what `inline` says, but for the notes about closures.
-}
inlineBodies : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics )
inlineBodies ecoConfig monoGraph0 =
    let
        effectiveInlineConfig =
            case ListTemplate.blacklist ecoConfig of
                [] ->
                    ecoConfig.inline

                extra ->
                    let
                        cfg =
                            ecoConfig.inline
                    in
                    { cfg | blacklist = cfg.blacklist ++ extra }

        -- The report counts also list the bodies copied (`Metrics.copies`), which the check of value 8
        -- in `test.loopCheck` needs, and that of value 64.
        checked =
            modBy 2 (ecoConfig.test.loopCheck // 64) == 1

        reportedConfig =
            { effectiveInlineConfig | report = effectiveInlineConfig.report || modBy 2 (ecoConfig.test.loopCheck // 8) == 1 || checked }
    in
    let
        monoGraph1 =
            FloatMinMax.rewrite monoGraph0
    in
    if ecoConfig.inline.postMono then
        let
            ( Mono.MonoGraph optimized, metrics ) =
                MonoInlineSimplify.optimize reportedConfig monoGraph1
        in
        if checked then
            ( Mono.MonoGraph
                { optimized
                    | nameCensus = Dict.union (Dict.fromList (MonoInlineSimplify.aloneCounts reportedConfig monoGraph1 (Mono.MonoGraph optimized) metrics)) optimized.nameCensus
                }
            , metrics
            )

        else
            ( Mono.MonoGraph optimized, metrics )

    else
        ( monoGraph1, MonoInlineSimplify.emptyMetrics )


{-| Returns the graph with some of the `case` expressions folded that match on a value
built by a known constructor in the same function
(`Compiler.MonoOpt.KnownCtorCase`), when `repr.knownCtorCase` is on. With only
`inline.report` on, the graph is unchanged.

The text returned is the census line of such sites, or empty when both settings are
off. This step comes after `inline`, whose inlining creates such sites.

-}
knownCtorCase : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, String )
knownCtorCase ecoConfig graph =
    if ecoConfig.repr.knownCtorCase || ecoConfig.inline.report then
        KnownCtorCase.run { fold = ecoConfig.repr.knownCtorCase } graph
            |> Tuple.mapSecond KnownCtorCase.renderStats

    else
        ( graph, "" )


{-| Returns the graph with the specializations that nothing reachable still
references removed (`Compiler.Monomorphize.Prune.pruneAfterInline`), when
`inline.pruneDead` is on; otherwise the graph unchanged.

Inlining can leave a specialization unreferenced.
Reachability is computed from the references in the current bodies.

-}
prune : Config.EcoConfig -> Mono.MonoGraph -> Mono.MonoGraph
prune ecoConfig inlinedGraph =
    if ecoConfig.inline.pruneDead then
        Prune.pruneAfterInline (AbiCloning.calledHomes inlinedGraph) inlinedGraph

    else
        inlinedGraph


{-| Under `mono.validate` with `inline.pruneDead` on, checks that the graph is
closed: that every specialization a live node references is itself live.
Returns `Ok ()` when either flag is off.

The references are collected by `Compiler.IR.Mono.Traverse.collectSpecEdges`,
the same collector the prune walks, so it catches a prune that removed a
specialization still referenced through a shape the collector sees; a
reference shape the collector misses goes undetected here too. The `Err`
message names one dangling reference and gives the total count.

-}
checkPruned : Config.EcoConfig -> Mono.MonoGraph -> Result String ()
checkPruned ecoConfig (Mono.MonoGraph record) =
    if not (ecoConfig.mono.validate && ecoConfig.inline.pruneDead) then
        Ok ()

    else
        let
            isLive specId =
                case Array.get specId record.nodes of
                    Just (Just _) ->
                        True

                    _ ->
                        False

            -- Hoisted: `collectSpecEdges` walks the whole graph, so computing
            -- it inside the fold would be quadratic in the spec count.
            edges =
                MonoTraverse.collectSpecEdges record.nodes

            dangling =
                Array.foldl
                    (\entry ( specId, acc ) ->
                        case entry of
                            Nothing ->
                                ( specId + 1, acc )

                            Just _ ->
                                ( specId + 1
                                , case Array.get specId edges |> Maybe.andThen identity of
                                    Just targets ->
                                        List.foldl
                                            (\t a ->
                                                if isLive t then
                                                    a

                                                else
                                                    ( specId, t ) :: a
                                            )
                                            acc
                                            targets

                                    Nothing ->
                                        acc
                                )
                    )
                    ( 0, [] )
                    record.nodes
                    |> Tuple.second
        in
        case dangling of
            [] ->
                Ok ()

            ( from, to ) :: rest ->
                Err
                    ("MONO_011: post-inline prune removed a LIVE specialization — spec "
                        ++ String.fromInt from
                        ++ " references pruned spec "
                        ++ String.fromInt to
                        ++ " ("
                        ++ String.fromInt (1 + List.length rest)
                        ++ " dangling references in total). The edge collector "
                        ++ "(MonoTraverse.collectSpecEdges) missed a reference shape."
                    )



-- ============================================================================
-- GLOBAL OPTIMIZATION
-- ============================================================================


{-| What the global optimization step returns besides the final graph: each
piece's statistics, and the census texts, which are taken from intermediate
graphs. A piece that was not run reports empty statistics, and a census that
was not asked for is `Nothing`.
-}
type alias GlobalOptResult =
    { goStats : MonoGlobalOptimize.GlobalOptStats
    , cseStats : MonoCse.Stats
    , cseCensus : Maybe String
    , dedupeStats : CafDedupe.Stats
    , cafCensusPre : Maybe String
    , hoistStats : CafHoist.Stats
    }


{-| Returns the graph after `Compiler.MonoOpt.GlobalOptimize` global
optimization, with its statistics, under the configuration's
`mono.lss.stamp.census`, `mono.lss.report`, `mono.stagingReport` and `borrow`
settings. The value 4 in `test.permutePicks` makes one of its passes,
`Compiler.MonoOpt.AbiCloning`, walk the nodes in reverse, as a probe for dependence
on their order.
-}
globalOptCore : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats )
globalOptCore ecoConfig simplifiedGraph =
    MonoGlobalOptimize.globalOptimizeWithStats
        (Bitwise.and ecoConfig.test.permutePicks 4 /= 0)
        ecoConfig.mono.lss.stamp.census
        ecoConfig.mono.lss.report
        ecoConfig.mono.stagingReport
        ecoConfig.borrow
        simplifiedGraph


{-| Returns the graph after common subexpression elimination of pure calls
(`Compiler.MonoOpt.Cse`) when `cse.enabled` is on, or of hash calls only when
`cse.hashMerge` is on instead, and starts the
`GlobalOptResult` with the global optimization statistics it is given.

Under `cse.report`, the CSE census is taken of the input graph, before
elimination. This piece comes after `globalOptCore` and before `dedupe`.

-}
cse : Config.EcoConfig -> ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats ) -> ( Mono.MonoGraph, GlobalOptResult )
cse ecoConfig ( goGraph, goStats ) =
    let
        cseCfg =
            ecoConfig.cse

        cseCensus =
            if cseCfg.report then
                Just (CseCensus.report "" cseCfg.minCost goGraph)

            else
                Nothing

        -- General CSE merges hashes too; otherwise the hash-only mode, on by
        -- default, merges repeated hashes of one value.
        ( cseGraph, cseStats ) =
            if cseCfg.enabled then
                MonoCse.run
                    { minCost = cseCfg.minCost, maxPerDef = cseCfg.maxPerDef, mode = MonoCse.General }
                    goGraph

            else if cseCfg.hashMerge then
                MonoCse.run
                    { minCost = cseCfg.minCost, maxPerDef = cseCfg.maxPerDef, mode = MonoCse.HashOnly }
                    goGraph

            else
                ( goGraph, MonoCse.emptyStats )
    in
    ( cseGraph
    , { goStats = goStats
      , cseStats = cseStats
      , cseCensus = cseCensus
      , dedupeStats = CafDedupe.emptyStats
      , cafCensusPre = Nothing
      , hoistStats = CafHoist.emptyStats
      }
    )


{-| Returns the graph with equal definitions merged (`Compiler.MonoOpt.CafDedupe`)
when `cafMemo.dedupe` is on, recording the statistics in the result.

Under `cafMemo.census`, the CAF census is then taken of the deduplicated
graph, so before `hoist` runs. A _CAF_ is a top-level value without parameters.

-}
dedupe : Config.EcoConfig -> ( Mono.MonoGraph, GlobalOptResult ) -> ( Mono.MonoGraph, GlobalOptResult )
dedupe ecoConfig ( cseGraph, carry ) =
    let
        cafMemo =
            ecoConfig.cafMemo

        ( optimizedGraph, dedupeStats ) =
            if cafMemo.dedupe then
                CafDedupe.run cseGraph

            else
                ( cseGraph, CafDedupe.emptyStats )

        cafCensusPre =
            if cafMemo.census then
                Just (CafCensus.report "caf-census" { minNodes = cafMemo.hoist.minNodes } optimizedGraph)

            else
                Nothing
    in
    ( optimizedGraph, { carry | dedupeStats = dedupeStats, cafCensusPre = cafCensusPre } )


{-| Returns the graph after CAF hoisting (`Compiler.MonoOpt.CafHoist`) when
`cafMemo.hoist.enabled` is on, or after its data-only mode when only
`cafMemo.hoist.constData` is, recording the statistics in the result.

Crashes when the limit `cafMemo.hoist.maxHoists` made the pass leave a candidate in place.

-}
hoist : Config.EcoConfig -> ( Mono.MonoGraph, GlobalOptResult ) -> ( Mono.MonoGraph, GlobalOptResult )
hoist ecoConfig ( optimizedGraph, carry ) =
    let
        hoistCfg =
            ecoConfig.cafMemo.hoist

        ( hoistedGraph, hoistStats ) =
            if hoistCfg.enabled || hoistCfg.constData then
                CafHoist.run
                    { minNodes = hoistCfg.minNodes
                    , maxHoists = hoistCfg.maxHoists
                    , dataOnly = not hoistCfg.enabled
                    }
                    optimizedGraph

            else
                ( optimizedGraph, CafHoist.emptyStats )
    in
    if hoistStats.skippedBudget > 0 then
        -- Which candidates a full budget leaves out depends on SpecId order, and the output must not.
        crash
            ("CAF hoisting: "
                ++ String.fromInt hoistStats.skippedBudget
                ++ " candidates over the budget cafMemo.hoist.maxHoists = "
                ++ String.fromInt hoistCfg.maxHoists
                ++ "; raise it"
            )

    else
        ( hoistedGraph, { carry | hoistStats = hoistStats } )


{-| Under `mono.validate`, returns the graph unchanged or `Err` with every
violation that `Compiler.MonoOpt.Staging.checkClosureStaging` finds: a closure
or tail function whose parameter count differs from its type's first stage.
Returns the graph unchanged when `mono.validate` is off.
-}
checkClosureStaging : Config.EcoConfig -> Mono.MonoGraph -> Result String Mono.MonoGraph
checkClosureStaging ecoConfig g =
    if ecoConfig.mono.validate then
        case Staging.checkClosureStaging g of
            [] ->
                Ok g

            violations ->
                Err ("ECO_VALIDATE_MONO: " ++ String.fromInt (List.length violations) ++ " GOPT_001 violations\n" ++ String.join "\n" violations)

    else
        Ok g


{-| Under `mono.validate` or `repr.validate`, returns the graph that code is generated from
unchanged, or `Err` with the faults that `Compiler.Monomorphize.ValidateForms.validate`
finds: a value that two places hold in different forms. `representation` makes the same
check, before the passes that follow it. Returns the graph unchanged when `checksForms` is
`False`.
-}
checkForms : Config.EcoConfig -> Mono.MonoGraph -> Result String Mono.MonoGraph
checkForms ecoConfig g =
    if checksForms ecoConfig then
        ValidateForms.check "before code generation" g

    else
        Ok g


{-| Tells whether `ValidateForms` runs: under `mono.validate` or `repr.validate`, for the
graphs of the solver engine. The substitution engine gives some values two types, such as
`Int` and `Float` for one number in a record, whatever forms are chosen.
-}
checksForms : Config.EcoConfig -> Bool
checksForms ecoConfig =
    (ecoConfig.mono.validate || ecoConfig.repr.validate) && ecoConfig.mono.engine == Config.EngineSolver


{-| Renders a census of the meets with a type variable on either side, which can stop
a representation choice, as one line that starts with `repr-meets-var:`.

The meets are counted by where their second type comes from: `Home.name` for a
kernel alias (`RepresentationMeets.ViaKernelAlias`), otherwise `other:` and the
meet's site up to any `->`. An entry is `<label>=<count>/<skipped>`, where `skipped`
counts the meets that the passes leave out (`RepresentationMeets.movesOnly`). The 20
largest entries are shown.

-}
meetsVarCensus : List RepresentationMeets.Meet -> String
meetsVarCensus meets =
    let
        isVar t =
            case t of
                Mono.MVar _ _ ->
                    True

                _ ->
                    False

        label m =
            case m.via of
                RepresentationMeets.ViaKernelAlias home name ->
                    home ++ "." ++ name

                RepresentationMeets.ViaOther ->
                    "other:" ++ Maybe.withDefault m.site (List.head (String.split "->" m.site))

        counts =
            List.foldl
                (\m acc ->
                    if isVar m.a || isVar m.b then
                        Dict.update (label m)
                            (\entry ->
                                let
                                    ( n, skipped ) =
                                        Maybe.withDefault ( 0, 0 ) entry
                                in
                                Just
                                    ( n + 1
                                    , if RepresentationMeets.movesOnly m then
                                        skipped + 1

                                      else
                                        skipped
                                    )
                            )
                            acc

                    else
                        acc
                )
                Dict.empty
                meets
    in
    "repr-meets-var: "
        ++ (Dict.toList counts
                |> List.sortBy (\( _, ( n, _ ) ) -> negate n)
                |> List.take 20
                |> List.map (\( l, ( n, skipped ) ) -> l ++ "=" ++ String.fromInt n ++ "/" ++ String.fromInt skipped)
                |> String.join " "
           )
