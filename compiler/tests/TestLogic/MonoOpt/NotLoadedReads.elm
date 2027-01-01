module TestLogic.MonoOpt.NotLoadedReads exposing
    ( Pass, noGuess
    , expectNoGuessOfInliner, expectNoGuessOfConstructors, expectNoGuessOfErasure, expectNoGuessOfCse, expectNoGuessOfWrapping, expectNoGuessOfCalls, expectNoGuessOfHoisting, expectNoGuessOfMerging, expectNoGuessOfHomes, expectNoGuessOfStamps, expectNoGuessOfClosures, expectNoGuessOfUnitKeys, expectNoGuessOfTemplates
    , inlinerWith, knownConstructors, erasure, cse, wrapping, calls, hoisting, merging, homes, stamps, calledHomes, closures, unitKeys, listTemplates
    )

{-| The checks of `NotLoadedReadsTest`: a late pass that runs on a part of the program gives out no result
made with a guess.

A build that skips work runs the passes after monomorphization on a part of the program. What a pass asks
for and is not loaded must come back with its result, or the result was made with a guess and nobody knows.
A note is easy to lose, for instance in a helper that returns nothing when it has no result.

`noGuess` runs a pass on every node of a graph in three ways, and compares each result that is given out with the
one that the whole tables give:

  - With one table empty and the others whole, for each table in turn. A pass often asks several tables for
    the same callee. With one of them empty, a note about another cannot stand in for the lost one.
  - With one row missing in one table: for each specialization that the node names, for each member of a lambda
    set, and for each global. A pass may ask more only after it has found something, which it does not in an empty table.
  - As a build that skips work would. The specializations are split into four groups. At first each table by
    specialization has loaded only the group, and the tables by member or global nothing. Then they load also what the
    nodes of the group asked for, until none asks for more. What is asked for must not have been loaded before.

The passes are the inliner (`InlineSimplify`), the folding of known constructors (`KnownCtorCase`), the erasure of
wrapper types (`EraseWrappers`), the merging of equal calls (`Cse`), the splitting of function values that are computed
(`WrapCallables`), what is known at a call (`CallStaging`), the hoisting of closed expressions (`CafHoist`), the
references to merged constants (`CafDedupe`), the lambdas that a node holds (`LambdaHome`), the stamps of calls through function
values and the homes that such calls name (`AbiCloning`), what a node says of its closures (`Instances`),
the keys of the generated code (`Slices`), and the templates of the `List` functions (`ListTemplate`).

The result of a pass has also what it hands on to the next node, apart from memos. For the inliner that is the metrics,
with `report` on: two of its questions decide only what is reported. A lost note shows only where the answer changes
the result, so a program without such a place does not test it.

@docs Pass, noGuess
@docs expectNoGuessOfInliner, expectNoGuessOfConstructors, expectNoGuessOfErasure, expectNoGuessOfCse, expectNoGuessOfWrapping, expectNoGuessOfCalls, expectNoGuessOfHoisting, expectNoGuessOfMerging, expectNoGuessOfHomes, expectNoGuessOfStamps, expectNoGuessOfClosures, expectNoGuessOfUnitKeys, expectNoGuessOfTemplates
@docs inlinerWith, knownConstructors, erasure, cse, wrapping, calls, hoisting, merging, homes, stamps, calledHomes, closures, unitKeys, listTemplates

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Backend as Backend
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.CafDedupe as CafDedupe
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.Cse as Cse
import Compiler.MonoOpt.CsePurityRun as CsePurityRun
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.EraseWrappersRun as EraseWrappersRun
import Compiler.MonoOpt.GlobalOptimize as GlobalOptimize
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.KnownCtorRun as KnownCtorRun
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.ListTemplateRun as ListTemplateRun
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.MemberArityRun as MemberArityRun
import Compiler.MonoOpt.Staging as Staging
import Compiler.MonoOpt.WrapCallables as WrapCallables
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Pipeline.Steps as Steps
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Expect
import Set exposing (Set)
import TestLogic.TestPipeline as Pipeline


{-| What a pass makes of a node, or what it asked for and is not loaded.
-}
type alias Run result =
    Mono.SpecId -> Mono.MonoNode -> Result (List Reads.Asked) result


{-| What each table has loaded, by its name. A table by closure is among those by member.
-}
type alias Loaded =
    { specs : String -> BitSet
    , members : String -> Set Int
    , globals : String -> Set ( String, String )
    }


{-| A pass with one table that has loaded only some rows and the others whole, by what that table has loaded. The
tables by member and by global come with all their keys.
-}
type OneTable result
    = BySpec (BitSet -> Run result)
    | ByMember (Set Int) (Set Int -> Run result)
    | ByGlobal (Set ( String, String )) (Set ( String, String ) -> Run result)


{-| A pass on the nodes of a graph: with the whole tables, with one table that has loaded only some
rows and the others whole (by what that table has), and with tables that have all loaded only some rows.
-}
type alias Pass result =
    { graph : Mono.MonoGraph
    , whole : Run result
    , onePartly : List ( String, OneTable result )
    , partly : Loaded -> Run result
    }


{-| `noGuess` for the inliner, with partial calls inlined and not.
-}
expectNoGuessOfInliner : Src.Module -> Expect.Expectation
expectNoGuessOfInliner srcModule =
    withGraph srcModule
        (\graph ->
            List.concatMap (\preserveSets -> noGuess (inlinerWith (\config -> { config | preserveSets = preserveSets }) graph)) [ True, False ]
        )


{-| `noGuess` for the folding of known constructors.
-}
expectNoGuessOfConstructors : Src.Module -> Expect.Expectation
expectNoGuessOfConstructors srcModule =
    withGraph srcModule
        (\graph -> noGuess (knownConstructors (Tuple.first (InlineRun.optimize Nothing Config.default.inline graph))))


{-| `noGuess` for the erasure of wrapper types.
-}
expectNoGuessOfErasure : Src.Module -> Expect.Expectation
expectNoGuessOfErasure srcModule =
    case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) srcModule of
        Err msg ->
            Expect.fail ("Failed to create MonoGraph: " ++ msg)

        Ok { globalTypeEnv, monoGraph } ->
            Expect.equal [] (noGuess (erasure globalTypeEnv monoGraph))


{-| `noGuess` for the merging of equal calls.
-}
expectNoGuessOfCse : Src.Module -> Expect.Expectation
expectNoGuessOfCse srcModule =
    withGraph srcModule (\graph -> noGuess (cse graph))


{-| `noGuess` for the splitting of defines that compute a function.
-}
expectNoGuessOfWrapping : Src.Module -> Expect.Expectation
expectNoGuessOfWrapping srcModule =
    withGraph srcModule (\graph -> noGuess (wrapping graph))


{-| `noGuess` for what is known at a call.
-}
expectNoGuessOfCalls : Src.Module -> Expect.Expectation
expectNoGuessOfCalls srcModule =
    withGraph srcModule (\graph -> noGuess (calls graph))


{-| `noGuess` for the hoisting of closed expressions, of constant data only and of everything.
-}
expectNoGuessOfHoisting : Src.Module -> Expect.Expectation
expectNoGuessOfHoisting srcModule =
    withGraph srcModule (\graph -> List.concatMap (\dataOnly -> noGuess (hoisting dataOnly graph)) [ True, False ])


{-| `noGuess` for the references to constants that were merged into others.
-}
expectNoGuessOfMerging : Src.Module -> Expect.Expectation
expectNoGuessOfMerging srcModule =
    withGraph srcModule (\graph -> noGuess (merging graph))


{-| `noGuess` for the lambdas that a node holds.
-}
expectNoGuessOfHomes : Src.Module -> Expect.Expectation
expectNoGuessOfHomes srcModule =
    withGraph srcModule (\graph -> noGuess (homes (LambdaFacts.markComplete graph)))


{-| `noGuess` for the stamps of calls through function values and of callbacks, and for the homes of the lambdas that such
calls name, on the program after inlining.
-}
expectNoGuessOfStamps : Src.Module -> Expect.Expectation
expectNoGuessOfStamps srcModule =
    withInlinedGraph srcModule (\graph -> noGuess (stamps graph) ++ noGuess (calledHomes graph))


{-| `noGuess` for what a node says of the closures it holds, on the program after inlining.
-}
expectNoGuessOfClosures : Src.Module -> Expect.Expectation
expectNoGuessOfClosures srcModule =
    withInlinedGraph srcModule (\graph -> noGuess (closures graph))


withInlinedGraph : Src.Module -> (Mono.MonoGraph -> List String) -> Expect.Expectation
withInlinedGraph srcModule faultsOf =
    withGraph srcModule (Steps.inline Pipeline.productionConfig >> Tuple.first >> faultsOf)


{-| Passes when `faultsOf` finds nothing wrong with the monomorphized program.
-}
withGraph : Src.Module -> (Mono.MonoGraph -> List String) -> Expect.Expectation
withGraph srcModule faultsOf =
    case Pipeline.runToMono srcModule of
        Err msg ->
            Expect.fail ("Failed to create MonoGraph: " ++ msg)

        Ok { monoGraph } ->
            Expect.equal [] (faultsOf monoGraph)


{-| The inliner on the nodes of `graph`, with `change` made to its default configuration and `report` on.
-}
inlinerWith : (Config.InlineConfig -> Config.InlineConfig) -> Mono.MonoGraph -> Pass ( Mono.MonoNode, InlineSimplify.Metrics )
inlinerWith change graph =
    let
        default : Config.InlineConfig
        default =
            Config.default.inline

        config : Config.InlineConfig
        config =
            change { default | report = True }

        tables : InlineRun.Tables
        tables =
            InlineRun.tablesOf (Reads.loadedOf graph) config graph

        whole : InlineSimplify.RewriteCtx
        whole =
            InlineRun.contextOf config graph tables

        runIn : InlineSimplify.RewriteCtx -> Run ( Mono.MonoNode, InlineSimplify.Metrics )
        runIn ctx specId node =
            settle (InlineSimplify.optimizeNode specId node ctx) |> Result.map (Tuple.mapSecond .metrics)
    in
    { graph = graph
    , whole = runIn whole
    , onePartly =
        [ ( "candidates", BySpec (\loaded -> runIn { whole | inlineCandidates = Reads.loadedOnly loaded whole.inlineCandidates }) )
        , ( "arities", BySpec (\loaded -> runIn { whole | specArities = Reads.loadedOnly loaded whole.specArities }) )
        , ( "loops", BySpec (\loaded -> runIn { whole | loopifiables = Reads.loadedOnly loaded whole.loopifiables }) )
        , ( "names", BySpec (\loaded -> runIn { whole | names = Reads.loadedOnly loaded whole.names }) )
        ]
    , partly =
        \loaded ->
            runIn
                (InlineRun.contextOf config
                    graph
                    { summaries = Reads.loadedOnly (loaded.specs "inline summary") tables.summaries
                    , recursive = Reads.setLoadedOnly (loaded.specs "recursive") tables.recursive
                    , names = Reads.loadedOnly (loaded.specs "name") tables.names
                    }
                )
    }


{-| The folding of known constructors on the nodes of `graph`.
-}
knownConstructors : Mono.MonoGraph -> Pass ( Mono.MonoNode, KnownCtorCase.Stats )
knownConstructors graph =
    let
        ctors : Reads.SpecTable KnownCtorCase.KnownCtor
        ctors =
            KnownCtorRun.constructorsOf (Reads.loadedOf graph) graph

        runWith : Reads.SpecTable KnownCtorCase.KnownCtor -> Run ( Mono.MonoNode, KnownCtorCase.Stats )
        runWith table _ node =
            settle (KnownCtorCase.rewriteNode { ctors = table, fold = True } node KnownCtorCase.emptyStats)
    in
    { graph = graph
    , whole = runWith ctors
    , onePartly = [ ( "constructors", BySpec (\loaded -> runWith (Reads.loadedOnly loaded ctors)) ) ]
    , partly = \loaded -> runWith (Reads.loadedOnly (loaded.specs "known constructor") ctors)
    }


{-| The erasure of wrapper types on the nodes of `graph`, which must come from before it, with wrappers of an Int, Float
or Char erased too.
-}
erasure : TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Pass ( Maybe Mono.MonoNode, Int, ( Int, Int ) )
erasure typeEnv ((Mono.MonoGraph g) as graph) =
    let
        plan : EraseWrappers.Plan
        plan =
            EraseWrappersRun.plan { allowUnboxed = True } (KernelVisible.ofShapes typeEnv g.ctorShapes) graph

        runWith : Reads.SpecTable EraseWrappers.CtorSpec -> Run ( Maybe Mono.MonoNode, Int, ( Int, Int ) )
        runWith ctors specId node =
            EraseWrappers.rewriteNode { plan | ctorSpecs = ctors }
                (\_ -> False)
                (\x _ -> ( Nothing, x ))
                (Tuple.second (Registry.keyOf specId g.registry))
                specId
                node
                (EraseWrappers.startState g.nextLambdaIndex ())
                |> settle
                |> Result.map (\( settled, after ) -> ( settled, after.nextLambda, ( after.counts.calls, after.counts.steps ) ))
    in
    { graph = graph
    , whole = runWith plan.ctorSpecs
    , onePartly = [ ( "constructors", BySpec (\loaded -> runWith (Reads.loadedOnly loaded plan.ctorSpecs)) ) ]
    , partly = \loaded -> runWith (Reads.loadedOnly (loaded.specs "erased constructor") plan.ctorSpecs)
    }


{-| The merging of equal calls on the nodes of `graph`, with every pure call worth it.
-}
cse : Mono.MonoGraph -> Pass ( Mono.MonoNode, Cse.Stats )
cse graph =
    let
        mergeable : Reads.SpecSet
        mergeable =
            (CsePurityRun.analyze (Reads.loadedOf graph) graph).mergeableSpecs

        runWith : Reads.SpecSet -> Run ( Mono.MonoNode, Cse.Stats )
        runWith set _ node =
            settle (Cse.rewriteNode set { minCost = 1, maxPerDef = 64, mode = Cse.General } node Cse.emptyStats)
    in
    { graph = graph
    , whole = runWith mergeable
    , onePartly = [ ( "mergeable", BySpec (\loaded -> runWith (Reads.setLoadedOnly loaded mergeable)) ) ]
    , partly = \loaded -> runWith (Reads.setLoadedOnly (loaded.specs "mergeable") mergeable)
    }


{-| The splitting of defines that compute a function: the node itself, and then its references to other ones.
-}
wrapping : Mono.MonoGraph -> Pass ( Mono.MonoNode, Int, Mono.MonoNode )
wrapping ((Mono.MonoGraph g) as graph) =
    let
        cafs : Reads.SpecTable Mono.SpecId
        cafs =
            GlobalOptimize.cafsBySpec (Reads.loadedOf graph) graph

        runWith : Reads.SpecTable Mono.SpecId -> Run ( Mono.MonoNode, Int, Mono.MonoNode )
        runWith table specId node =
            Result.map2 (\( a, nextLambda ) b -> ( a, nextLambda, b ))
                (settle (WrapCallables.wrapNode table (WrapCallables.homeOf (Tuple.first (Registry.keyOf specId g.registry))) specId node g.nextLambdaIndex))
                (settle (WrapCallables.redirect table node))
    in
    { graph = graph
    , whole = runWith cafs
    , onePartly = [ ( "cafs", BySpec (\loaded -> runWith (Reads.loadedOnly loaded cafs)) ) ]
    , partly = \loaded -> runWith (Reads.loadedOnly (loaded.specs "caf") cafs)
    }


{-| What is known at each call in the nodes of `graph`, once the types of its closures agree with their parameters.
-}
calls : Mono.MonoGraph -> Pass Mono.MonoNode
calls given =
    let
        ((Mono.MonoGraph g) as graph) =
            EachNode.map Staging.regroupNode given

        callees : Reads.SpecTable CallStaging.Callee
        callees =
            Reads.fromAll (Reads.loadedOf graph) "callee" (Array.map (Maybe.map CallStaging.calleeOf) g.nodes)

        sources : MemberArity.Sources
        sources =
            MemberArityRun.sourcesOf (Reads.loadedOf graph) graph

        members : Set Int
        members =
            Array.foldl
                (\maybeNode acc ->
                    Maybe.map (MemberArity.factsOfNode >> .closures >> List.foldl (Tuple.first >> Set.insert) acc) maybeNode
                        |> Maybe.withDefault acc
                )
                (Set.fromList (Dict.keys g.lssMemberOrigins))
                g.nodes

        globals : Set ( String, String )
        globals =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( Mono.Global home name, _ ) ->
                            Set.insert ( ModuleName.toComparableCanonical home, name ) acc

                        _ ->
                            acc
                )
                Set.empty
                g.registry.reverseMapping

        runWith : Reads.SpecTable CallStaging.Callee -> MemberArity.Sources -> Run Mono.MonoNode
        runWith table from =
            let
                arities : Reads.MemberTable MemberArity.MemberArity
                arities =
                    MemberArity.arities from
            in
            \_ node -> settle (CallStaging.annotateNode table arities node)
    in
    { graph = graph
    , whole = runWith callees sources
    , onePartly =
        [ ( "callees", BySpec (\loaded -> runWith (Reads.loadedOnly loaded callees) sources) )
        , ( "closures", ByMember members (\loaded -> runWith callees { sources | closures = Reads.membersLoadedOnly "closures" loaded sources.closures }) )
        , ( "origins", ByMember members (\loaded -> runWith callees { sources | origins = Reads.membersLoadedOnly "origins" loaded sources.origins }) )
        , ( "globals", ByGlobal globals (\loaded -> runWith callees { sources | globals = Reads.globalsLoadedOnly "globals" loaded sources.globals }) )
        ]
    , partly =
        \loaded ->
            runWith (Reads.loadedOnly (loaded.specs "callee") callees)
                { closures = Reads.membersLoadedOnly "closures" (loaded.members "closures") sources.closures
                , origins = Reads.membersLoadedOnly "origins" (loaded.members "origins") sources.origins
                , globals = Reads.globalsLoadedOnly "globals" (loaded.globals "globals") sources.globals
                }
    }


{-| The hoisting of closed expressions on the nodes of `graph`, whatever their size: of constant data only, or of everything.
-}
hoisting : Bool -> Mono.MonoGraph -> Pass CafHoist.Hoisted
hoisting dataOnly graph =
    let
        whole : CafHoist.Config
        whole =
            CafHoistRun.configOf { minNodes = 1, dataOnly = dataOnly } graph

        runWith : CafHoist.Mode -> Run CafHoist.Hoisted
        runWith mode _ node =
            settle (CafHoist.hoistNode { whole | mode = mode } node)

        -- The mode with parts of its two tables.
        part : (String -> Maybe BitSet) -> CafHoist.Mode
        part loaded =
            let
                table : String -> Reads.SpecTable a -> Reads.SpecTable a
                table name rows =
                    Maybe.map (\some -> Reads.loadedOnly some rows) (loaded name) |> Maybe.withDefault rows

                set : String -> Reads.SpecSet -> Reads.SpecSet
                set name specs =
                    Maybe.map (\some -> Reads.setLoadedOnly some specs) (loaded name) |> Maybe.withDefault specs
            in
            case whole.mode of
                CafHoist.ConstantData { constructors, bytesFunctions } ->
                    CafHoist.ConstantData { constructors = table "constructor" constructors, bytesFunctions = set "of elm/bytes" bytesFunctions }

                CafHoist.Everything { debugFree, symbols } ->
                    CafHoist.Everything { debugFree = set "free of Debug" debugFree, symbols = table "symbol" symbols }

        only : String -> ( String, OneTable CafHoist.Hoisted )
        only name =
            ( name
            , BySpec
                (\loaded ->
                    runWith
                        (part
                            (\asked ->
                                if asked == name then
                                    Just loaded

                                else
                                    Nothing
                            )
                        )
                )
            )
    in
    { graph = graph
    , whole = runWith whole.mode
    , onePartly =
        List.map only
            (if dataOnly then
                [ "constructor", "of elm/bytes" ]

             else
                [ "free of Debug", "symbol" ]
            )
    , partly = \loaded -> runWith (part (loaded.specs >> Just))
    }


{-| The references of the nodes of `graph`, as if every second specialization had been merged into the first.
-}
merging : Mono.MonoGraph -> Pass ( Mono.MonoNode, Int )
merging ((Mono.MonoGraph g) as graph) =
    let
        merged : Reads.SpecTable Mono.SpecId
        merged =
            Reads.fromAll (Reads.loadedOf graph)
                "merged into"
                (Array.indexedMap
                    (\specId _ ->
                        if modBy 2 specId == 1 then
                            Just 0

                        else
                            Nothing
                    )
                    g.nodes
                )

        runWith : Reads.SpecTable Mono.SpecId -> Run ( Mono.MonoNode, Int )
        runWith table _ node =
            settle (CafDedupe.redirect table node)
    in
    { graph = graph
    , whole = runWith merged
    , onePartly = [ ( "merged", BySpec (\loaded -> runWith (Reads.loadedOnly loaded merged)) ) ]
    , partly = \loaded -> runWith (Reads.loadedOnly (loaded.specs "merged into") merged)
    }


{-| The lambdas in the nodes of `graph`, which nothing may have been inlined into.
-}
homes : Mono.MonoGraph -> Pass (List LambdaHome.Held)
homes ((Mono.MonoGraph g) as graph) =
    let
        keys : LambdaHome.Keys
        keys =
            LambdaHomeRun.keysOf (Reads.loadedOf graph) graph

        members : Set Int
        members =
            Set.union g.lambdaFacts.complete (Set.fromList (Dict.keys g.lambdaFacts.signatures))

        runWith : LambdaHome.Keys -> Run (List LambdaHome.Held)
        runWith tables specId node =
            settle (LambdaHome.heldBy tables specId node)
    in
    { graph = graph
    , whole = runWith keys
    , onePartly =
        [ ( "home types", BySpec (\loaded -> runWith { keys | homeTypes = Reads.loadedOnly loaded keys.homeTypes }) )
        , ( "signatures", ByMember members (\loaded -> runWith { keys | signatures = Reads.membersLoadedOnly "signatures" loaded keys.signatures }) )
        , ( "complete", ByMember members (\loaded -> runWith { keys | complete = Reads.membersLoadedOnly "complete" loaded keys.complete }) )
        ]
    , partly =
        \loaded ->
            runWith
                { homeTypes = Reads.loadedOnly (loaded.specs "home type") keys.homeTypes
                , signatures = Reads.membersLoadedOnly "signatures" (loaded.members "signatures") keys.signatures
                , complete = Reads.membersLoadedOnly "complete" (loaded.members "complete") keys.complete
                }
    }


{-| What the stamping makes of a node: the node, the stamp of its function parameter if it is one of the `List` functions that
are compiled to a template, the forwarders it needs, and what was counted.
-}
type alias Stamped =
    { node : Mono.MonoNode
    , parameter : Maybe Mono.CallbackStamp
    , forwarders : List AbiCloning.Forwarder
    , stats : AbiCloning.AbiCloningStats
    }


{-| The stamping of the nodes of `graph`, with the census and the report.
-}
stamps : Mono.MonoGraph -> Pass Stamped
stamps ((Mono.MonoGraph g) as graph) =
    let
        whole : AbiCloning.Tables
        whole =
            AbiCloningRun.tablesOf (Reads.loadedOf graph) graph

        settings : AbiCloning.Settings
        settings =
            { census = True
            , report = True
            , stableKinds = True
            }

        runWith : AbiCloning.Tables -> Run Stamped
        runWith tables specId node =
            let
                start : AbiCloning.StampCtx
                start =
                    AbiCloning.startState settings
                        tables
                        { nextSpec = Array.length g.nodes, nextLambda = g.nextLambdaIndex, kept = Dict.empty }
                        AbiCloning.emptyStats

                parameterAfter : AbiCloning.StampCtx -> Result (List Reads.Asked) ( Maybe Mono.CallbackStamp, AbiCloning.StampCtx )
                parameterAfter ctx =
                    case globalAt g.registry specId |> Maybe.andThen (Tuple.first >> ListCombinators.ofGlobal) of
                        Just combinator ->
                            settle (AbiCloning.listCallback combinator node ctx)

                        Nothing ->
                            Ok ( Nothing, ctx )
            in
            settle (AbiCloning.stampNode { specId = specId, hostGlobal = "host" } node start)
                |> Result.andThen
                    (\( stamped, afterNode ) ->
                        parameterAfter afterNode
                            |> Result.map (\( parameter, end ) -> { node = stamped, parameter = parameter, forwarders = end.forwarders.made, stats = end.stats })
                    )

        members : Set Int
        members =
            membersOf graph

        globals : Set ( String, String )
        globals =
            Array.toList g.registry.reverseMapping
                |> List.filterMap (Maybe.map (Tuple.first >> Reads.globalKey))
                |> Set.fromList

        ofMembers : (Set Int -> AbiCloning.Tables) -> OneTable Stamped
        ofMembers tables =
            ByMember members (\loaded -> runWith (tables loaded))
    in
    { graph = graph
    , whole = runWith whole
    , onePartly =
        [ ( "members", ofMembers (\loaded -> { whole | members = Reads.membersLoadedOnly "members" loaded whole.members }) )
        , ( "origins", ofMembers (\loaded -> { whole | origins = Reads.membersLoadedOnly "origins" loaded whole.origins }) )
        , ( "kinds", ofMembers (\loaded -> { whole | kinds = Reads.membersLoadedOnly "kinds" loaded whole.kinds }) )
        , ( "texts", ofMembers (\loaded -> { whole | texts = Reads.membersLoadedOnly "texts" loaded whole.texts }) )
        , ( "closures", ofMembers (\loaded -> { whole | closuresOf = Reads.membersLoadedOnly "closures" loaded whole.closuresOf }) )
        , ( "candidates", ByGlobal globals (\loaded -> runWith { whole | candidates = Reads.globalsLoadedOnly "candidates" loaded whole.candidates }) )
        , ( "signatures", BySpec (\loaded -> runWith { whole | signatures = Reads.loadedOnly loaded whole.signatures }) )
        , ( "templates", BySpec (\loaded -> runWith { whole | templates = Reads.loadedOnly loaded whole.templates }) )
        ]
    , partly =
        \loaded ->
            runWith
                { members = Reads.membersLoadedOnly "members" (loaded.members "members") whole.members
                , origins = Reads.membersLoadedOnly "origins" (loaded.members "origins") whole.origins
                , kinds = Reads.membersLoadedOnly "kinds" (loaded.members "kinds") whole.kinds
                , texts = Reads.membersLoadedOnly "texts" (loaded.members "texts") whole.texts
                , closuresOf = Reads.membersLoadedOnly "closures" (loaded.members "closures") whole.closuresOf
                , candidates = Reads.globalsLoadedOnly "candidates" (loaded.globals "candidates") whole.candidates
                , signatures = Reads.loadedOnly (loaded.specs "signature") whole.signatures
                , templates = Reads.loadedOnly (loaded.specs "template") whole.templates
                }
    }


{-| The homes of the lambdas that the calls in the nodes of `graph` name.
-}
calledHomes : Mono.MonoGraph -> Pass (List Mono.SpecId)
calledHomes ((Mono.MonoGraph g) as graph) =
    let
        whole : { homes : Reads.MemberTable Mono.SpecId, templates : Reads.SpecTable ( String, String ) }
        whole =
            AbiCloningRun.homeTablesOf (Reads.loadedOf graph) graph

        runWith : { homes : Reads.MemberTable Mono.SpecId, templates : Reads.SpecTable ( String, String ) } -> Run (List Mono.SpecId)
        runWith tables specId node =
            let
                listFunction : Maybe Mono.MonoType
                listFunction =
                    globalAt g.registry specId
                        |> Maybe.andThen (\( global, tipe ) -> Maybe.map (\_ -> tipe) (ListCombinators.ofGlobal global))
            in
            settle (AbiCloning.calledHomes tables listFunction node)
    in
    { graph = graph
    , whole = runWith whole
    , onePartly =
        [ ( "homes", ByMember (membersOf graph) (\loaded -> runWith { whole | homes = Reads.membersLoadedOnly "homes" loaded whole.homes }) )
        , ( "templates", BySpec (\loaded -> runWith { whole | templates = Reads.loadedOnly loaded whole.templates }) )
        ]
    , partly =
        \loaded ->
            runWith
                { homes = Reads.membersLoadedOnly "homes" (loaded.members "homes") whole.homes
                , templates = Reads.loadedOnly (loaded.specs "template") whole.templates
                }
    }


{-| `noGuess` for the key of the code of each node, on the program that code is generated from.
-}
expectNoGuessOfUnitKeys : Src.Module -> Expect.Expectation
expectNoGuessOfUnitKeys srcModule =
    withFinalGraph srcModule (\graph -> noGuess (unitKeys graph))


{-| `noGuess` for the templates of the `List` functions, on the program that code is generated from.
-}
expectNoGuessOfTemplates : Src.Module -> Expect.Expectation
expectNoGuessOfTemplates srcModule =
    withFinalGraph srcModule (\graph -> noGuess (listTemplates graph))


withFinalGraph : Src.Module -> (Mono.MonoGraph -> List String) -> Expect.Expectation
withFinalGraph srcModule faultsOf =
    case Pipeline.runToGlobalOpt srcModule of
        Err msg ->
            Expect.fail ("Failed to optimize: " ++ msg)

        Ok { optimizedMonoGraph } ->
            Expect.equal [] (faultsOf optimizedMonoGraph)


{-| The key of the code of each node of `graph`, as if it was a unit of its own.

A key is made with a memo that the next one uses. So when something was not loaded, the key is made again from the whole tables
with the memo that is left, and must be right then.

-}
unitKeys : Mono.MonoGraph -> Pass Slices.UnitSlices
unitKeys ((Mono.MonoGraph g) as graph) =
    let
        ctx : Ctx.Context
        ctx =
            Backend.buildContext Pipeline.productionConfig graph

        whole : Ctx.Tables
        whole =
            ctx.tables

        keyOf : Ctx.Tables -> Mono.SpecId -> Mono.MonoNode -> Slices.Memo -> ( Result (List Reads.Asked) Slices.UnitSlices, Slices.Memo )
        keyOf tables specId node memo =
            Slices.unitSlices True "" { ctx | tables = tables } Units.sharedUnit [ ( specId, node ) ] memo
                |> Tuple.mapFirst settle

        runWith : Ctx.Tables -> Run Slices.UnitSlices
        runWith tables specId node =
            case keyOf tables specId node Slices.emptyMemo of
                ( Ok key, _ ) ->
                    Ok key

                ( Err asked, memo ) ->
                    let
                        again : Result (List Reads.Asked) Slices.UnitSlices
                        again =
                            Tuple.first (keyOf whole specId node memo)
                    in
                    if again == Tuple.first (keyOf whole specId node Slices.emptyMemo) then
                        Err asked

                    else
                        again

        lambdas : Set Int
        lambdas =
            Array.foldl
                (\maybeNode acc ->
                    Maybe.map (MemberArity.factsOfNode >> .closures >> List.foldl (Tuple.first >> Set.insert) acc) maybeNode
                        |> Maybe.withDefault acc
                )
                Set.empty
                g.nodes

        namesOnly : Set Int -> Maybe (Reads.LambdaTable String)
        namesOnly loaded =
            Maybe.map (Reads.lambdasLoadedOnly "closure symbol" loaded) whole.lambdaSymbols
    in
    { graph = graph
    , whole = runWith whole
    , onePartly =
        [ ( "globals", BySpec (\loaded -> runWith { whole | globals = Reads.loadedOnly loaded whole.globals }) )
        , ( "symbols", BySpec (\loaded -> runWith { whole | symbols = Reads.loadedOnly loaded whole.symbols }) )
        , ( "signatures", BySpec (\loaded -> runWith { whole | signatures = Reads.loadedOnly loaded whole.signatures }) )
        , ( "constructors", BySpec (\loaded -> runWith { whole | constructors = Reads.loadedOnly loaded whole.constructors }) )
        , ( "constants", BySpec (\loaded -> runWith { whole | constants = Reads.loadedOnly loaded whole.constants }) )
        , ( "struct-return workers", BySpec (\loaded -> runWith { whole | structReturn = Reads.loadedOnly loaded whole.structReturn }) )
        , ( "parameter-split workers", BySpec (\loaded -> runWith { whole | paramSplit = Reads.loadedOnly loaded whole.paramSplit }) )
        , ( "hashed workers", BySpec (\loaded -> runWith { whole | hashed = Reads.loadedOnly loaded whole.hashed }) )
        , ( "list templates", BySpec (\loaded -> runWith { whole | listTemplates = Reads.loadedOnly loaded whole.listTemplates }) )
        , ( "copyable bodies", BySpec (\loaded -> runWith { whole | inlineBodies = Reads.loadedOnly loaded whole.inlineBodies }) )
        , ( "closure symbols", ByMember lambdas (\loaded -> runWith { whole | lambdaSymbols = namesOnly loaded }) )
        ]
    , partly =
        \loaded ->
            runWith
                { globals = Reads.loadedOnly (loaded.specs "global") whole.globals
                , symbols = Reads.loadedOnly (loaded.specs "symbol") whole.symbols
                , signatures = Reads.loadedOnly (loaded.specs "signature") whole.signatures
                , constructors = Reads.loadedOnly (loaded.specs "constructor") whole.constructors
                , constants = Reads.loadedOnly (loaded.specs "constant") whole.constants
                , structReturn = Reads.loadedOnly (loaded.specs "struct-return worker") whole.structReturn
                , paramSplit = Reads.loadedOnly (loaded.specs "parameter-split worker") whole.paramSplit
                , hashed = Reads.loadedOnly (loaded.specs "hashed worker") whole.hashed
                , listTemplates = Reads.loadedOnly (loaded.specs "list template") whole.listTemplates
                , inlineBodies = Reads.loadedOnly (loaded.specs "copyable body") whole.inlineBodies
                , lambdaSymbols = namesOnly (loaded.members "closure symbol")
                }
    }


{-| The template of each node of `graph`. Where a template is not loaded, what it asked for is the result.
-}
listTemplates : Mono.MonoGraph -> Pass (Maybe ListTemplate.Info)
listTemplates ((Mono.MonoGraph g) as graph) =
    let
        whole : ListTemplate.Tables
        whole =
            ListTemplateRun.tablesOf (Reads.loadedOf graph) graph (Array.map (Maybe.andThen (ListTemplate.rowOf Pipeline.productionConfig)) g.nodes)

        runWith : ListTemplate.Tables -> Run (Maybe ListTemplate.Info)
        runWith tables =
            let
                all : Reads.SpecTable ListTemplate.Info
                all =
                    ListTemplate.templates tables
            in
            \specId _ ->
                case Reads.ofSpec specId all of
                    Reads.Known info ->
                        Ok (Just info)

                    Reads.Absent ->
                        Ok Nothing

                    Reads.NotLoaded miss ->
                        Err (Reads.missed miss)
    in
    { graph = graph
    , whole = runWith whole
    , onePartly =
        [ ( "globals", BySpec (\loaded -> runWith { whole | globals = Reads.loadedOnly loaded whole.globals }) )
        , ( "stamps", BySpec (\loaded -> runWith { whole | stamps = Reads.loadedOnly loaded whole.stamps }) )
        , ( "rows", BySpec (\loaded -> runWith { whole | rows = Reads.loadedOnly loaded whole.rows }) )
        ]
    , partly =
        \loaded ->
            runWith
                { globals = Reads.loadedOnly (loaded.specs "global") whole.globals
                , stamps = Reads.loadedOnly (loaded.specs "callback stamp") whole.stamps
                , rows = Reads.loadedOnly (loaded.specs "list template") whole.rows
                }
    }


{-| What can be compared of the facts of a node: for each member the lambda that stands for each group with whether the group can
be used, and the copies and the closures with an adopted identity as they are.
-}
type alias ClosureFacts =
    { homed : List ( Int, List ( Mono.LambdaId, ( Bool, Bool, Bool ), Int ) )
    , copies : List Instances.Copy
    , adopted : List ( Int, Mono.LambdaId )
    }


{-| What the nodes of `graph` say of the closures they hold.
-}
closures : Mono.MonoGraph -> Pass ClosureFacts
closures ((Mono.MonoGraph g) as graph) =
    let
        names : Instances.Names
        names =
            AbiCloningRun.namesOf (Reads.loadedOf graph) graph

        homesOfAll : Reads.MemberTable Mono.SpecId
        homesOfAll =
            Reads.membersFromAll (Reads.loadedOf graph) "homes" g.memberHomes

        comparable : Instances.Facts -> ClosureFacts
        comparable facts =
            { homed =
                List.map
                    (Tuple.mapSecond
                        (Dict.values
                            >> List.concat
                            >> List.map (\group -> ( group.rep.lambdaId, ( group.unanimous, group.charFree, group.fpUnanimous ), group.count ))
                        )
                    )
                    facts.homed
            , copies = facts.copies
            , adopted = facts.adopted
            }

        runWith : { homes : Reads.MemberTable Mono.SpecId, names : Instances.Names } -> Run ClosureFacts
        runWith tables specId node =
            settle (Instances.factsOfNode tables specId node) |> Result.map comparable

        members : Set Int
        members =
            membersOf graph
    in
    { graph = graph
    , whole = runWith { homes = homesOfAll, names = names }
    , onePartly =
        [ ( "homes", ByMember members (\loaded -> runWith { homes = Reads.membersLoadedOnly "homes" loaded homesOfAll, names = names }) )
        , ( "hashes", ByMember members (\loaded -> runWith { homes = homesOfAll, names = { names | members = Reads.membersLoadedOnly "hashes" loaded names.members } }) )
        , ( "symbols", BySpec (\loaded -> runWith { homes = homesOfAll, names = { names | symbols = Reads.loadedOnly loaded names.symbols } }) )
        ]
    , partly =
        \loaded ->
            runWith
                { homes = Reads.membersLoadedOnly "homes" (loaded.members "homes") homesOfAll
                , names =
                    { symbols = Reads.loadedOnly (loaded.specs "symbol") names.symbols
                    , members = Reads.membersLoadedOnly "hashes" (loaded.members "hashes") names.members
                    }
                }
    }


{-| Returns the members that the program has something for, and the source lambdas of its closures.
-}
membersOf : Mono.MonoGraph -> Set Int
membersOf (Mono.MonoGraph g) =
    Array.foldl
        (\maybeNode acc ->
            Maybe.map (MemberArity.factsOfNode >> .closures >> List.foldl (Tuple.first >> Set.insert) acc) maybeNode
                |> Maybe.withDefault acc
        )
        (Set.fromList (Dict.keys g.lssMemberOrigins ++ Dict.keys g.lssMemberHashes ++ Dict.keys g.lssMemberKinds ++ Dict.keys g.memberHomes))
        g.nodes


{-| Returns the registry's entry for a specialization.
-}
globalAt : Mono.SpecializationRegistry -> Mono.SpecId -> Maybe ( Mono.Global, Mono.MonoType )
globalAt registry specId =
    Array.get specId registry.reverseMapping |> Maybe.andThen identity


{-| A node, and what the whole tables make of it.
-}
type alias Subject result =
    { specId : Mono.SpecId, node : Mono.MonoNode, expected : Result (List Reads.Asked) result }


{-| Returns what is wrong with the results of the pass on parts of its tables (see the module docstring).
-}
noGuess : Pass result -> List String
noGuess pass =
    let
        (Mono.MonoGraph g) =
            pass.graph

        subjects : List (Subject result)
        subjects =
            Array.toIndexedList g.nodes
                |> List.filterMap
                    (\( specId, maybeNode ) ->
                        Maybe.map (\node -> { specId = specId, node = node, expected = pass.whole specId node }) maybeNode
                    )

        everything : BitSet
        everything =
            bits (List.range 0 (Array.length g.nodes - 1))

        -- By specialization, the nodes that name it.
        namedBy : Dict Mono.SpecId (List (Subject result))
        namedBy =
            List.foldl
                (\s acc ->
                    Set.foldl
                        (\specId -> Dict.update specId (\others -> Just (s :: Maybe.withDefault [] others)))
                        acc
                        (Set.fromList (Traverse.specEdgesOfNode s.node))
                )
                Dict.empty
                subjects

        guessed : String -> Run result -> List (Subject result) -> List String
        guessed without run =
            List.concatMap
                (\s ->
                    case run s.specId s.node of
                        Ok result ->
                            faultOf without s result

                        Err _ ->
                            []
                )

        ofTable : ( String, OneTable result ) -> List String
        ofTable ( table, one ) =
            case one of
                BySpec run ->
                    guessed ("without the " ++ table) (run BitSet.empty) subjects
                        ++ List.concatMap
                            (\( specId, referrers ) ->
                                guessed ("without " ++ String.fromInt specId ++ " of the " ++ table)
                                    (run (BitSet.remove specId everything))
                                    referrers
                            )
                            (Dict.toList namedBy)

                ByMember all run ->
                    guessed ("without the " ++ table) (run Set.empty) subjects
                        ++ List.concatMap
                            (\member -> guessed ("without " ++ String.fromInt member ++ " of the " ++ table) (run (Set.remove member all)) subjects)
                            (Set.toList all)

                ByGlobal all run ->
                    guessed ("without the " ++ table) (run Set.empty) subjects
                        ++ List.concatMap
                            (\global -> guessed ("without " ++ Tuple.second global ++ " of the " ++ table) (run (Set.remove global all)) subjects)
                            (Set.toList all)

        ofGroup : Int -> List String
        ofGroup group =
            let
                members : List (Subject result)
                members =
                    List.filter (\s -> modBy 4 s.specId == group) subjects
            in
            rounds pass.partly (bits (List.map .specId members)) [] members
    in
    List.concatMap ofTable pass.onePartly ++ List.concatMap ofGroup [ 0, 1, 2, 3 ]


{-| Returns the fault of a result that was given out, if it is not the one of the whole tables.
-}
faultOf : String -> Subject result -> result -> List String
faultOf how subject result =
    if Ok result == subject.expected then
        []

    else
        [ how ++ ", another result and no note: specialization " ++ String.fromInt subject.specId ]


{-| Runs the pass on `subjects` until none asks for more, and returns what is wrong. Each table by specialization has
loaded `own`, and every table what is in `asked` for it.
-}
rounds : (Loaded -> Run result) -> BitSet -> List Reads.Asked -> List (Subject result) -> List String
rounds partly own asked subjects =
    let
        loaded : Loaded
        loaded =
            loadedOf own asked

        run : Run result
        run =
            partly loaded

        step : Subject result -> ( List String, List (Subject result), List Reads.Asked ) -> ( List String, List (Subject result), List Reads.Asked )
        step s ( faults, open, missing ) =
            case run s.specId s.node of
                Ok result ->
                    ( faultOf "on a part" s result ++ faults, open, missing )

                Err names ->
                    ( List.filterMap
                        (\name ->
                            if isLoaded loaded name then
                                Just ("asked for although loaded: " ++ Reads.askedText name)

                            else
                                Nothing
                        )
                        names
                        ++ faults
                    , s :: open
                    , names ++ missing
                    )

        ( wrong, again, more ) =
            List.foldl step ( [], [], [] ) subjects
    in
    if not (List.isEmpty wrong) || List.isEmpty again then
        wrong

    else
        rounds partly own (more ++ asked) again


{-| Returns what each table has loaded: those by specialization `own`, and all of them what is in the list for them.
-}
loadedOf : BitSet -> List Reads.Asked -> Loaded
loadedOf own asked =
    let
        start : { specs : Dict String BitSet, members : Dict String (Set Int), globals : Dict String (Set ( String, String )) }
        start =
            { specs = Dict.empty, members = Dict.empty, globals = Dict.empty }

        tables =
            List.foldl
                (\one acc ->
                    case one of
                        Reads.OfSpec name specId ->
                            { acc | specs = Dict.insert name (BitSet.insertGrowing specId (Maybe.withDefault own (Dict.get name acc.specs))) acc.specs }

                        Reads.OfMember name member ->
                            { acc | members = Dict.insert name (Set.insert member (Maybe.withDefault Set.empty (Dict.get name acc.members))) acc.members }

                        Reads.OfLambda name uid ->
                            { acc | members = Dict.insert name (Set.insert uid (Maybe.withDefault Set.empty (Dict.get name acc.members))) acc.members }

                        Reads.OfGlobal name global ->
                            { acc | globals = Dict.insert name (Set.insert global (Maybe.withDefault Set.empty (Dict.get name acc.globals))) acc.globals }
                )
                start
                asked
    in
    { specs = \name -> Maybe.withDefault own (Dict.get name tables.specs)
    , members = \name -> Maybe.withDefault Set.empty (Dict.get name tables.members)
    , globals = \name -> Maybe.withDefault Set.empty (Dict.get name tables.globals)
    }


{-| Returns whether this is loaded.
-}
isLoaded : Loaded -> Reads.Asked -> Bool
isLoaded loaded asked =
    case asked of
        Reads.OfSpec name specId ->
            BitSet.member specId (loaded.specs name)

        Reads.OfMember name member ->
            Set.member member (loaded.members name)

        Reads.OfLambda name uid ->
            Set.member uid (loaded.members name)

        Reads.OfGlobal name global ->
            Set.member global (loaded.globals name)


{-| Returns the set of these numbers.
-}
bits : List Int -> BitSet
bits =
    List.foldl BitSet.insertGrowing BitSet.empty


{-| Returns the result, or, when something is not loaded, what to load.
-}
settle : Reads.Noted a -> Result (List Reads.Asked) a
settle result =
    case Reads.outcome result of
        Reads.Whole a ->
            Ok a

        Reads.ToLoad missing ->
            Err missing
