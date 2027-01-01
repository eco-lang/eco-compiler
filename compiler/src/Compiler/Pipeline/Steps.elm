module Compiler.Pipeline.Steps exposing
    ( assignFlagsFor, prepareRoot
    , PreMono, preMono, preMonoBeside, PreMonoWithout, preMonoWithout, Known, knownOf, preMonoMore, besideDiffers, checkMinted
    , monomorphize, monomorphizeEntry, monomorphizeWithDump, monomorphizeStaged, monomorphizeWithState, checkStageArity, checkDynamic, checkPortTypes, checkNatives, checkLayout, checkLambdaHomes
    , representation, SourceRows, representationWith, representationBeside, twoFormsBeside
    , inline, InlineInput, prepareInline, inlinePrepared, inlineConfigOf, knownCtorCase, prune, pruneBeside, checkPruned
    , GlobalOptResult, globalOptCore, globalOptCoreWithStages, cse, dedupe, hoist, hoistWith, checkClosureStaging, checkForms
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
find a violation. `checkStageArity`, `checkDynamic`, `checkPortTypes` and `checkNatives`
check whatever the configuration, and `checkDynamic` also records types in the graph that
code generation needs. The others look for mistakes of the compiler's own, and check
only under `mono.validate`, `checkForms` also under `repr.validate`.


# Preparation

@docs assignFlagsFor, prepareRoot


# Pre-monomorphization

@docs PreMono, preMono, preMonoBeside, PreMonoWithout, preMonoWithout, Known, knownOf, preMonoMore, besideDiffers, checkMinted


# Monomorphization

@docs monomorphize, monomorphizeEntry, monomorphizeWithDump, monomorphizeStaged, monomorphizeWithState, checkStageArity, checkDynamic, checkPortTypes, checkNatives, checkLayout, checkLambdaHomes


# Representation

@docs representation, SourceRows, representationWith, representationBeside, twoFormsBeside


# Post-monomorphization inlining

@docs inline, InlineInput, prepareInline, inlinePrepared, inlineConfigOf, knownCtorCase, prune, pruneBeside, checkPruned


# Global optimization

@docs GlobalOptResult, globalOptCore, globalOptCoreWithStages, cse, dedupe, hoist, hoistWith, checkClosureStaging, checkForms

-}

import Array
import Bitwise
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.GivenRows as GivenRows
import Compiler.Facts.Mode as FactsMode
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.CafCensus as CafCensus
import Compiler.MonoOpt.CafDedupeRun as CafDedupeRun
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.MonoOpt.Cse as MonoCse
import Compiler.MonoOpt.CseCensus as CseCensus
import Compiler.MonoOpt.CseRun as CseRun
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.EraseWrappersRun as EraseWrappersRun
import Compiler.MonoOpt.FloatMinMax as FloatMinMax
import Compiler.MonoOpt.GlobalOptimize as MonoGlobalOptimize
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.KnownCtorRun as KnownCtorRun
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.MonoOpt.LetGroup as LetGroup
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.MonoOpt.Representation as Representation
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.MonoOpt.Staging as Staging
import Compiler.MonoOpt.TaggedUnions as TaggedUnions
import Compiler.Monomorphize.Diff as MonoDiff
import Compiler.Monomorphize.DynamicTypes as DynamicTypes
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.PortTypes as PortTypes
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.Monomorphize as MonoSolver
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Subst.Monomorphize as Monomorphize
import Compiler.Monomorphize.ValidateForms as ValidateForms
import Compiler.Monomorphize.ValidateLayout as ValidateLayout
import Compiler.Monomorphize.ValidateLimits as ValidateLimits
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.PreMono.EtaExpand as EtaExpand
import Compiler.PreMono.Fresh as Fresh
import Compiler.PreMono.InlineSimplify as InlineSimplify
import Compiler.PreMono.TypedDebugValues as TypedDebugValues
import Compiler.PreMono.TypedKernelValues as TypedKernelValues
import Data.Map as DMap
import Dict exposing (Dict)
import Kv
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
preMono =
    preMonoBeside EtaExpand.nothingBeside


{-| Does what `preMono` does for a program without the bodies of some definitions, of which
`beside` says what the passes have to know. Each node that is there comes out as in the
whole program. It is not for a config with `inline.preMono`, whose inliner copies bodies,
or `inline.report`, which counts in all of them.
-}
preMonoBeside : EtaExpand.Beside -> Config.EcoConfig -> EntryPrep.Assigned -> PreMono
preMonoBeside beside ecoConfig assigned =
    passes (MakeTables beside) ecoConfig assigned
        |> Tuple.first


{-| What each pass looks up of the whole program. Those of a pass are made from the program as the passes before it leave it.
-}
type alias Tables =
    { forward : AliasForward.Tables
    , eta : EtaExpand.Tables
    , debug : TypedDebugValues.Tables
    , kernel : TypedKernelValues.Tables
    }


{-| Where the tables of the passes come from: each is made from the graph that its pass is given, or all were made before, and then the
graph can be a part of the program.
-}
type Lookups
    = MakeTables EtaExpand.Beside
    | HaveTables Tables


{-| Runs the passes before the monomorphizer, and returns the tables that they used.
-}
passes : Lookups -> Config.EcoConfig -> EntryPrep.Assigned -> ( PreMono, Tables )
passes lookups ecoConfig assignedRaw =
    let
        tablesForward : AliasForward.Tables
        tablesForward =
            case lookups of
                MakeTables _ ->
                    AliasForward.tablesOf assignedRaw.graph

                HaveTables tables ->
                    tables.forward

        tablesEta : EtaExpand.Tables
        tablesEta =
            case lookups of
                MakeTables beside ->
                    EtaExpand.tablesOf beside ecoConfig.inline assigned0.graph

                HaveTables tables ->
                    tables.eta

        tablesDebug : TypedDebugValues.Tables
        tablesDebug =
            case lookups of
                MakeTables _ ->
                    TypedDebugValues.tablesOf assignedEta.graph

                HaveTables tables ->
                    tables.debug

        tablesKernel : TypedKernelValues.Tables
        tablesKernel =
            case lookups of
                MakeTables _ ->
                    TypedKernelValues.tablesOf assignedDebug.graph

                HaveTables tables ->
                    tables.kernel

        ( assigned0, afwdMetrics ) =
            if ecoConfig.inline.aliasForward || ecoConfig.inline.report then
                let
                    ( gAfwd, stateAfwd, metrics ) =
                        AliasForward.runWithTables tablesForward ecoConfig.inline assignedRaw.mvarState assignedRaw.graph
                in
                ( { assignedRaw | graph = gAfwd, mvarState = stateAfwd }, metrics )

            else
                ( assignedRaw, AliasForward.emptyMetrics )

        ( assignedEta, etaMetrics, etaFacts ) =
            if ecoConfig.inline.etaExpand || ecoConfig.inline.report then
                let
                    done =
                        EtaExpand.runWithTables tablesEta ecoConfig.names.stable ecoConfig.inline assigned0.mvarState assigned0.graph
                in
                ( { assigned0 | graph = done.graph, mvarState = done.state }, done.metrics, done.facts )

            else
                ( assigned0, EtaExpand.emptyMetrics, \_ -> [] )

        ( assignedDebug, debugMetrics ) =
            let
                ( gDebug, stateDebug, metrics ) =
                    TypedDebugValues.runWithTables tablesDebug assignedEta.mvarState assignedEta.graph
            in
            ( { assignedEta | graph = gDebug, mvarState = stateDebug }, metrics )

        ( assignedKernel, kernelMetrics ) =
            let
                ( gKernel, stateKernel, metrics ) =
                    TypedKernelValues.runWithTables tablesKernel ecoConfig.names.stable ecoConfig.inline.etaKernels assignedDebug.mvarState assignedDebug.graph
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
    ( { assigned = assigned1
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
    , { forward = tablesForward, eta = tablesEta, debug = tablesDebug, kernel = tablesKernel }
    )


{-| A program after the passes of which some modules were left without their bodies: what there is of
it, and the definitions that have no body, as their stubs have them. `prepared` is the same program
before the passes, and `stubs` the definitions that had no body then.
-}
type alias PreMonoWithout =
    { prepared : EntryPrep.Assigned
    , stubs : AssignMVarIds.Outside TypeIds.MVarId
    , passed : PreMono
    , outside : AssignMVarIds.Outside TypeIds.MVarId
    }


{-| Does what `prepareRoot` and `preMono` do for a program of which the bodies of the modules for
which `isLeftOut` holds are not loaded: `outside` has what their stubs have. `after` has the
number of parameters that the η-expansion predicts; a definition for which it is asked and has none is the
error.

A stub has a definition that is another name of something whole. When η-expansion makes a
lambda of one, the lambda gets its number after those of the bodies of its module, which are not
there. So it is without a body from then on, as all others of its module are.

-}
preMonoWithout :
    Config.EcoConfig
    -> ModuleName.Canonical
    -> (TOpt.Global -> Bool)
    -> (TOpt.Global -> Maybe Int)
    -> AssignMVarIds.Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> Result TOpt.Global PreMonoWithout
preMonoWithout ecoConfig rootHome isLeftOut after outside loaded =
    let
        prepared : { assigned : EntryPrep.Assigned, outside : AssignMVarIds.Outside TypeIds.MVarId }
        prepared =
            EntryPrep.assignInBeside (assignFlagsFor ecoConfig) rootHome "main" outside loaded
    in
    EtaExpand.besideOf after prepared.outside
        |> Result.map
            (\beside ->
                let
                    passed : PreMono
                    passed =
                        preMonoBeside beside ecoConfig prepared.assigned

                    ( expanded, graph ) =
                        AssignMVarIds.leavingOut isLeftOut passed.assigned.graph

                    assigned : EntryPrep.Assigned
                    assigned =
                        passed.assigned
                in
                { prepared = prepared.assigned
                , stubs = prepared.outside
                , passed = { passed | assigned = { assigned | graph = graph } }
                , outside = DMap.foldl (\g shape acc -> DMap.insert TOpt.toComparableGlobal g shape acc) prepared.outside expanded
                }
            )


{-| What `preMonoMore` needs of a program to run the passes on a few of its modules: the numbering of the modules, and what the passes
look up of the whole program.
-}
type alias Known =
    { numbering : AssignMVarIds.Numbering
    , tables : Tables
    }


{-| Returns what the passes look up of a program, from a run on some of its modules. `after` is as for `preMonoWithout`.

The tables are about every definition with a body as its stub has it, those that are loaded too, and about the nodes that a stub has whole. So
they have all that they would have from the whole program.

-}
knownOf : Config.EcoConfig -> (TOpt.Global -> Maybe Int) -> PreMonoWithout -> Result TOpt.Global Known
knownOf ecoConfig after program =
    let
        prepared : EntryPrep.Assigned
        prepared =
            program.prepared

        ( loaded, rest ) =
            AssignMVarIds.leavingOut (\_ -> True) prepared.graph
    in
    EtaExpand.besideOf after (DMap.foldl (\g shape acc -> DMap.insert TOpt.toComparableGlobal g shape acc) program.stubs loaded)
        |> Result.map
            (\beside ->
                { numbering = AssignMVarIds.numbering prepared.mvarState
                , tables = passes (MakeTables beside) ecoConfig { prepared | graph = rest } |> Tuple.second
                }
            )


{-| Does what `preMonoWithout` does for the modules for which `isWanted` holds, and goes over these modules only. `known` is
from the run on the same program with other modules loaded. `outside` is as for `preMonoWithout`, and the graph has all nodes and annotations
of these modules and the scheme roots of the program.

The two graphs, from before and after the passes, have the nodes of these modules as the whole program has them, and no others.

-}
preMonoMore :
    Config.EcoConfig
    -> ModuleName.Canonical
    -> Known
    -> (TOpt.Global -> Bool)
    -> AssignMVarIds.Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> { before : TOpt.GlobalGraph TypeIds.MVarId, passed : PreMono }
preMonoMore ecoConfig rootHome known isWanted outside loaded =
    let
        ( before, state ) =
            EntryPrep.assignMoreIn known.numbering (assignFlagsFor ecoConfig) rootHome "main" isWanted outside loaded
    in
    { before = before
    , passed =
        passes (HaveTables known.tables) ecoConfig { graph = before, flags = EntryPrep.NoFlags, mvarState = state, entryHome = rootHome }
            |> Tuple.first
    }


{-| How the passes come out otherwise for a program when the bodies of some of its modules are
not loaded, as a text for each thing that does (`test.stubCheck`). `whole` is what `preMono`
made of `program`, and `after` has the number of parameters that the η-expansion predicts by
`BodyHash.globalName`, which may be from a file.

The bodies of every second module are left out, and then those of the others. What is there has
to be the same: each node, what the passes read of every global, the definitions that are other
names of a global or of a kernel function, the classes of the type variables and the types of
the definitions without a body. Then each module that was left out is made alone, as a build does that
needs its bodies later (`preMonoMore`), and is compared in the same way.

-}
besideDiffers : Config.EcoConfig -> ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> PreMono -> Dict String Int -> List String
besideDiffers ecoConfig rootHome program whole after =
    if ecoConfig.inline.preMono || ecoConfig.inline.report then
        []

    else
        let
            modules : Dict String Int
            modules =
                (AssignMVarIds.numbering whole.assigned.mvarState).modules

            leftOut : Int -> TOpt.Global -> Bool
            leftOut half (TOpt.Global home _) =
                modBy 2 (Maybe.withDefault 0 (Dict.get (ModuleName.toComparableCanonical home) modules)) == half
        in
        List.concatMap (\half -> besideDiffersFor ecoConfig rootHome (leftOut half) program whole after) [ 0, 1 ]


besideDiffersFor : Config.EcoConfig -> ModuleName.Canonical -> (TOpt.Global -> Bool) -> TOpt.GlobalGraph SharedType.Var -> PreMono -> Dict String Int -> List String
besideDiffersFor ecoConfig rootHome leftOut program whole after =
    let
        ( outside, loaded ) =
            AssignMVarIds.leavingOut leftOut program

    in
    case preMonoWithout ecoConfig rootHome leftOut (\g -> Dict.get (BodyHash.globalName g) after) outside loaded of
        Err g ->
            [ "no number of parameters after the passes for " ++ BodyHash.globalName g ]

        Ok without ->
            let
                part : PreMono
                part =
                    without.passed

                nodesOf : PreMono -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
                nodesOf pre =
                    case pre.assigned.graph of
                        TOpt.GlobalGraph nodes _ _ _ ->
                            nodes

                wholeNodes : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
                wholeNodes =
                    nodesOf whole

                partNodes : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
                partNodes =
                    nodesOf part

                factsOf : PreMono -> TOpt.Global -> List Int
                factsOf pre =
                    Maybe.withDefault (\_ -> []) pre.etaFacts

                -- The first global of which `same` does not hold, with the number of them.
                unlike : String -> List TOpt.Global -> List String
                unlike what globals =
                    case globals of
                        [] ->
                            []

                        g :: _ ->
                            [ what ++ " (" ++ String.fromInt (List.length globals) ++ ", the first is " ++ BodyHash.globalName g ++ ")" ]

                selected : (TOpt.Global -> a -> Bool) -> DMap.Dict String TOpt.Global a -> List TOpt.Global
                selected holds table =
                    DMap.foldr (\g x acc -> if holds g x then g :: acc else acc) [] table

                typesOf : Stub.Shape TypeIds.MVarId -> List ( Name, Can.Type TypeIds.MVarId )
                typesOf shape =
                    case shape of
                        Stub.Body definition ->
                            [ ( "", definition.tipe ) ]

                        Stub.Group cycle ->
                            List.map (\member -> ( member.name, member.tipe )) (cycle.values ++ cycle.functions)

                        Stub.Whole _ ->
                            []

                aliases : PreMono -> Dict String AliasForward.Target
                aliases pre =
                    case AliasForward.aliasMap pre.assigned.graph of
                        ( table, _, _ ) ->
                            Kv.foldUnordered (\g target -> Dict.insert (BodyHash.globalName g) target) Dict.empty table
            in
            List.concat
                [ unlike "a node that is loaded"
                    (selected (\g node -> DMap.get TOpt.toComparableGlobal g wholeNodes /= Just node) partNodes)
                , unlike "a definition that is nowhere"
                    (selected (\g _ -> not (DMap.member TOpt.toComparableGlobal g partNodes || DMap.member TOpt.toComparableGlobal g without.outside)) wholeNodes)
                , unlike "the type of a definition without a body"
                    (selected (\((TOpt.Global home _) as g) shape -> Maybe.map (Stub.shapeOf home >> typesOf) (DMap.get TOpt.toComparableGlobal g wholeNodes) /= Just (typesOf shape)) without.outside)
                , unlike "what the passes read of a global"
                    (selected (\g _ -> factsOf part g /= factsOf whole g) wholeNodes)
                , if aliases part == aliases whole then
                    []

                  else
                    [ "the definitions that are other names of a global" ]
                , if LssInfer.kernelAliasArities (DMap.toList partNodes) == LssInfer.kernelAliasArities (DMap.toList wholeNodes) then
                    []

                  else
                    [ "the definitions that are other names of a kernel function" ]
                , if Dict.foldl (\v class ok -> ok && Dict.get v whole.assigned.mvarState.superVars == Just class) True part.assigned.mvarState.superVars then
                    []

                  else
                    [ "the class of a type variable" ]
                , if part.assigned.flags == whole.assigned.flags then
                    []

                  else
                    [ "the flags of the entry" ]
                , lateDiffers ecoConfig rootHome (\g -> Dict.get (BodyHash.globalName g) after) outside leftOut program without whole
                ]


{-| What is not as in the whole program when the modules that `without` lacks are made later, one by one (`preMonoMore`): a node, one that is
missing or too many, or the class of a type variable.
-}
lateDiffers :
    Config.EcoConfig
    -> ModuleName.Canonical
    -> (TOpt.Global -> Maybe Int)
    -> AssignMVarIds.Outside SharedType.Var
    -> (TOpt.Global -> Bool)
    -> TOpt.GlobalGraph SharedType.Var
    -> PreMonoWithout
    -> PreMono
    -> List String
lateDiffers ecoConfig rootHome after outside leftOut (TOpt.GlobalGraph nodes fields annotations roots) without whole =
    case knownOf ecoConfig after without of
        Err g ->
            [ "no number of parameters after the passes for " ++ BodyHash.globalName g ++ ", for a module that is made later" ]

        Ok known ->
            let
                keyOf : TOpt.Global -> String
                keyOf (TOpt.Global home _) =
                    ModuleName.toComparableCanonical home

                byModule : DMap.Dict String TOpt.Global a -> Dict String (DMap.Dict String TOpt.Global a)
                byModule table =
                    DMap.foldl
                        (\g a acc ->
                            if leftOut g then
                                Dict.update (keyOf g) (Maybe.withDefault DMap.empty >> DMap.insert TOpt.toComparableGlobal g a >> Just) acc

                            else
                                acc
                        )
                        Dict.empty
                        table

                annotationsOf : Dict String (DMap.Dict String TOpt.Global (Can.Annotation SharedType.Var))
                annotationsOf =
                    byModule annotations

                nodesAfter : Dict String (DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId))
                nodesAfter =
                    case whole.assigned.graph of
                        TOpt.GlobalGraph wholeNodes _ _ _ ->
                            byModule wholeNodes

                -- The classes of the whole program, by the number of the module that a type variable is of.
                classesAfter : Dict Int (Dict Int Vars.SuperType)
                classesAfter =
                    Dict.foldl
                        (\id class -> Dict.update (modBy known.numbering.step id) (Maybe.withDefault Dict.empty >> Dict.insert id class >> Just))
                        Dict.empty
                        whole.assigned.mvarState.superVars

                check : String -> DMap.Dict String TOpt.Global (TOpt.Node SharedType.Var) -> List String -> List String
                check key own acc =
                    let
                        late : PreMono
                        late =
                            (preMonoMore ecoConfig
                                rootHome
                                known
                                (\g -> keyOf g == key)
                                outside
                                (TOpt.GlobalGraph own fields (Maybe.withDefault DMap.empty (Dict.get key annotationsOf)) roots)
                            ).passed

                        lateNodes : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
                        lateNodes =
                            case late.assigned.graph of
                                TOpt.GlobalGraph made _ _ _ ->
                                    made

                        classes : Dict Int Vars.SuperType
                        classes =
                            Dict.get key known.numbering.modules
                                |> Maybe.andThen (\number -> Dict.get number classesAfter)
                                |> Maybe.withDefault Dict.empty
                    in
                    (if DMap.toList lateNodes == DMap.toList (Maybe.withDefault DMap.empty (Dict.get key nodesAfter)) then
                        []

                     else
                        [ "the nodes of " ++ key ++ " when it is made later" ]
                    )
                        ++ (if late.assigned.mvarState.superVars == classes then
                                []

                            else
                                [ "the classes of the type variables of " ++ key ++ " when it is made later" ]
                           )
                        ++ acc
            in
            Dict.foldr check [] (byModule nodes)



{-| Under `mono.validate`, checks the bodies of the `Define` and `TrackedDefine`
nodes for missing or repeated lambda and arrow ids, with
`Compiler.PreMono.Fresh.assertMinted`. Returns `Ok ()` when
`mono.validate` is off.

A repeated id is the failure this exists for: a copy that kept its ids leaves
two bodies under one id. Nodes of other kinds are not checked. An arrow id may be
repeated in one module, where it says that the type checker found the arrows to be one.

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

With `state.leave` the graph may lack the nodes that the run left in the state file (`dumps.left`,
`SpecState.Left`), and says so. With `test.shuffle` set nothing is left: the renumbering needs every node.

-}
monomorphizeStaged : SpecState.Input -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> MonoSolver.Staged
monomorphizeStaged state ecoConfig globalTypeEnv assigned =
    monomorphizeEntryStaged state ecoConfig "main" globalTypeEnv assigned
        |> MonoSolver.mapStaged
            (Result.andThen
                (\( g, report, dumps ) ->
                    if ecoConfig.test.shuffle == 0 then
                        Ok ( g, report, dumps )

                    else
                        -- With `test.shuffle` set, renumber the SpecIds and closures.
                        SpecState.withAll dumps.left g
                            |> Result.map (\whole -> ( Shuffle.shuffleGraph ecoConfig.test.shuffle whole, report, { dumps | left = SpecState.noneLeft } ))
                )
            )


{-| Runs `monomorphizeStaged` to its end, and returns the graph with every node, and what the run
gives back about the state file.
-}
monomorphizeWithState : SpecState.Input -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, SpecState.Output )
monomorphizeWithState state ecoConfig globalTypeEnv assigned =
    MonoSolver.runStaged (monomorphizeStaged state ecoConfig globalTypeEnv assigned)
        |> Result.andThen (\( g, _, dumps ) -> Result.map (\whole -> ( whole, dumps.state )) (SpecState.withAll dumps.left g))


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
    { keys = Nothing, names = [], loop = Nothing, state = SpecState.noOutput, left = SpecState.noneLeft }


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


{-| Returns the graph unchanged, or `Err` with a message for the kernel functions and effect
managers of the program that the compiler's tables do not know
(`Compiler.MonoOpt.KernelVisible.unknownNative`). It must run before `representation`, which could
not choose the forms of their types. The check does not depend on `mono.validate`.
-}
checkNatives : Mono.MonoGraph -> Result String Mono.MonoGraph
checkNatives ((Mono.MonoGraph g) as graph) =
    case Array.foldr (\node acc -> Maybe.withDefault [] (Maybe.map KernelVisible.unknownNative node) ++ acc) [] g.nodes of
        [] ->
            Ok graph

        unknown ->
            Err (String.join "\n" (Set.toList (Set.fromList unknown)))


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


{-| Under `mono.validate`, returns the graph unchanged or `Err` with every lambda for which
`Compiler.MonoOpt.LambdaHomeRun.check` finds that a home was not proven right. Returns the graph
unchanged when `mono.validate` is off.
-}
checkLambdaHomes : Config.EcoConfig -> Mono.MonoGraph -> Result String Mono.MonoGraph
checkLambdaHomes ecoConfig g =
    if ecoConfig.mono.validate then
        case LambdaHomeRun.check g of
            [] ->
                Ok g

            violations ->
                Err
                    ("ECO_VALIDATE_MONO: "
                        ++ String.fromInt (List.length violations)
                        ++ " LSS_047 violations\n"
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
(`Compiler.Monomorphize.RepresentationMeets`). The choices do not depend on the meets,
and where they give the two types different forms, no code is right. Then the result
is `Err` in every build (`RepresentationChoice.conflicts`), with the function, the kind of
place and the two types.

Under `mono.validate` or `repr.validate` there are more checks. When erasure or the
nullable choice is on, the result is `Err` for a fault that `RepresentationMeets.validate`
reports after the passes and not before them, for one of `EraseWrappersRun.check`, and for
a type that `KernelVisible.notFixed` finds. When both are off, the
faults found are a report line. Last, `Compiler.Monomorphize.ValidateForms` checks,
without the meets, that every value has one form, where `checksForms` says so.

First, `LambdaFacts.markComplete` notes what it can only tell from the types as they were. With all
these settings off, nothing else is changed. They count as off for a graph that is not the solver
engine's (`formsOfEngine`).

-}
representation : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Result String ( Mono.MonoGraph, List String )
representation =
    representationWith Nothing


{-| Does what `representation` does, with the facts of the nodes and the types of `Mono.HomeType` given or taken from the graph.
-}
representationWith : Maybe SourceRows -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Result String ( Mono.MonoGraph, List String )
representationWith rows config typeEnv graph =
    representationOf Nothing rows config typeEnv graph |> Result.map Tuple.first


{-| Does what `representationWith` does for a build that makes the specializations `isOwn` itself and has rows of an earlier build for the others,
but for one thing. The two types of a meet are compared (`RepresentationChoice.conflicts`) only for the meets that one of the build's own is a side of:
its own meets, its uses of others, and the uses of it by others. A meet between two of the others was compared by the build that made their rows. Its
answer there holds as long as what is chosen for every custom type is what that build chose, which the caller has to see to: `twoFormsBeside` compares
all meets.

This finds faults of the compiler and decides nothing: the forms are chosen from the types and never from the meets, and in a right program no meet has two forms.

`erase` is what was done with the types in the registry. A type that the registry gets later must be changed by it too (`Compiler.Facts.PartialRun`).

-}
representationBeside : (Mono.SpecId -> Bool) -> SourceRows -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Result String { graph : Mono.MonoGraph, erase : Mono.MonoType -> Mono.MonoType }
representationBeside isOwn rows config typeEnv given =
    representationOf (Just isOwn) (Just rows) config typeEnv given
        |> Result.map (\( ( graph, _ ), erase ) -> { graph = graph, erase = erase })


representationOf : Maybe (Mono.SpecId -> Bool) -> Maybe SourceRows -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Result String ( ( Mono.MonoGraph, List String ), Mono.MonoType -> Mono.MonoType )
representationOf own rows givenConfig typeEnv unmarked =
    let
        ecoConfig : Config.EcoConfig
        ecoConfig =
            formsOfEngine givenConfig

        graph =
            case rows of
                Just { homeTypes, incomplete } ->
                    withHomeTypes homeTypes (LambdaFacts.markCompleteWith incomplete unmarked)

                Nothing ->
                    LambdaFacts.markComplete unmarked

        anyPass =
            ecoConfig.repr.eraseWrappers || ecoConfig.repr.nullableMaybe

        checks =
            ecoConfig.mono.validate || ecoConfig.repr.validate

        tagNeeded =
            ecoConfig.repr.taggedUnions || ecoConfig.repr.census /= Nothing
    in
    if not anyPass && not checks && not tagNeeded then
        Ok ( ( graph, [] ), identity )

    else
        let
            (Mono.MonoGraph given) =
                graph

            facts : Array.Array (Maybe RepresentationChoice.Facts)
            facts =
                case rows of
                    Just { nodes } ->
                        nodes

                    Nothing ->
                        Array.map (Maybe.map RepresentationChoice.factsOfNode) given.nodes

            -- The decisions first, from the types alone, then one rewrite of the nodes for the erasure and
            -- the nullable types (`Representation.run`).
            choices : RepresentationChoice.Choices
            choices =
                RepresentationChoice.choose ecoConfig
                    typeEnv
                    given.ctorShapes
                    (EraseWrappersRun.ctorTable
                        (case rows of
                            Just _ ->
                                -- The facts are of the whole program, also when the graph has only a part of the nodes.
                                Reads.tablesOf graph

                            Nothing ->
                                Reads.loadedOf graph
                        )
                        (Array.map (Maybe.andThen .ctor) facts)
                    )

            ( nulled, eraseStats, nullStats ) =
                Representation.run choices.plan choices.nullable graph

            -- Built only under `inline.report`, since the census walks every meet, with those that only
            -- move a value, which `twoForms` leaves out.
            eraseReport =
                if ecoConfig.repr.eraseWrappers && ecoConfig.inline.report then
                    let
                        allMeets =
                            RepresentationMeets.ofFacts True (Array.map (Maybe.map .meets) facts)
                    in
                    [ EraseWrappers.renderStats eraseStats
                        ++ "; kernel-visible type constructors "
                        ++ String.fromInt (KernelVisible.size choices.kernelVisible)
                        ++ "; meets "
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

            -- Whether a type is fixed must follow from the type. This one is so only for the type that holds it.
            fixedByHolder : List String
            fixedByHolder =
                if checks then
                    List.concatMap KernelVisible.notFixed [ choices.kernelVisible, choices.kernelVisibleErased ]
                        |> List.map (\( home, name ) -> "representation: " ++ home ++ "." ++ name ++ " is in a field of a type that kernels read, and is not in Visibility.fixedTypes")
                        |> Set.fromList
                        |> Set.toList

                else
                    []

            -- With a pass on, only the violations it introduced count.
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
                        ( fixedByHolder ++ EraseWrappersRun.check nulled ++ List.filter (\v -> not (Set.member v before)) after, [] )

                    else
                        ( [], [ "repr-validate: " ++ String.fromInt (List.length after) ++ " pre-existing interior meets of differing slot kinds" ++ String.concat (List.map (\v -> "\n  " ++ v) after) ] )

                else
                    ( [], [] )

            -- Not a check to turn on: a program with such a value would run with wrong data. With no form to
            -- choose, every value has the ordinary one.
            twoForms : List String
            twoForms =
                if anyPass || ecoConfig.repr.taggedUnions then
                    twoFormsIn given.ctorShapes given.registry choices own facts

                else
                    []
        in
        case violations ++ twoForms of
            [] ->
                let
                    ( final, tagReport ) =
                        case choices.tagged of
                            Just tagged ->
                                recordTagged ecoConfig choices.kernelVisibleErased tagged nulled

                            Nothing ->
                                ( nulled, [] )
                in
                (if checksForms ecoConfig then
                    ValidateForms.check "after the choice of the forms" final

                 else
                    Ok final
                )
                    |> Result.map (\checked -> ( ( checked, eraseReport ++ nullReport ++ tagReport ++ baselineReport ), EraseWrappers.eraseType choices.plan.erasable ))

            faults ->
                Err
                    (String.fromInt (List.length faults)
                        ++ " representation faults\n"
                        ++ String.join "\n" faults
                    )


{-| What `representationWith` can be given, by SpecId.
-}
type alias SourceRows =
    { nodes : Array.Array (Maybe RepresentationChoice.Facts)
    , homeTypes : Dict Int Mono.HomeType
    , incomplete : Set.Set Int
    }


{-| Returns the messages for the meets whose two types `choices` hold in different forms, at most 20 of them. With `own`, only the meets that one of the
build's own specializations is a side of are looked at (`representationBeside`).
-}
twoFormsIn : Mono.LayoutMap (List Mono.CtorShape) -> Mono.SpecializationRegistry -> RepresentationChoice.Choices -> Maybe (Mono.SpecId -> Bool) -> Array.Array (Maybe RepresentationChoice.Facts) -> List String
twoFormsIn ctorShapes registry choices own facts =
    let
        sides : Array.Array (Maybe RepresentationMeets.NodeFacts)
        sides =
            case own of
                Nothing ->
                    Array.map (Maybe.map .meets) facts

                Just isOwn ->
                    -- Of another one only its uses of the build's own: the type of its node stays, which a use of it is compared with.
                    Array.indexedMap
                        (\specId maybeFacts ->
                            case maybeFacts of
                                Just found ->
                                    if isOwn specId then
                                        Just found.meets

                                    else
                                        Just { nodeType = found.meets.nodeType, uses = List.filter (\( used, _ ) -> isOwn used) found.meets.uses, meets = [] }

                                Nothing ->
                                    Nothing
                        )
                        facts
    in
    RepresentationChoice.conflicts ctorShapes choices (RepresentationMeets.ofFacts False sides)
        |> List.take 20
        |> List.map (describeTwoForms registry)


{-| Returns what `representationWith` says of values in two forms when it compares every meet of the program, for a build beside rows of an earlier
one. The graph is the one given to `representationBeside`. This is for a build that used that and then finds that something else is said of a custom
type than the earlier build said.
-}
twoFormsBeside : SourceRows -> Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> List String
twoFormsBeside rows givenConfig typeEnv unmarked =
    let
        ecoConfig : Config.EcoConfig
        ecoConfig =
            formsOfEngine givenConfig

        ((Mono.MonoGraph given) as graph) =
            withHomeTypes rows.homeTypes (LambdaFacts.markCompleteWith rows.incomplete unmarked)
    in
    if ecoConfig.repr.eraseWrappers || ecoConfig.repr.nullableMaybe || ecoConfig.repr.taggedUnions then
        twoFormsIn given.ctorShapes
            given.registry
            (RepresentationChoice.choose ecoConfig
                typeEnv
                given.ctorShapes
                (EraseWrappersRun.ctorTable (Reads.tablesOf graph) (Array.map (Maybe.andThen .ctor) rows.nodes))
            )
            Nothing
            rows.nodes

    else
        []


withHomeTypes : Dict Int Mono.HomeType -> Mono.MonoGraph -> Mono.MonoGraph
withHomeTypes homeTypes (Mono.MonoGraph g) =
    let
        facts : Mono.LambdaFacts
        facts =
            g.lambdaFacts
    in
    Mono.MonoGraph { g | lambdaFacts = { facts | homeTypes = homeTypes } }


{-| Returns the configuration with the settings that choose cheaper forms off, unless the graph
comes from the solver engine.

The substitution engine loses types: it can leave a type variable where a value of a known type
goes. A use of `never` at the type `Never -> Error`, for example, can get the version made for
`Never -> a`. A form chosen from the type would then differ between the two places. In the ordinary form a value is held alike
under both types. This engine only has to make a correct program, as in stage 5 of the bootstrap.

-}
formsOfEngine : Config.EcoConfig -> Config.EcoConfig
formsOfEngine ecoConfig =
    if ecoConfig.mono.engine == Config.EngineSolver then
        ecoConfig

    else
        let
            repr : Config.ReprConfig
            repr =
                ecoConfig.repr
        in
        { ecoConfig
            | repr =
                { repr
                    | eraseWrappers = False
                    , eraseUnboxed = False
                    , nullableMaybe = False
                    , nullableUser = False
                    , taggedUnions = False
                }
        }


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
(`Compiler.MonoOpt.InlineRun`), with its metrics.

First, `Compiler.MonoOpt.FloatMinMax` gives the `Float` specializations of `max`,
`min` and `clamp` their own bodies, so that inlined copies have them. With
`inline.postMono` off, that is the only change and the metrics are empty.

With `list.chunks` on, the `List` functions that `Compiler.MonoOpt.ListTemplate`
compiles to template ops are added to the inliner's blacklist. Code generation
replaces the bodies of their specializations, and a copy already inlined into a
caller would escape that. The blacklist goes by name, so it covers every
specialization of a function on it.

Before anything is copied, `LetGroup.orderNode` puts the captures of each closure in
the order they will be stored in, so that every copy holds them in that order (invariant
LSS\_047), and `LambdaHomeRun.settle` finds or makes for each closure the specialization whose
copy a call may name.

-}
inline : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics )
inline ecoConfig given =
    inlinePrepared Nothing ecoConfig (prepareInline Nothing given)


{-| What the inliner starts from: the graph with the homes of the lambdas settled, and these homes by member.
-}
type alias InlineInput =
    { graph : Mono.MonoGraph
    , homes : Dict Int Mono.SpecId
    }


{-| Does what `inline` does before the first body is copied.
-}
prepareInline : Maybe GivenRows.Rows -> Mono.MonoGraph -> InlineInput
prepareInline rows given =
    let
        ( settled, homes ) =
            LambdaHomeRun.settle rows (EachNode.map LetGroup.orderNode given)
    in
    { graph = EachNode.mapWithKey FloatMinMax.rewriteNode settled, homes = homes }


{-| Does the rest of `inline`.
-}
inlinePrepared : Maybe GivenRows.Rows -> Config.EcoConfig -> InlineInput -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics )
inlinePrepared rows ecoConfig { graph, homes } =
    inlineBodies rows ecoConfig graph
        |> Tuple.mapFirst (\(Mono.MonoGraph inlined) -> Mono.MonoGraph { inlined | memberHomes = homes })


{-| Returns the settings of the inliner for a build, with the functions that must not be inlined for the sake of `list.chunks`.
-}
inlineConfigOf : Config.EcoConfig -> Config.InlineConfig
inlineConfigOf ecoConfig =
    case ListTemplate.blacklist ecoConfig of
        [] ->
            ecoConfig.inline

        extra ->
            let
                cfg =
                    ecoConfig.inline
            in
            { cfg | blacklist = cfg.blacklist ++ extra }


{-| Does what `inline` says of the bodies.
-}
inlineBodies : Maybe GivenRows.Rows -> Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics )
inlineBodies rows ecoConfig monoGraph1 =
    let
        effectiveInlineConfig =
            inlineConfigOf ecoConfig

        -- The report counts also list the bodies copied (`Metrics.copies`), which the check of value 8
        -- in `test.loopCheck` needs, and that of value 64.
        checked =
            modBy 2 (ecoConfig.test.loopCheck // 64) == 1

        reportedConfig =
            { effectiveInlineConfig | report = effectiveInlineConfig.report || modBy 2 (ecoConfig.test.loopCheck // 8) == 1 || checked || FactsMode.modeFor ecoConfig /= Config.FactsOff }
    in
    if ecoConfig.inline.postMono then
        let
            ( Mono.MonoGraph optimized, metrics ) =
                InlineRun.optimize rows reportedConfig monoGraph1
        in
        if checked then
            ( Mono.MonoGraph
                { optimized
                    | nameCensus = Dict.union (Dict.fromList (InlineRun.aloneCounts reportedConfig monoGraph1 (Mono.MonoGraph optimized) metrics)) optimized.nameCensus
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
knownCtorCase : Maybe GivenRows.Rows -> Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, String )
knownCtorCase rows ecoConfig graph =
    if ecoConfig.repr.knownCtorCase || ecoConfig.inline.report then
        KnownCtorRun.run rows { fold = ecoConfig.repr.knownCtorCase } graph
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
        Prune.pruneAfterInline (AbiCloningRun.calledHomes inlinedGraph) inlinedGraph

    else
        inlinedGraph


{-| Does what `prune` does for a graph that has the nodes of a part of the program beside the rows of the others (`Prune.pruneBeside`). `others` has what each
specialization that is not the build's own refers to in the whole program.
-}
pruneBeside : Maybe GivenRows.Rows -> Array.Array (Maybe (List Mono.SpecId)) -> Mono.MonoGraph -> Mono.MonoGraph
pruneBeside rows others inlinedGraph =
    Prune.pruneBeside (GivenRows.isOwn rows) others (AbiCloningRun.calledHomes inlinedGraph) inlinedGraph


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
    , dedupeStats : CafDedupeRun.Stats
    , cafCensusPre : Maybe String
    , hoistStats : CafHoist.Stats
    }


{-| Returns the graph after `Compiler.MonoOpt.GlobalOptimize` global
optimization, with its statistics, under the configuration's
`mono.lss.stamp.census`, `mono.lss.report`, `names.stable`, `mono.stagingReport` and `borrow`
settings. The value 4 in `test.permutePicks` makes one of its passes,
`Compiler.MonoOpt.AbiCloningRun`, walk the nodes in reverse, as a probe for dependence
on their order.
-}
globalOptCore : Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats )
globalOptCore ecoConfig simplifiedGraph =
    globalOptCoreWithStages Nothing ecoConfig simplifiedGraph
        |> (\( graph, stats, _ ) -> ( graph, stats ))


{-| Does what `globalOptCore` does, and returns two of the graphs in between too.
-}
globalOptCoreWithStages : Maybe GivenRows.Rows -> Config.EcoConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats, MonoGlobalOptimize.Stages )
globalOptCoreWithStages rows ecoConfig simplifiedGraph =
    MonoGlobalOptimize.globalOptimizeWithStages rows
        { reverseWalk = Bitwise.and ecoConfig.test.permutePicks 4 /= 0
        , census = ecoConfig.mono.lss.stamp.census
        , report = ecoConfig.mono.lss.report
        , stableKinds = ecoConfig.names.stable
        }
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
                CseRun.run
                    { minCost = cseCfg.minCost, maxPerDef = cseCfg.maxPerDef, mode = MonoCse.General }
                    goGraph

            else if cseCfg.hashMerge then
                CseRun.run
                    { minCost = cseCfg.minCost, maxPerDef = cseCfg.maxPerDef, mode = MonoCse.HashOnly }
                    goGraph

            else
                ( goGraph, MonoCse.emptyStats )
    in
    ( cseGraph
    , { goStats = goStats
      , cseStats = cseStats
      , cseCensus = cseCensus
      , dedupeStats = CafDedupeRun.emptyStats
      , cafCensusPre = Nothing
      , hoistStats = CafHoist.emptyStats
      }
    )


{-| Returns the graph with equal definitions merged (`Compiler.MonoOpt.CafDedupeRun`)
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
                CafDedupeRun.run cseGraph

            else
                ( cseGraph, CafDedupeRun.emptyStats )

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
hoist =
    hoistWith Nothing


{-| Does what `hoist` does. With rows beside a part of the program (`Compiler.Facts.GivenRows`), which only a build has that moves constant data alone, it
takes from them what it asks of the other specializations (`CafHoistRun.runBeside`).
-}
hoistWith : Maybe GivenRows.Rows -> Config.EcoConfig -> ( Mono.MonoGraph, GlobalOptResult ) -> ( Mono.MonoGraph, GlobalOptResult )
hoistWith rows ecoConfig ( optimizedGraph, carry ) =
    let
        hoistCfg =
            ecoConfig.cafMemo.hoist

        ( hoistedGraph, hoistStats ) =
            if GivenRows.isMixed rows then
                if hoistCfg.constData && not hoistCfg.enabled then
                    CafHoistRun.runBeside { minNodes = hoistCfg.minNodes } rows optimizedGraph

                else
                    ( optimizedGraph, CafHoist.emptyStats )

            else if hoistCfg.enabled || hoistCfg.constData then
                CafHoistRun.run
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
        case EachNode.messages Staging.checkClosureStaging g of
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


{-| Renders a census of the meets with a type variable on either side, as one line that
starts with `repr-meets-var:`. Where such a meet is not skipped, monomorphization lost a
type: the value has one, and one of its places does not know it. There should be none.

The meets are counted by where their second type comes from: `Home.name` for a
kernel alias (`RepresentationMeets.ViaKernelAlias`), otherwise `other:` and the
meet's site up to any `->`. An entry is `<label>=<count>/<skipped>`, where `skipped`
counts the meets that are no fault (`RepresentationMeets.movesOnly`). 20 entries are
shown, those with the most meets that are not skipped first.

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
                |> List.sortBy (\( _, ( n, skipped ) ) -> ( skipped - n, negate n ))
                |> List.take 20
                |> List.map (\( l, ( n, skipped ) ) -> l ++ "=" ++ String.fromInt n ++ "/" ++ String.fromInt skipped)
                |> String.join " "
           )


{-| Returns the message for a meet whose two types are held in different forms: the function
and the kind of place it was found in, and the types.
-}
describeTwoForms : Mono.SpecializationRegistry -> RepresentationMeets.Meet -> String
describeTwoForms registry m =
    let
        function : String
        function =
            case Registry.globalAt m.spec registry of
                Just (Mono.Global (ModuleName.Canonical _ home) name) ->
                    home ++ "." ++ name

                Just (Mono.Accessor field) ->
                    "." ++ field

                Nothing ->
                    "?"
    in
    "representation: one value in two forms in "
        ++ function
        ++ " ("
        ++ m.site
        ++ "): "
        ++ String.join " and " (Mono.monoTypesToElm [ m.a, m.b ])
