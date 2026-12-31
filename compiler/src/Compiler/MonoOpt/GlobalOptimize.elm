module Compiler.MonoOpt.GlobalOptimize exposing (GlobalOptStats, globalOptimizeWithStats, Stages, globalOptimizeWithStages, cafsBySpec)

{-| Code generation needs to know, at a call, how the function being called takes
its arguments. This module works out what the compiler can know of that for the
whole monomorphized program, and writes it into each call's `CallInfo`. Where it
cannot tell, the `CallInfo` says so.

`globalOptimizeWithStats` runs these steps in order:

1.  Every top-level define or port whose type is a function and whose
    expression is not already a closure is wrapped in one, with fresh
    anonymous lambda ids. A define whose expression computes its function
    (anything but a closure or a reference to a global or kernel) is first
    moved into a new define of its own, a CAF (a top-level value without
    parameters), so that it need not be computed at each call. References to the
    define in the program's code are made to the CAF.
2.  `Compiler.MonoOpt.Staging.regroupNode` makes the types of closures in defines
    and tail functions, except closures in capture lists, agree with their
    parameter counts.
3.  `Compiler.MonoOpt.LetGroup.orderNode` puts the captures of
    mutually recursive `let` closures in the order code generation needs, and
    then `Compiler.MonoOpt.AbiCloningRun.abiCloningPass` stamps calls whose target
    it can prove. Its stamps record closure types and capture orders, so it
    comes after the two passes that change those.
4.  The first-stage arities of the lambda-set members are read
    (`Compiler.MonoOpt.MemberArityRun.memberArities`), then the lambda-set tables
    are emptied (`Mono.clearLssTables`), keeping `lssMemberOrigins` only when
    borrow inference is on.
5.  The calls get their `CallInfo`: call model, segmentation, source arity, the
    stages left after the first, and how the call is to be made. Where that is
    left to the runtime, the call can also get the arity its callee's lambda
    set agrees on (`setArity`), as a hint.
6.  Borrow inference runs, when it is enabled.

Steps 1, 2, 3 and 5 rewrite each node alone (`Compiler.MonoOpt.WrapCallables`, `Staging`, `LetGroup` and
`Compiler.MonoOpt.CallStaging`). Here is what they need of the whole program: the tables they read of other
specializations and the numbers of what they add.

@docs GlobalOptStats, globalOptimizeWithStats, Stages, globalOptimizeWithStages, cafsBySpec

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.Borrow as Borrow
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.GenCallCensus as GenCallCensus
import Compiler.MonoOpt.LetGroup as LetGroup
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.MemberArityRun as MemberArityRun
import Compiler.MonoOpt.Staging as Staging
import Compiler.MonoOpt.WrapCallables as WrapCallables
import Dict exposing (Dict)
import System.Crash exposing (crash)



-- MAIN ENTRY POINT


{-| The counters collected by `globalOptimizeWithStats`.

`genCalls` is empty unless the generic-call census was asked for. `borrow` is
`Borrow.emptyStats` when borrow inference is off.

-}
type alias GlobalOptStats =
    { genCalls : Dict String Int
    , abiCloning : AbiCloning.AbiCloningStats
    , borrow : Borrow.BorrowStats
    }


{-| Returns the graph after the six steps the module docstring lists, with the
counters they collected.

The first argument is for `AbiCloningRun.abiCloningPass`. The second, `stagingCensus`, fills in `genCalls`
with `Compiler.MonoOpt.GenCallCensus.census` of the annotated graph. With
`borrowCfg.enabled` on, borrow inference runs, and `lssMemberOrigins` is kept
through step 4.

-}
globalOptimizeWithStats : AbiCloningRun.Switches -> Bool -> Config.BorrowConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, GlobalOptStats )
globalOptimizeWithStats switches stagingCensus borrowCfg graph0a =
    globalOptimizeWithStages Nothing switches stagingCensus borrowCfg graph0a
        |> (\( graph, stats, _ ) -> ( graph, stats ))


{-| Two graphs of the optimization that later builds want rows of (`Compiler.Facts.Gather`): `before` is the one whose calls
are stamped (`AbiCloningRun.abiCloningPass`), and `stamped` the result of that.
-}
type alias Stages =
    { before : Mono.MonoGraph
    , stamped : Mono.MonoGraph
    }


{-| Does what `globalOptimizeWithStats` does, and returns the `Stages` too.
-}
globalOptimizeWithStages : Maybe GivenRows.Rows -> AbiCloningRun.Switches -> Bool -> Config.BorrowConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, GlobalOptStats, Stages )
globalOptimizeWithStages rows switches stagingCensus borrowCfg graph0a =
    let
        graph1 =
            wrapTopLevelCallables rows graph0a

        graph2 =
            EachNode.map Staging.regroupNode graph1

        graph3 =
            EachNode.map LetGroup.orderNode graph2

        ( graph4Full, abiStats ) =
            AbiCloningRun.abiCloningPass rows switches graph3

        -- Read before `clearLssTables` empties `lssMemberOrigins`.
        arities =
            MemberArityRun.memberArities rows graph4Full

        graph4 =
            Mono.clearLssTables
                { keepOrigins = borrowCfg.enabled }
                graph4Full

        graph5 =
            annotateCallStaging rows arities graph4

        ( graph6, borrowStats ) =
            if borrowCfg.enabled then
                Borrow.run borrowCfg graph5

            else
                ( graph5, Borrow.emptyStats )
    in
    ( graph6
    , { genCalls =
            if stagingCensus then
                GenCallCensus.census arities graph5

            else
                Dict.empty
      , abiCloning = abiStats
      , borrow = borrowStats
      }
    , { before = graph3, stamped = graph4Full }
    )



-- WRAP TOP-LEVEL CALLABLES


{-| A define that holds the expression of a split define (`Compiler.MonoOpt.WrapCallables`). `specId` is the define it
came from.
-}
type alias Caf =
    { specId : Mono.SpecId
    , cafId : Mono.SpecId
    , global : Mono.Global
    , expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    }


{-| Returns the CAFs of the split defines of a graph, in the order of these, numbered from the registry's `nextId`. One that the rows have
a number for keeps that (`GivenRows.idOf`).
-}
cafsOf : Maybe GivenRows.Rows -> Mono.MonoGraph -> List Caf
cafsOf rows (Mono.MonoGraph g) =
    Array.foldl
        (\maybeNode ( acc, specId, nextFree ) ->
            case maybeNode of
                Just ((Mono.MonoDefine expr tipe) as node) ->
                    if WrapCallables.isSplit node then
                        case GivenRows.idOf rows (StableNames.derivedSymbol g.registry specId StableNames.insertCafTag) of
                            Just kept ->
                                ( { specId = specId, cafId = kept, global = WrapCallables.cafGlobal (Tuple.first (Registry.keyOf specId g.registry)), expr = expr, tipe = tipe } :: acc
                                , specId + 1
                                , nextFree
                                )

                            Nothing ->
                                ( { specId = specId, cafId = nextFree, global = WrapCallables.cafGlobal (Tuple.first (Registry.keyOf specId g.registry)), expr = expr, tipe = tipe } :: acc
                                , specId + 1
                                , nextFree + 1
                                )

                    else
                        ( acc, specId + 1, nextFree )

                _ ->
                    ( acc, specId + 1, nextFree )
        )
        ( [], 0, g.registry.nextId )
        g.nodes
        |> (\( acc, _, _ ) -> List.reverse acc)


{-| Returns the table of the CAFs that `WrapCallables` reads: for each split define of the graph the SpecId of its CAF.
`loaded` is what is loaded of the graph.
-}
cafTable : Reads.Loaded -> Mono.MonoGraph -> List ( Mono.SpecId, Mono.SpecId ) -> Reads.SpecTable Mono.SpecId
cafTable loaded graph cafs =
    Reads.fromAll loaded "caf" (cafArray graph cafs)


cafArray : Mono.MonoGraph -> List ( Mono.SpecId, Mono.SpecId ) -> Array (Maybe Mono.SpecId)
cafArray (Mono.MonoGraph g) cafs =
    List.foldl (\( specId, cafId ) -> Array.set specId (Just cafId)) (Array.map (\_ -> Nothing) g.nodes) cafs


{-| Returns that table for a graph that `globalOptimizeWithStats` has not changed yet.
-}
cafsBySpec : Reads.Loaded -> Mono.MonoGraph -> Reads.SpecTable Mono.SpecId
cafsBySpec loaded graph =
    cafTable loaded graph (List.map (\c -> ( c.specId, c.cafId )) (cafsOf Nothing graph))


{-| Returns the split defines with the SpecIds of their CAFs, which are numbered from `nextId` in the order of the defines.
-}
cafIdsOf : Mono.SpecId -> Array (Maybe Bool) -> List ( Mono.SpecId, Mono.SpecId )
cafIdsOf nextId splits =
    Array.toIndexedList splits
        |> List.filter (Tuple.second >> (==) (Just True))
        |> List.indexedMap (\i ( specId, _ ) -> ( specId, nextId + i ))


{-| Returns for each define that the rows say is split the SpecId that is kept for its CAF, in a build that has rows beside a part of the program.
The earlier build made a CAF for every define that it split, so the rows have a number for each.
-}
cafIdsKept : Maybe GivenRows.Rows -> Mono.SpecializationRegistry -> Array (Maybe Bool) -> Array (Maybe Mono.SpecId)
cafIdsKept rows registry splits =
    Array.indexedMap
        (\specId split ->
            if split == Just True then
                case GivenRows.idOf rows (StableNames.derivedSymbol registry specId StableNames.insertCafTag) of
                    Just kept ->
                        Just kept

                    Nothing ->
                        crash ("GlobalOptimize.cafIdsKept: the facts name no constant for the split definition " ++ StableNames.symbolOf registry specId)

            else
                Nothing
        )
        splits


{-| Returns the graph with every define and port whose type is a function
wrapped in a closure, and split defines split, as `Compiler.MonoOpt.WrapCallables` describes, and the graph's
`nextLambdaIndex` advanced past the lambda ids the wrappers took.

The new defines are appended to `nodes` and the registry's `reverseMapping`,
numbered from its `nextId`. The forward `mapping`, `countByGlobal` and `callEdges`
are not extended. A new define's stable symbol is made from the original's
(`StableNames.cafSymbols`), and it has none when the original has none. Its code
belongs to the same module as the original's (`registry.unitModules`).

With rows beside a part of the program, a new define that the earlier build had too takes the number that the rows name it by.

-}
wrapTopLevelCallables : Maybe GivenRows.Rows -> Mono.MonoGraph -> Mono.MonoGraph
wrapTopLevelCallables rows ((Mono.MonoGraph record0) as graph) =
    let
        cafs : List Caf
        cafs =
            cafsOf rows graph

        own : List ( Mono.SpecId, Mono.SpecId )
        own =
            List.map (\c -> ( c.specId, c.cafId )) cafs

        cafOf : Reads.SpecTable Mono.SpecId
        cafOf =
            if GivenRows.isMixed rows then
                -- The table also has a row for each constant that this step makes, which is the build's own and is not split itself: the wrapper of a split
                -- definition names its constant, and the table is asked for that too.
                GivenRows.finalTableOf (Reads.loadedOf graph)
                    "caf"
                    (\() ->
                        let
                            made : Array (Maybe Mono.SpecId)
                            made =
                                cafArray graph own

                            past : Int
                            past =
                                List.foldl (\c acc -> max acc (c.cafId + 1)) (Array.length made) cafs
                        in
                        Array.append made (Array.repeat (past - Array.length made) Nothing)
                    )
                    (.splits >> cafIdsKept rows registry0)
                    rows

            else
                cafTable (Reads.loadedOf graph)
                    graph
                    (GivenRows.orElse (\() -> own) (.splits >> cafIdsOf nextId) rows)

        ( wrapped, nextLambda ) =
            EachNode.foldNoted
                (\specId node lambda -> WrapCallables.wrapNode cafOf (WrapCallables.homeOf (Tuple.first (Registry.keyOf specId registry0))) specId node lambda)
                record0.nextLambdaIndex
                graph

        registry0 : Mono.SpecializationRegistry
        registry0 =
            record0.registry

        nextId : Int
        nextId =
            registry0.nextId

        put : Mono.SpecId -> a -> Array a -> Array a
        put specId entry entries =
            if specId < Array.length entries then
                Array.set specId entry entries

            else
                Array.push entry entries

        (Mono.MonoGraph record1) =
            wrapped

        withCafs : Mono.MonoGraph
        withCafs =
            Mono.MonoGraph
                { record1
                    | nodes = List.foldl (\c -> put c.cafId (Just (Mono.MonoDefine c.expr c.tipe))) record1.nodes cafs
                    , loaded = List.foldl (\c -> Loaded.with c.cafId) record1.loaded cafs
                    , registry =
                        { registry0
                            | nextId = nextId + List.length (List.filter (\c -> c.cafId >= nextId) cafs)
                            , reverseMapping =
                                List.foldl (\c acc -> put c.cafId (Just ( c.global, c.tipe )) acc)
                                    registry0.reverseMapping
                                    cafs
                            , symbols =
                                StableNames.cafSymbols registry0
                                    own
                                    registry0.symbols
                            , unitModules =
                                List.foldl
                                    (\c acc ->
                                        case Dict.get c.specId registry0.unitModules of
                                            Just unitHome ->
                                                Dict.insert c.cafId unitHome acc

                                            Nothing ->
                                                acc
                                    )
                                    registry0.unitModules
                                    cafs
                        }
                    , nextLambdaIndex = nextLambda
                }
    in
    if List.isEmpty cafs && not (GivenRows.isMixed rows) then
        withCafs

    else
        EachNode.mapNoted (\_ -> WrapCallables.redirect cafOf) withCafs



-- CALL STAGING


{-| Returns the graph with a new `CallInfo` on each call (`CallStaging.annotateNode`). `arities` holds the arities of the
graph's lambda-set members.
-}
annotateCallStaging : Maybe GivenRows.Rows -> Reads.MemberTable MemberArity.MemberArity -> Mono.MonoGraph -> Mono.MonoGraph
annotateCallStaging rows arities ((Mono.MonoGraph g) as graph) =
    let
        callees : Reads.SpecTable CallStaging.Callee
        callees =
            GivenRows.finalTableOf (Reads.loadedOf graph) "callee" (\() -> Array.map (Maybe.map CallStaging.calleeOf) g.nodes) .callees rows
    in
    EachNode.mapNoted (\_ -> CallStaging.annotateNode callees arities) graph
