module TestLogic.MonoOpt.PartOfProgram exposing (expectNoFalseAnswers)

{-| The check that the makers of the tables (`Compiler.IR.Mono.Reads`) do not take what is not loaded for what the program does
not have.

One node after the other is taken out of a program (`Reads.partOf`), and the makers are run on the rest, with what the graph
itself says is loaded. The node is `Nothing` then, as for a specialization that the program does not have. For the node itself each table
must say "not loaded". For any other it must say what the table of the whole program says, or "not loaded" too, as it does where
a row is made from the whole program.

The tables of the two sorts are:

  - by specialization: what a node shows by itself, such as its signature, and
  - by member or global, or as a set that comes from a walk over the calls, such as which functions are recursive. Of these a
    part of a program gives nothing.

The tables of the workers and the constant thunks are not here. They are decided from the rows of all specializations, which
crashes when one is not loaded (`Reads.wholeRows`).

@docs expectNoFalseAnswers

-}

import Array
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Source as Src
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.MonoOpt.CsePurityRun as CsePurityRun
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.EraseWrappersRun as EraseWrappersRun
import Compiler.MonoOpt.GlobalOptimize as GlobalOptimize
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.KnownCtorRun as KnownCtorRun
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.ListTemplateRun as ListTemplateRun
import Compiler.MonoOpt.MemberArityRun as MemberArityRun
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Set exposing (Set)
import TestLogic.TestPipeline as Pipeline


{-| What a table says of a key, without the row.
-}
type Said
    = Row
    | None
    | Unknown


said : Reads.Read a -> Said
said answer =
    case answer of
        Reads.Known _ ->
            Row

        Reads.Absent ->
            None

        Reads.NotLoaded _ ->
            Unknown


{-| Compiles the module and passes when no table of a part of the program gives a false answer. At most 40 nodes are taken out, in
steps over the whole program.
-}
expectNoFalseAnswers : Src.Module -> Expect.Expectation
expectNoFalseAnswers srcModule =
    case Pipeline.runToGlobalOpt srcModule of
        Err msg ->
            Expect.fail ("Failed to optimize: " ++ msg)

        Ok { optimizedMonoGraph } ->
            let
                (Mono.MonoGraph g) =
                    optimizedMonoGraph

                count : Int
                count =
                    Array.length g.nodes

                ids : List Mono.SpecId
                ids =
                    List.range 0 (count - 1)

                withNode : List Mono.SpecId
                withNode =
                    List.filter (\specId -> Array.get specId g.nodes |> Maybe.andThen identity |> (/=) Nothing) ids

                step : Int
                step =
                    1 + List.length withNode // 40

                whole : Dict String (List ( String, Said ))
                whole =
                    answers (Reads.loadedOf optimizedMonoGraph) optimizedMonoGraph

                faults : Mono.SpecId -> List String
                faults gone =
                    let
                        part : Mono.MonoGraph
                        part =
                            Reads.partOf (List.foldl BitSet.insertGrowing BitSet.empty (List.filter ((/=) gone) ids)) optimizedMonoGraph
                    in
                    Dict.merge (\_ _ acc -> acc)
                        (\table before after acc -> List.concat (List.map2 (fault table gone) before after) ++ acc)
                        (\_ _ acc -> acc)
                        whole
                        (answers (Reads.loadedOf part) part)
                        []

                fault : String -> Mono.SpecId -> ( String, Said ) -> ( String, Said ) -> List String
                fault table gone ( key, before ) ( _, after ) =
                    if after == Unknown || (after == before && key /= String.fromInt gone) then
                        []

                    else
                        [ table ++ " of " ++ key ++ " without " ++ String.fromInt gone ]
            in
            List.filter (\specId -> modBy step specId == 0) withNode
                |> List.concatMap faults
                |> Set.fromList
                |> Set.toList
                |> Expect.equal []


{-| What each table says of each key, by the name of the table.
-}
answers : Reads.Loaded -> Mono.MonoGraph -> Dict String (List ( String, Said ))
answers loaded ((Mono.MonoGraph g) as graph) =
    let
        bySpec : Reads.SpecTable a -> List ( String, Said )
        bySpec table =
            List.map (\specId -> ( String.fromInt specId, said (Reads.ofSpec specId table) )) ids

        inSet : Reads.SpecSet -> List ( String, Said )
        inSet set =
            List.map (\specId -> ( String.fromInt specId, said (Reads.has specId set) )) ids

        byMember : Reads.MemberTable a -> List ( String, Said )
        byMember table =
            List.map (\member -> ( "m" ++ String.fromInt member, said (Reads.ofMember member table) )) (Set.toList members)

        ids : List Mono.SpecId
        ids =
            List.range 0 (Array.length g.nodes - 1)

        members : Set Int
        members =
            Set.fromList (-1 :: Dict.keys g.lssMemberOrigins ++ Dict.keys g.lssMemberHashes ++ Dict.keys g.memberHomes)

        facts : TablesRun.AllFacts
        facts =
            TablesRun.collect loaded Pipeline.productionConfig graph

        inline : InlineRun.Tables
        inline =
            InlineRun.tablesOf loaded Pipeline.productionConfig.inline graph

        oracle : CsePurityRun.Oracle
        oracle =
            CsePurityRun.analyze loaded graph

        keys =
            LambdaHomeRun.keysOf loaded graph

        stamps =
            AbiCloningRun.tablesOf loaded graph

        sources =
            MemberArityRun.sourcesOf loaded graph

        templates : ListTemplate.Tables
        templates =
            ListTemplateRun.tablesOf loaded graph (Array.map (Maybe.andThen (ListTemplate.rowOf Pipeline.productionConfig)) g.nodes)
    in
    Dict.fromList
        [ ( "signature", bySpec (TablesRun.signatures facts) )
        , ( "constructor", bySpec (TablesRun.constructors facts) )
        , ( "constant", bySpec (TablesRun.constants graph BitSet.empty facts) )
        , ( "copyable body", bySpec (TablesRun.inlineBodies graph facts) )
        , ( "inline summary", bySpec inline.summaries )
        , ( "recursive", inSet inline.recursive )
        , ( "free of Debug", inSet oracle.safeSpecs )
        , ( "mergeable", inSet oracle.mergeableSpecs )
        , ( "home type", bySpec keys.homeTypes )
        , ( "signature of a member", byMember keys.signatures )
        , ( "complete", byMember keys.complete )
        , ( "known constructor", bySpec (KnownCtorRun.constructorsOf loaded graph) )
        , ( "erased constructor", bySpec (EraseWrappersRun.ctorTable loaded (Array.map (Maybe.andThen EraseWrappers.ctorSpecOf) g.nodes)) )
        , ( "caf", bySpec (GlobalOptimize.cafsBySpec loaded graph) )
        , ( "hoisted constructor", bySpec (CafHoistRun.constructorSymbols loaded graph) )
        , ( "stamped signature", bySpec stamps.signatures )
        , ( "members", byMember stamps.members )
        , ( "origins", byMember stamps.origins )
        , ( "closures", byMember stamps.closuresOf )
        , ( "homes", byMember (AbiCloningRun.homeTablesOf loaded graph).homes )
        , ( "arity of closures", byMember sources.closures )
        , ( "list template", bySpec templates.rows )
        , ( "callback stamp", bySpec templates.stamps )
        ]
