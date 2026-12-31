module Compiler.GenerateMlir.Backend exposing
    ( streamMlirToWriter, streamMlirBytecode, FactsUse(..), Beside, besideUnits, BesideMade, WholeAsk, WholeMade, bundleOf, writeWhole, poolText
    , buildContext, generateNodeOps, Trailer, generateTrailer
    , constThunkReport, ctorCensusText, hashedCensusReport
    , TypeCensus, PoolLookup(..)
    )

{-| The entry point of MLIR generation: it turns a whole monomorphized program
into MLIR, as text or as bytecode.

Most of the work of generating code for one function is done elsewhere, in
`Compiler.GenerateMlir.Functions` and `Compiler.GenerateMlir.Expr`. What
belongs here is what no single function can decide: tables about the whole
program that the functions' code must agree on, and the order and grouping of
the output.


# The tables

The tables are computed once, before any code is generated, and put into the
code generator context (`Compiler.GenerateMlir.Context`, `Tables`).
`Compiler.GenerateMlir.TablesRun` makes them, from what is known of each function by
itself (`Compiler.GenerateMlir.SpecFacts`). Among them are these:

  - _Result promotion_ gives a function that returns a 2- or 3-tuple a `$sret`
    worker, which returns the tuple's fields as separate results, so that a caller
    that only takes the tuple apart need not allocate it. With `repr.sretCtors` on, a
    custom type with one constructor of two or three fields counts as well.
  - _Parameter promotion_ gives a function a `$psplit` worker, which takes a tuple or
    single-constructor parameter as its separate fields.
  - _Constant constructors_ are the nullary constructors that are emitted as
    constants instead of calls.

Whether one function qualifies for a promotion can depend on whether the functions
it calls, or passes a parameter to, qualify. So parameter promotion, and result promotion when
`sretFresh` is on, are fixpoints over the whole program, which do not depend on the
order the specs are visited in. The table must be self-consistent: code generation
reads the same table, and a call emitted as a multi-result call to a function that
has no worker is a miscompile. A function is not given both workers.


# The output

The streaming writers emit the program one _output unit_ at a time, a group of ops
defined by `Compiler.GenerateMlir.Units`. First come the units of specs, each with
functions of its specs and of lambdas they queued, sorted by symbol. What follows
depends on `Config.bundleOn`, under which bytecode output is a _bundle_, with each unit
a bytecode module of its own:

  - With it on, each unit has the declarations of the kernel functions it uses. The
    type descriptors follow in units of their own, and then the link unit, which
    has the main entry.
  - Otherwise the shared unit follows, with the kernel declarations and the type
    information of the whole program, and then the link unit.

The units share one type registry, and the type information is made from it after
the lambdas of the last unit. With `names.stable` on, neither the order nor the names
in the output are meant to depend on the order the specs were discovered in.

The two streaming entry points generate the same ops. `streamMlirToWriter` writes the
module's text a unit at a time, and `streamMlirBytecode` encodes it a unit at a time,
so that the ops already emitted can be garbage-collected while the rest are
generated. The second can also take units from the fragment cache
(`Compiler.GenerateMlir.Store`) in place of generating them. `buildContext`,
`generateNodeOps` and `generateTrailer` are the pieces for building a module in memory.

@docs streamMlirToWriter, streamMlirBytecode, FactsUse, Beside, besideUnits, BesideMade, WholeAsk, WholeMade, bundleOf, writeWhole, poolText
@docs buildContext, generateNodeOps, Trailer, generateTrailer
@docs constThunkReport, ctorCensusText, hashedCensusReport
@docs TypeCensus, PoolLookup

-}

import Array exposing (Array)
import Bytes
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.Facts.Decisions as Decisions
import Compiler.Facts.Gather as Gather
import Compiler.Facts.Load as Load
import Compiler.GenerateMlir.Bundle as Bundle
import Compiler.GenerateMlir.BytesFusion.Scope as Scope
import Compiler.GenerateMlir.ConstThunksRun as ConstThunksRun
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.Functions as Functions
import Compiler.GenerateMlir.HashedSpineRun as HashedSpineRun
import Compiler.GenerateMlir.Lambdas as Lambdas
import Compiler.GenerateMlir.Layouts as Layouts
import Compiler.GenerateMlir.NamesDump as NamesDump
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.GenerateMlir.Store as Store
import Compiler.GenerateMlir.StoreSweep as StoreSweep
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.GenerateMlir.TypeTable as TypeTable
import Compiler.GenerateMlir.UnitRecord as UnitRecord exposing (PoolPart, PoolRecord, UnitRecord)
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Dict
import Eco.Hash
import Hash
import Kv
import Mlir.Bytecode.StreamEncode as StreamEncode
import Mlir.Loc as Loc
import Mlir.Mlir exposing (MlirOp, MlirType)
import Mlir.Pretty as Pretty
import Set
import System.Crash exposing (crash)
import System.IO as IO
import Task exposing (Task)
import Time
import Utils.Main as Utils



-- ====== GENERATE WHOLE PROGRAM ======


{-| Builds the context that code generation starts from: the configuration, the layouts of the
types and the tables.
-}
buildContext : Config.EcoConfig -> Mono.MonoGraph -> Ctx.Context
buildContext ecoConfig monoGraph =
    let
        (Mono.MonoGraph { registry }) =
            monoGraph

        facts =
            TablesRun.collect (Reads.loadedOf monoGraph) ecoConfig monoGraph

        named =
            TablesRun.ofRegistry (checkedRegistry ecoConfig monoGraph)

        signatures =
            TablesRun.signatures facts

        constructors =
            TablesRun.constructors facts
    in
    assembleContext ecoConfig
        monoGraph
        { named
            | signatures = signatures
            , constructors = constructors
            , constants = TablesRun.constants monoGraph (Tuple.first (TablesRun.thunks monoGraph facts)) facts
            , structReturn = TablesRun.structReturn ecoConfig constructors facts
            , paramSplit = TablesRun.paramSplit facts
            , hashed = (TablesRun.hashed ecoConfig constructors facts).promoted
            , listTemplates = TablesRun.listTemplates monoGraph facts
            , inlineBodies = TablesRun.inlineBodies monoGraph facts
            , lambdaSymbols = lambdaTableOf facts.loaded ecoConfig registry (lambdaNamingOf ecoConfig registry facts.bySpec)
        }
        (ctorCensusTable ecoConfig monoGraph)


{-| Returns the graph's registry. With `names.stable` on, it first checks that the
symbols of the specs with a node are all different, and that none of them falls back
to its legacy SpecId name, and crashes otherwise. The second check is skipped when the
registry has no symbols at all, as in a graph built by hand.
-}
checkedRegistry : Config.EcoConfig -> Mono.MonoGraph -> Mono.SpecializationRegistry
checkedRegistry ecoConfig (Mono.MonoGraph { nodes, registry }) =
    if ecoConfig.names.stable then
        if not (Array.isEmpty registry.symbols) && StableNames.legacySymbolCount nodes registry > 0 then
            crash ("stable names: " ++ String.fromInt (StableNames.legacySymbolCount nodes registry) ++ " specs with a node have no stable symbol (legacySymbols, NAME_001)")

        else
            StableNames.checkUnique nodes registry

    else
        registry


{-| Returns the names of the graph's closures with `names.stable` on, and no names
with it off. Crashes when a closure is found under two different owners, because its
name would then come from the body of another spec, which the key of its unit does not
cover.
-}
lambdaNamingOf : Config.EcoConfig -> Mono.SpecializationRegistry -> Array (Maybe SpecFacts.Facts) -> StableNames.LambdaNaming
lambdaNamingOf ecoConfig registry facts =
    if ecoConfig.names.stable then
        let
            naming =
                StableNames.lambdaSymbolsOf registry (Array.map (Maybe.map .closures) facts)
        in
        if naming.crossOwners > 0 then
            crash ("stable names: " ++ String.fromInt naming.crossOwners ++ " closures are found under two different owners (lambdaCrossOwners, NAME_001; plans/incremental-front-end-04-mlir-fragment-cache.md C1)")

        else
            naming

    else
        { symbols = Dict.empty, dupOwners = 0, crossOwners = 0, owners = Dict.empty }


{-| Returns the table of the names of the closures. There is none with `names.stable` off, nor for a graph built
by hand that has no symbols at all (`checkedRegistry`). `loaded` is what is loaded of the graph.
-}
lambdaTableOf : Reads.Loaded -> Config.EcoConfig -> Mono.SpecializationRegistry -> StableNames.LambdaNaming -> Maybe (Reads.LambdaTable String)
lambdaTableOf loaded ecoConfig registry naming =
    if ecoConfig.names.stable && not (Array.isEmpty registry.symbols) then
        Just (Reads.lambdasFromAll loaded "closure symbol" naming.symbols)

    else
        Nothing


{-| Builds the context from the tables.
-}
assembleContext : Config.EcoConfig -> Mono.MonoGraph -> Ctx.Tables -> CtorCensus.Table -> Ctx.Context
assembleContext ecoConfig (Mono.MonoGraph { main, ctorShapes, repr }) tables census =
    Ctx.initContext tables ctorShapes
        |> Ctx.withEcoConfig ecoConfig
        |> Ctx.withEntryMain main
        |> Ctx.withCtorCensus census
        |> Ctx.withReprInfo repr


{-| What a build does with the facts for the next build: it keeps none, it adds those of code generation to what it has collected, or it makes the
tables of code generation from the rows of facts that were read.
-}
type FactsUse
    = WithoutFacts
    | CollectFacts Gather.Gathered
    | FromFacts Load.Given
    | BesideFacts Beside


{-| What code generation is given when the graph has the nodes of a part of the program, and rows of an earlier build stand for the others
(`Compiler.Facts.GivenRows`).

  - `given` are those rows, and `isOwn` says of which specializations the nodes count. `isRead` says of which others the rows of their part were read: of the
    rest only the rows of the index are there.
  - `gathered` is what the build has collected of its own specializations so far.
  - `present` has an entry for each specialization that the final program has: one of the build's own that has a node, and any other that the rows say it has.
    The units are planned from it. A unit is generated when all its specializations are the build's own.
  - `closures` has the symbols of the closures that the rows name, by the numbers that they were read with.
  - `edges` has what each specialization of the whole program refers to after the inliner, with what it keeps in the program then through the lambdas it calls
    (`AbiCloning.calledHomes`), as the graph of a whole program has it in `callEdges` when code is generated (`Prune.pruneAfterInline`). A function that is in a
    cycle of these is not copied (`InlineRun.copyableBodies`), and the cycle can go through any part.

The tables of code generation are those of the whole program: some of what it decides for a function follows from the rows of all (`Reads.wholeRows`), which
the index has for every specialization (`TablesRun.Others`). So a
specialization that has neither a node nor rows counts as one that the program has not. Who calls this must have made sure of that: nothing that the build's own
nodes name, and nothing that the rows of the others keep in the program, may be without both.

-}
type alias Beside =
    { given : Load.Given
    , isOwn : Mono.SpecId -> Bool
    , isRead : Mono.SpecId -> Bool
    , gathered : Gather.Gathered
    , present : Array (Maybe ())
    , closures : Dict.Dict Int String
    , edges : Array (Maybe (List Mono.SpecId))
    }


{-| What `buildContextTimed` gives the unit loop: the context, the unit plan, the units
of the plan with the nodes of their specs, each closure's owner (`StableNames.LambdaNaming.owners`), and the times of the
steps, newest first.
-}
type alias Prepared =
    { ctx : Ctx.Context
    , plan : Units.Plan
    , units : List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    , owners : Dict.Dict String String
    , timings : List ( String, Int )
    , facts : Maybe Gather.Gathered
    }


{-| Builds the same context as `buildContext`, and the unit plan, in several Task
steps, timing each for `--stats`.
-}
buildContextTimed : Config.EcoConfig -> FactsUse -> Mono.MonoGraph -> Task Never Prepared
buildContextTimed ecoConfig use monoGraph0 =
    let
        monoGraph : Mono.MonoGraph
        monoGraph =
            case ( use, monoGraph0 ) of
                ( FromFacts given, Mono.MonoGraph g ) ->
                    Mono.MonoGraph { g | listCallbacks = given.stamps, callEdges = given.edges }

                ( BesideFacts beside, Mono.MonoGraph g ) ->
                    -- What the final nodes of the build's own say, and for the others what their rows say.
                    Mono.MonoGraph
                        { g
                            | listCallbacks =
                                Dict.union
                                    (Dict.filter (\specId _ -> beside.isOwn specId) g.listCallbacks)
                                    (Dict.filter (\specId _ -> not (beside.isOwn specId)) beside.given.stamps)
                            , callEdges = beside.edges
                        }

                _ ->
                    monoGraph0

        collected : TablesRun.AllFacts
        collected =
            let
                own : TablesRun.AllFacts
                own =
                    TablesRun.collect (Reads.loadedOf monoGraph) ecoConfig monoGraph
            in
            case use of
                FromFacts given ->
                    { own | bySpec = Load.codeFacts given own.bySpec }

                BesideFacts beside ->
                    { loaded = Reads.tablesOf monoGraph
                    , bySpec = Load.factsBeside beside.given beside.isOwn own.bySpec
                    , others =
                        Just
                            { known = \specId -> beside.isOwn specId || beside.isRead specId || (Array.get specId beside.present |> Maybe.andThen identity) == Nothing
                            , chain = beside.given.chain
                            , arities = beside.given.arities
                            }
                    }

                _ ->
                    own

        inlineBodiesOf : TablesRun.AllFacts -> Reads.SpecTable ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
        inlineBodiesOf facts =
            case use of
                FromFacts given ->
                    TablesRun.inlineBodiesFrom (Array.map (Maybe.map .body) given.emit) monoGraph facts

                BesideFacts beside ->
                    TablesRun.inlineBodiesFrom
                        (Array.indexedMap
                            (\specId maybeFacts ->
                                if beside.isOwn specId then
                                    Maybe.map (TablesRun.bodyOf monoGraph specId) maybeFacts

                                else
                                    case Array.get specId beside.given.emit |> Maybe.andThen identity of
                                        Just row ->
                                            Just row.body

                                        Nothing ->
                                            -- One of the final program whose rows were not read: it is there, and whether it has a body to copy is not known.
                                            Array.get specId beside.present |> Maybe.andThen identity |> Maybe.map (\() -> Nothing)
                            )
                            facts.bySpec
                        )
                        monoGraph
                        facts

                _ ->
                    TablesRun.inlineBodies monoGraph facts

        -- The facts of the specializations that rows are made of here.
        ownFacts : TablesRun.AllFacts -> Array (Maybe SpecFacts.Facts)
        ownFacts facts =
            case use of
                BesideFacts beside ->
                    Array.indexedMap
                        (\specId maybeFacts ->
                            if beside.isOwn specId then
                                maybeFacts

                            else
                                Nothing
                        )
                        facts.bySpec

                _ ->
                    facts.bySpec

        closureSymbolsOf : StableNames.LambdaNaming -> StableNames.LambdaNaming
        closureSymbolsOf naming =
            case use of
                BesideFacts beside ->
                    { naming | symbols = Dict.union naming.symbols beside.closures }

                _ ->
                    naming

        presentOf : Array (Maybe Mono.MonoNode) -> Array (Maybe ())
        presentOf all =
            case use of
                BesideFacts beside ->
                    Array.initialize (max (Array.length all) (Array.length beside.present))
                        (\specId ->
                            if beside.isOwn specId then
                                Array.get specId all |> Maybe.andThen identity |> Maybe.map (\_ -> ())

                            else
                                Array.get specId beside.present |> Maybe.andThen identity
                        )

                _ ->
                    Array.map (Maybe.map (\_ -> ())) all

        wantedUnits : List ( Units.UnitId, List Int ) -> List ( Units.UnitId, List Int )
        wantedUnits units =
            case use of
                BesideFacts beside ->
                    List.filter (\( _, specs ) -> List.all beside.isOwn specs) units

                _ ->
                    units

        (Mono.MonoGraph { nodes, registry }) =
            monoGraph

        -- Adds a table to those made so far.
        add : String -> (Ctx.Tables -> Ctx.Tables) -> ( Ctx.Tables, List ( String, Int ) ) -> Task Never ( Ctx.Tables, List ( String, Int ) )
        add label f ( tables, timings ) =
            timeStep timings label (\() -> f tables)
    in
    timeStep [] "tables: symbol checks" (\() -> TablesRun.ofRegistry (checkedRegistry ecoConfig monoGraph))
        |> Task.andThen
            (\( named, t1 ) ->
                timeStep t1 "tables: facts" (\() -> collected)
                    |> Task.andThen
                        (\( facts, t2 ) ->
                            Task.succeed ( named, t2 )
                                |> Task.andThen (add "tables: constructors" (\t -> { t | signatures = TablesRun.signatures facts, constructors = TablesRun.constructors facts }))
                                |> Task.andThen (add "tables: struct-return" (\t -> { t | structReturn = TablesRun.structReturn ecoConfig t.constructors facts }))
                                |> Task.andThen (add "tables: parameter-split" (\t -> { t | paramSplit = TablesRun.paramSplit facts }))
                                |> Task.andThen (add "tables: constant thunks" (\t -> { t | constants = TablesRun.constants monoGraph (Tuple.first (TablesRun.thunks monoGraph facts)) facts }))
                                |> Task.andThen (add "tables: hashed workers" (\t -> { t | hashed = (TablesRun.hashed ecoConfig t.constructors facts).promoted }))
                                |> Task.andThen (add "tables: inline bodies" (\t -> { t | inlineBodies = inlineBodiesOf facts }))
                                |> Task.andThen (add "tables: list templates" (\t -> { t | listTemplates = TablesRun.listTemplates monoGraph facts }))
                                |> Task.andThen
                                    (\( tables, t9 ) ->
                                        timeStep t9 "tables: lambda naming" (\() -> closureSymbolsOf (lambdaNamingOf ecoConfig registry (ownFacts facts)))
                                            |> Task.andThen
                                                (\( naming, t10 ) ->
                                                    timeStep t10
                                                        "unit plan, context"
                                                        (\() ->
                                                            ( assembleContext ecoConfig monoGraph { tables | lambdaSymbols = lambdaTableOf facts.loaded ecoConfig registry naming } (ctorCensusTable ecoConfig monoGraph)
                                                            , UnitsRun.plan registry (presentOf nodes)
                                                            )
                                                        )
                                                        |> Task.map
                                                            (\( ( ctx, unitPlan ), t11 ) ->
                                                                { ctx = ctx
                                                                , plan = unitPlan
                                                                , units = List.map (Tuple.mapSecond (List.filterMap (withNode nodes))) (wantedUnits unitPlan.units)
                                                                , owners = naming.owners
                                                                , timings = t11
                                                                , facts = Nothing
                                                                }
                                                            )
                                                        |> Task.andThen
                                                            (\prepared ->
                                                                case use of
                                                                    CollectFacts gathered ->
                                                                        Gather.timed "rows: code generation" (\() -> Gather.emitted monoGraph { facts = facts.bySpec, symbols = naming.symbols, plan = prepared.plan, tables = Decisions.tablesOf tables } gathered)
                                                                            |> Task.map (\done -> { prepared | facts = Just done })

                                                                    BesideFacts beside ->
                                                                        Gather.timed "rows: code generation" (\() -> Gather.emitted monoGraph { facts = ownFacts facts, symbols = naming.symbols, plan = prepared.plan, tables = Decisions.tablesOf tables } beside.gathered)
                                                                            |> Task.map (\done -> { prepared | facts = Just done })

                                                                    _ ->
                                                                        Task.succeed prepared
                                                            )
                                                )
                                    )
                        )
            )


{-| Returns a SpecId with its node, if it has one.
-}
withNode : Array (Maybe Mono.MonoNode) -> Int -> Maybe ( Int, Mono.MonoNode )
withNode nodes specId =
    Array.get specId nodes |> Maybe.andThen identity |> Maybe.map (Tuple.pair specId)


{-| Runs `f ()` in a Task step of its own and returns its result with
`timings` extended by `label` and the milliseconds it took. The result is
computed as the argument of `Task.succeed`, inside the step, so it is timed.
-}
timeStep : List ( String, Int ) -> String -> (() -> a) -> Task Never ( a, List ( String, Int ) )
timeStep timings label f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed (f ())
                    |> Task.andThen
                        (\a ->
                            Time.now
                                |> Task.map (\t1 -> ( a, ( label, Time.posixToMillis t1 - Time.posixToMillis t0 ) :: timings ))
                        )
            )


{-| Runs the task `f` builds, timing it from before `f` is called, and returns
its result with the milliseconds it took.
-}
timeTask : (() -> Task Never a) -> Task Never ( a, Int )
timeTask f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed ()
                    |> Task.andThen f
                    |> Task.andThen
                        (\a ->
                            Time.now
                                |> Task.map (\t1 -> ( a, Time.posixToMillis t1 - Time.posixToMillis t0 ))
                        )
            )


{-| Builds the constructor census table of the program
(`Compiler.GenerateMlir.CtorCensus`), which is empty unless `repr.census` is set.
-}
ctorCensusTable : Config.EcoConfig -> Mono.MonoGraph -> CtorCensus.Table
ctorCensusTable ecoConfig (Mono.MonoGraph { ctorShapes, repr }) =
    CtorCensus.build (ecoConfig.repr.census /= Nothing) repr.kernelVisible repr.tagCensus ctorShapes


{-| Generates the ops of the node `specId`, and returns them with the context
for the next node, whose fields `fusionScope` and `localEvaluatorParams` are
emptied, so that what one node recorded in them is not seen by the next.
-}
generateNodeOps : Ctx.Context -> Int -> Mono.MonoNode -> ( List MlirOp, Ctx.Context )
generateNodeOps ctx specId node =
    let
        ( nodeOps, newCtx ) =
            Functions.generateNode ctx specId node
    in
    ( nodeOps
    , { newCtx
        | fusionScope = Scope.empty
        , localEvaluatorParams = Dict.empty
        , leftLets = Dict.empty
      }
    )


{-| The ops that follow the nodes when a whole program is generated in one piece
(`generateTrailer`): the lifted lambdas, the main entry, the kernel declarations
collected along the way, and the type information.

`typeOps` is one `eco.type_table`, or with type descriptors on (`Config.typeDescsOn`)
one `eco.type_desc` per type, in key order.

-}
type alias Trailer =
    { lambdaOps : List MlirOp
    , mainOps : List MlirOp
    , kernelDeclOps : List MlirOp
    , typeOps : List MlirOp
    , typeCensus : TypeCensus
    }


{-| What code generation reports besides the program, for `--stats` and the dumps.

  - `typeKeys` is the number of registered types.
  - `typeKeyCollisions` is the number of types whose descriptor key has a first half
    that another type's key had already. The second half tells them apart. Two types
    with the same whole key crash the compile (`Ctx.TypeRegistry`).
  - `repSwaps` is how often the probe of value 2 in `test.permutePicks` changed which
    type stands for a class of types with one layout.
  - `dumpRows` holds the rows of the names dump that only code generation knows
    (`NamesDump.trailerRows`). It is empty unless `names.dump` is set.

The other fields are filled in by the streaming writers only.

  - `timings` is the time of each step in milliseconds, in order.
  - `unitsLine` is the unit census (`Units.renderSizes`), in a bundle followed by
    figures about the fragments.
  - `unitsDump`, with `names.unitsDump` set, has a row `module <home> <buckets>` per
    home module, then the units in emission order with a row
    `<unit> <symbol> <source> <owner>` per op.
  - `slicesDump`, with `names.slicesDump` set and a bundle, has the rows of the slice
    dump. They are `unit <unit> <key> <ops>`, `op <unit> <symbol> <hash>`, the rows of
    `Slices.unitSlices` for the unit's specs, `frag <unit> <hash>` with the hash of the
    fragment's bytes, and with the fragment cache on `cache <unit> <what was found>`.
  - `cacheLine` holds the counts of the fragment cache, and is empty when it is off.
  - `guardLine`, under the value 256 of `test.loopCheck`, says how many units were
    generated with a guard on the layouts they read, and how many types the guards had
    in all. It is empty otherwise.
  - `readsLine`, under the value 512 of `test.loopCheck`, says how many units were
    generated with only what their slices asked for to read, how much that was in all,
    and in how many rounds it was found (`Slices.asksOf`). It is empty otherwise.
  - `cacheUse` is what the build used of the fragment cache (`StoreSweep.sweep`).
  - `replayed` is the number of units taken from the fragment cache, and `built` that
    of the units looked up there and then generated. Both are 0 when it is off.
  - `pool` is what came of looking the type descriptors up as a whole.

-}
type alias TypeCensus =
    { typeKeys : Int
    , typeKeyCollisions : Int
    , repSwaps : Int -- under value 2 of `test.permutePicks`
    , dumpRows : List String
    , timings : List ( String, Int )
    , unitsLine : String
    , unitsDump : List String
    , slicesDump : List String
    , cacheLine : String
    , guardLine : String
    , readsLine : String
    , cacheUse : Maybe StoreSweep.Use
    , replayed : Int
    , built : Int
    , pool : PoolLookup
    , facts : Maybe Gather.Gathered
    }


{-| What came of looking the whole type descriptor pool up under its one key
(`Slices.poolKey`).

`PoolNotAsked`: it was not looked up, because the fragment cache is off or the build needs
the descriptors themselves (`poolAsked`).

`PoolHit`: its record and every fragment that the record names were there.

`PoolMiss`: something was missing or damaged, so the descriptors were made.

-}
type PoolLookup
    = PoolNotAsked
    | PoolHit
    | PoolMiss


{-| Generates what follows the nodes, from the context after the last node:
the lambdas (`Lambdas.processLambdas`), then as `generateTail` does.
-}
generateTrailer : Mono.MainInfo -> List Mono.PortRegistration -> Maybe Mono.SpecId -> Maybe Mono.MonoType -> Ctx.Context -> Trailer
generateTrailer main ports flagsDecoder flagsType ctxAfterNodes =
    let
        ( lambdaOps, finalCtx ) =
            Lambdas.processLambdas ctxAfterNodes

        tail =
            generateTail main ports flagsDecoder flagsType (List.map Units.opSymbol lambdaOps) finalCtx
    in
    { lambdaOps = lambdaOps
    , mainOps = tail.mainOps
    , kernelDeclOps = tail.kernelDeclOps
    , typeOps = typeOpsOf tail.typedCtx
    , typeCensus = tail.typeCensus
    }


{-| Generates what follows the nodes and their lambdas, from the context after
them. `lambdaSymbols` are the symbols of the lambdas' functions, for the names dump.

The payload types of the ports and the type of the host flags are registered first,
since the main entry passes their ids to the runtime. The type information is built
from the context as it stands then (`typeOpsOf`), so it has an entry for each of those
ids. That context is returned as `typedCtx`.

-}
generateTail :
    Mono.MainInfo
    -> List Mono.PortRegistration
    -> Maybe Mono.SpecId
    -> Maybe Mono.MonoType
    -> List String
    -> Ctx.Context
    -> { mainOps : List MlirOp, kernelDeclOps : List MlirOp, typeCensus : TypeCensus, typedCtx : Ctx.Context }
generateTail main ports flagsDecoder flagsType lambdaSymbols finalCtx =
    let
        ( typeIds, ctxTyped ) =
            Functions.registerRuntimeTypes ports flagsType finalCtx

        ( mainOps, ctxAfterMain ) =
            Functions.generateMainEntry ctxTyped typeIds ports flagsDecoder ctxTyped.ecoSystemManagers main
    in
    { mainOps = mainOps
    , typedCtx = ctxTyped
    , kernelDeclOps = kernelDeclOpsOf ctxAfterMain
    , typeCensus =
        { typeKeys = ctxTyped.typeRegistry.nextTypeId
        , typeKeyCollisions = ctxTyped.typeRegistry.typeKeyCollisions
        , repSwaps = ctxTyped.typeRegistry.repSwaps
        , dumpRows =
            if String.isEmpty ctxTyped.ecoConfig.names.dump then
                []

            else
                NamesDump.trailerRows ctxTyped lambdaSymbols
        , timings = []
        , unitsLine = ""
        , unitsDump = []
        , slicesDump = []
        , cacheLine = ""
        , guardLine = ""
        , readsLine = ""
        , cacheUse = Nothing
        , replayed = 0
        , built = 0
        , pool = PoolNotAsked
        , facts = Nothing
        }
    }


{-| Generates the type information from a context with every type registered: a
descriptor for each type, or one type table when descriptors are off.
-}
typeOpsOf : Ctx.Context -> List MlirOp
typeOpsOf ctx =
    if Ctx.typeDescsOn ctx then
        TypeTable.generateTypeDescs ctx

    else
        [ TypeTable.generateTypeTable ctx ]


{-| Generates the kernel declarations recorded in `ctx`, by symbol. Each is generated
from the same context with its op counter at 0, so a declaration is the same op
whichever others are generated with it: two units that declare one kernel must write
equal copies.
-}
kernelDeclOpsOf : Ctx.Context -> List MlirOp
kernelDeclOpsOf ctx =
    let
        base =
            { ctx | nextOpId = 0 }
    in
    Dict.foldr (\_ info acc -> Tuple.second (Functions.generateKernelDecl base info) :: acc) [] ctx.kernelDecls



-- ====== STREAMING ======


{-| Writes the module's MLIR text through `writeChunk`: the header, then the ops of each
unit as one chunk, in the order the module docstring describes, then the footer.
Returns the census.

In a bundle a kernel declaration or a lambda can be in several units. Here it is
written once, where it first occurs, as in the module that the back end merges from a
bundle. The fragment cache is not used.

-}
streamMlirToWriter :
    Config.EcoConfig
    -> Mono.MonoGraph
    -> (String -> Task Never ())
    -> Task Never TypeCensus
streamMlirToWriter ecoConfig monoGraph0 writeChunk =
    writeChunk Pretty.ppModuleHeader
        |> Task.andThen (\_ -> streamUnits ecoConfig WithoutFacts monoGraph0 Nothing (textWriter writeChunk) ())
        |> Task.andThen (\( (), census ) -> writeChunk Pretty.ppModuleFooter |> Task.map (\_ -> census))


{-| Returns the writer of `streamMlirToWriter`. It makes no fragments.
-}
textWriter : (String -> Task Never ()) -> Writer ()
textWriter writeChunk =
    { emit = \u () -> writeOps u.fresh writeChunk
    , reuse = \_ () -> ()
    , last = \_ -> Nothing
    }


{-| Writes the printed text of `ops` as one chunk, or writes nothing when there
are none.
-}
writeOps : List MlirOp -> (String -> Task Never ()) -> Task Never ()
writeOps ops writeChunk =
    case ops of
        [] ->
            Task.succeed ()

        [ single ] ->
            writeChunk (Pretty.ppTopLevelOp single)

        _ ->
            writeChunk (ops |> List.map Pretty.ppTopLevelOp |> String.concat)


{-| Generates the program as MLIR bytecode and writes it to the file `target`,
creating its directory if it is missing, and returns the bytes and the census. The
bytes are those that were generated: the file may be a pipe or a device, or be written by
another build at the same time, so it need not give them back. Each unit is
encoded as soon as it is generated, so the ops already emitted can be
garbage-collected while the rest are generated.

With `Config.bundleOn` each unit is encoded as a module of its own, a _fragment_, and
the file is a bundle of the fragments (`Compiler.GenerateMlir.Bundle`). Otherwise it is
one module.

`cacheRoot` is the directory of the fragment cache (`Compiler.GenerateMlir.Store`),
which `names.unitCache` turns on, and `entry` the name of this entry point's manifest
there (`Compiler.GenerateMlir.StoreSweep`). Only a bundle uses them.

-}
streamMlirBytecode :
    Config.EcoConfig
    -> FactsUse
    -> Mono.MonoGraph
    -> String
    -> String
    -> String
    -> Task Never ( Bytes.Bytes, TypeCensus )
streamMlirBytecode ecoConfig facts monoGraph0 cacheRoot entry target =
    if Config.bundleOn ecoConfig.names then
        openCache ecoConfig cacheRoot entry
            |> Task.andThen (\cache -> streamUnits ecoConfig facts monoGraph0 cache bundleWriter [])
            |> Task.andThen (finishBundle target)

    else
        streamUnits ecoConfig
            facts
            monoGraph0
            Nothing
            { emit = \u tables -> Task.succeed (StreamEncode.collectAndEncodeOps u.ops tables)
            , reuse = \_ tables -> tables
            , last = \_ -> Nothing
            }
            StreamEncode.emptyStreamTables
            |> Task.andThen (finishBytecode target)


{-| The writer that makes a fragment of each unit, newest first.
-}
bundleWriter : Writer (List Bundle.Fragment)
bundleWriter =
    { emit = \u frags -> Task.succeed (Bundle.encodeFragment u.unit u.ops :: frags)
    , reuse = (::)
    , last = List.head
    }


{-| Assembles the bytecode module from the encoder's tables and writes it to
`target`, creating its directory if it is missing, timing both. It crashes on
a write error.
-}
finishBytecode : String -> ( StreamEncode.StreamTables, TypeCensus ) -> Task Never ( Bytes.Bytes, TypeCensus )
finishBytecode target ( tables, census ) =
    timeStep [] "module assembly" (\() -> StreamEncode.assembleModule "eco" tables Loc.unknown)
        |> Task.andThen (writeOutput target census)


{-| Assembles the bundle from the fragments, which are given newest first, and writes
it to `target` as `finishBytecode` does. Adds the `frag` rows to a slice dump.
-}
finishBundle : String -> ( List Bundle.Fragment, TypeCensus ) -> Task Never ( Bytes.Bytes, TypeCensus )
finishBundle target ( revFrags, census ) =
    let
        withFragRows =
            if List.isEmpty census.slicesDump then
                census

            else
                { census
                    | slicesDump =
                        census.slicesDump
                            ++ List.map (\f -> String.join "\t" [ "frag", Units.unitLabel f.unit, f.hash ]) (List.reverse revFrags)
                }
    in
    timeStep [] "bundle assembly" (\() -> Bundle.encode (List.reverse revFrags))
        |> Task.andThen (writeOutput target withFragRows)


{-| Writes `bytes` to `target`, creating its directory if it is missing, and
returns them and the census with the times of the steps before (`assembled`, newest
first) and of the write.
-}
writeOutput : String -> TypeCensus -> ( Bytes.Bytes, List ( String, Int ) ) -> Task Never ( Bytes.Bytes, TypeCensus )
writeOutput target census ( bytes, assembled ) =
    timeTask
        (\() ->
            Utils.dirCreateDirectoryIfMissing True (Utils.fpTakeDirectory target)
                |> Task.andThen (\_ -> IO.writeBytes target bytes |> IO.crashOnError)
        )
        |> Task.map
            (\( _, writeMs ) ->
                ( bytes, { census | timings = census.timings ++ List.reverse (( "write", writeMs ) :: assembled) } )
            )


{-| What the unit loop writes units with: `emit` adds a unit to the writer's
state, `reuse` adds a unit's fragment from the cache (only `bundleWriter` is ever
given one), and `last` is the fragment made of the unit added last, for a writer that
makes fragments.
-}
type alias Writer s =
    { emit : UnitOut -> s -> Task Never s
    , reuse : Bundle.Fragment -> s -> s
    , last : s -> Maybe Bundle.Fragment
    }


{-| One unit's output as it is handed to a writer: its top-level ops (`ops`), and
those of them no earlier unit emitted (`fresh`). The two differ only with
`Config.bundleOn`, where a kernel declaration or a lambda can be in several units.
-}
type alias UnitOut =
    { unit : Units.UnitId
    , ops : List MlirOp
    , fresh : List MlirOp
    }


{-| What the duplicate check (`noteSymbols`) knows about the ops emitted so far: the
symbols emitted, the hash (`Slices.opHash`) of the first copy of each kernel
declaration, which a later copy must have too, and how many copies of declarations and
repeats of lambdas were emitted in all, for `--stats`.

The two fields for type descriptors stay empty, because descriptors are in units of
their own and are not repeated.

-}
type alias Shared =
    { emitted : Set.Set String
    , firstDecls : Dict.Dict String String
    , firstDescs : Dict.Dict String String
    , declCopies : Int
    , descCopies : Int
    , lambdaCopies : Int
    }


{-| The state of the duplicate check before the first unit.
-}
emptyShared : Shared
emptyShared =
    { emitted = Set.empty, firstDecls = Dict.empty, firstDescs = Dict.empty, declCopies = 0, descCopies = 0, lambdaCopies = 0 }


{-| The state of the unit loop of `streamUnits`.

`generated` holds the lambdas generated so far, and `reusedLambdas` the names of those
in the units taken from the cache. `reusedTypes` has the types of those units, newest
first, when they are not registered in `ctx` (`poolAsked`), and `asked` the descriptor keys
of the types that any unit so far asked for, which are collected only then. `missed` is what the slices of the units asked for that was not
loaded, in a build that has rows for a part of the program only: such a unit is not made. With `sliceOnly` the loop makes the slices and the key of each
unit and generates nothing. With `others` it takes the units that are not the build's own from the fragment cache by the key that was stored for them
(`Others`), and `gone` has the labels of those that the cache does not have. `out` is the writer's state. The four `Ms` fields add
up the time of each step over the units, and `unitEmitMs` lists each generated unit's
encoding time. `managers` are the eco/system effect managers the units reached, while in
a bundle `ctx` holds those of one unit. `guarded` counts the units generated with a guard on
layouts, and the types of the guards (`guardOf`). `readGuard` does so for the units generated
with only what their slices asked for to read (`guardReads`).

-}
type alias Loop s =
    { ctx : Ctx.Context
    , remaining : List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    , plan : Units.Plan
    , owners : Dict.Dict String String
    , generated : Dict.Dict String Ctx.PendingLambda
    , out : s
    , census : Units.Census
    , nodesMs : Int
    , lambdasMs : Int
    , sortMs : Int
    , emitMs : Int
    , unitEmitMs : List Int
    , lambdaSymbols : List String
    , dumpRows : List String
    , shared : Shared
    , slices : Maybe SliceState
    , cache : Maybe CacheState
    , managers : Set.Set String
    , reusedLambdas : Set.Set String
    , reusedTypes : List UnitRecord.Types
    , asked : Set.Set ( Int, Int )
    , guarded : { units : Int, types : Int }
    , readGuard : ReadGuard
    , facts : Maybe Gather.Gathered
    , missed : List Reads.Asked
    , sliceOnly : Bool
    , others : Maybe Others
    , gone : List String
    }


{-| What the unit loop is given when the graph has the nodes of a part of the program and all units of the program are wanted (`besideUnits`): `own` has the
key of each unit that the build makes itself, by its label, and `keys` the key that the last build stored for each other unit. A unit that is in neither
cannot be had.
-}
type alias Others =
    { own : Dict.Dict String String
    , keys : Dict.Dict String String
    }


{-| The slice computation's state across units, when `names.slicesDump` is set or the
fragment cache is on (with `Config.bundleOn`): the stamp, the memo of type layouts, the
dump rows so far, newest first, and the time spent on slices and on op hashes.
-}
type alias SliceState =
    { stamp : Slices.Stamp
    , memo : Slices.Memo
    , rows : List String
    , slicesMs : Int
    , opHashMs : Int
    }


{-| Tells whether the slice dump is written: `names.slicesDump` is set, and output
units are fragments of their own.
-}
slicesOn : Config.EcoConfig -> Bool
slicesOn ecoConfig =
    Config.bundleOn ecoConfig.names && not (String.isEmpty ecoConfig.names.slicesDump)


{-| The fragment cache in use: the open store and what came of the units so far.

A unit is a `hit` when its record and fragment were both read, `noFragment` when its
record was and the fragment is missing, `damaged` when either failed its check, and a
miss when it has no record. `pool` is how many of the hits are units of the type
descriptor pool. `unwritten` counts the units that could not be written, and
`unread` those that did not read back as they were written. `named` is what the manifest
of the entry point named when the store was opened. `used` holds the unit keys and
fragment hashes that the build found or wrote. `replayMs` is the time spent
on what follows a unit that is taken from the cache (`reuseUnit`).

`poolLookup` is what came of the pool's one key, `poolMs` the time of making and looking up
that key, and `poolWritten` whether its record was written. The counts above do not count that
record, only the units it leads to. `poolDamaged` has the fragments that were found damaged,
and so removed, on that lookup. `write` is off for a run that only reads the cache: it writes no
unit and no pool, and what it generates is not compared with what is there (`besideUnits`).

-}
type alias CacheState =
    { mode : Config.UnitCache
    , store : Store.Store
    , named : StoreSweep.Named
    , hits : Int
    , pool : Int
    , misses : Int
    , damaged : Int
    , noFragment : Int
    , written : Int
    , unwritten : Int
    , unread : Int
    , used : List ( String, String )
    , lookupMs : Int
    , replayMs : Int
    , writeMs : Int
    , poolLookup : PoolLookup
    , poolMs : Int
    , poolWritten : Bool
    , poolDamaged : Set.Set String
    , write : Bool
    }


{-| What the cache has for one unit: its record, with the hash of the record's
bytes, and its fragment's bytes; `state` is `hit`, `miss`, `damaged` or
`no-fragment`.
-}
type alias Lookup =
    { record : Maybe ( UnitRecord, String )
    , fragment : Maybe Bytes.Bytes
    , state : String
    }


{-| Opens the fragment cache in the directory `root` and reads the manifest `entry`, or
gives `Nothing` when the cache is off (`Slices.unitCacheMode`) or cannot be opened. The time of
reading the manifest counts as time spent on lookups.
-}
openCache : Config.EcoConfig -> String -> String -> Task Never (Maybe CacheState)
openCache ecoConfig root entry =
    case Slices.unitCacheMode ecoConfig of
        Config.CacheOff ->
            Task.succeed Nothing

        mode ->
            let
                begin : Store.Store -> Task Never CacheState
                begin store =
                    timeTask (\() -> StoreSweep.readNamed store entry)
                        |> Task.map
                            (\( named, ms ) ->
                                { mode = mode
                                , store = store
                                , named = named
                                , hits = 0
                                , pool = 0
                                , misses = 0
                                , damaged = 0
                                , noFragment = 0
                                , written = 0
                                , unwritten = 0
                                , unread = 0
                                , used = []
                                , lookupMs = ms
                                , replayMs = 0
                                , writeMs = 0
                                , poolLookup = PoolNotAsked
                                , poolMs = 0
                                , poolWritten = False
                                , poolDamaged = Set.empty
                                , write = True
                                }
                            )
            in
            Store.open root (Slices.stamp ecoConfig)
                |> Task.andThen
                    (\maybeStore ->
                        case maybeStore of
                            Just store ->
                                Task.map Just (begin store)

                            Nothing ->
                                Task.succeed Nothing
                    )


{-| What a build used of the fragment cache, for the sweep.
-}
cacheUseOf : CacheState -> StoreSweep.Use
cacheUseOf cache =
    { store = cache.store
    , entries = List.map Tuple.first cache.used
    , fragments = List.map Tuple.second cache.used
    , wrote = cache.written > 0 || cache.poolWritten
    }


{-| Reads the record and the fragment stored under the unit key `key`. A record of
another unit than `unit` counts as damaged. When both are there, one that is not in
`named` has its time set to now, so that no other build's sweep removes it. One that is
in it needs no new time, because a sweep goes by the manifest
(`Compiler.GenerateMlir.StoreSweep`).
-}
lookupUnit : Store.Store -> StoreSweep.Named -> Units.UnitId -> String -> Task Never Lookup
lookupUnit store named unit key =
    let
        decodeRecord : Bytes.Bytes -> Maybe ( UnitRecord, String )
        decodeRecord payload =
            UnitRecord.decode payload
                |> Maybe.andThen
                    (\r ->
                        if r.unit == Units.unitLabel unit then
                            Just ( r, Slices.hashBytes payload )

                        else
                            Nothing
                    )
    in
    Store.readEntry store Store.UnitEntry key decodeRecord
        |> Task.andThen
            (\found ->
                case found of
                    Store.Missing ->
                        Task.succeed { record = Nothing, fragment = Nothing, state = "miss" }

                    Store.Damaged ->
                        Task.succeed { record = Nothing, fragment = Nothing, state = "damaged" }

                    Store.Found ( record, recordHash ) ->
                        Store.readFragment store record.fragment
                            |> Task.andThen
                                (\foundFragment ->
                                    case foundFragment of
                                        Store.Found bytes ->
                                            touchUnnamed store named Store.UnitEntry key record.fragment
                                                |> Task.map (\_ -> { record = Just ( record, recordHash ), fragment = Just bytes, state = "hit" })

                                        Store.Missing ->
                                            Task.succeed { record = Just ( record, recordHash ), fragment = Nothing, state = "no-fragment" }

                                        Store.Damaged ->
                                            Task.succeed { record = Just ( record, recordHash ), fragment = Nothing, state = "damaged" }
                                )
            )


{-| Sets the time of an entry and of a fragment to now, each unless `named` has it.
-}
touchUnnamed : Store.Store -> StoreSweep.Named -> Store.Kind -> String -> String -> Task Never ()
touchUnnamed store named kind key fragment =
    (if Set.member key named.entries then
        Task.succeed ()

     else
        Store.touchEntry store kind key
    )
        |> Task.andThen
            (\_ ->
                if Set.member fragment named.fragments then
                    Task.succeed ()

                else
                    Store.touchFragment store fragment
            )


{-| Looks the unit up under its key, when the cache is on, and counts and times it.
-}
cacheLookupStep : Maybe CacheState -> Units.UnitId -> Maybe String -> Task Never ( Maybe CacheState, Maybe Lookup )
cacheLookupStep maybeCache unit maybeKey =
    case ( maybeCache, maybeKey ) of
        ( Just cache, Just key ) ->
            timeTask (\() -> lookupUnit cache.store cache.named unit key)
                |> Task.map
                    (\( looked, ms ) ->
                        let
                            -- A damaged fragment is removed when it is read, so the second reader finds none.
                            found : Lookup
                            found =
                                case ( looked.state, looked.record ) of
                                    ( "no-fragment", Just ( record, _ ) ) ->
                                        if Set.member record.fragment cache.poolDamaged then
                                            { looked | state = "damaged" }

                                        else
                                            looked

                                    _ ->
                                        looked

                            count state =
                                if found.state == state then
                                    1

                                else
                                    0
                        in
                        ( Just
                            { cache
                                | hits = cache.hits + count "hit"
                                , misses = cache.misses + count "miss"
                                , damaged = cache.damaged + count "damaged"
                                , noFragment = cache.noFragment + count "no-fragment"
                                , used =
                                    case ( found.record, found.fragment ) of
                                        ( Just ( record, _ ), Just _ ) ->
                                            ( key, record.fragment ) :: cache.used

                                        _ ->
                                            cache.used
                                , lookupMs = cache.lookupMs + ms
                            }
                        , Just found
                        )
                    )

        _ ->
            Task.succeed ( maybeCache, Nothing )


{-| Writes a unit that was just generated to the cache, when it is on, unless it was
found there whole. With `CacheVerify` it also reads back what was written.

A record found under the unit's key must be the one this build makes, fragment hash
included, or the compile crashes. Before the crash it tries to write the new fragment,
so that the two can be compared when both are there.

-}
cacheStoreStep : Maybe CacheState -> Units.UnitId -> Maybe String -> Maybe Lookup -> Maybe ( UnitRecord, Bundle.Fragment ) -> Task Never (Maybe CacheState)
cacheStoreStep maybeCache unit maybeKey maybeLookup made =
    case Maybe.map4 (\cache key found m -> { cache = cache, key = key, found = found, record = Tuple.first m, fragment = Tuple.second m }) maybeCache maybeKey maybeLookup made of
        Nothing ->
            Task.succeed maybeCache

        Just { cache, key, found, record, fragment } ->
            if not cache.write then
                Task.succeed maybeCache

            else
                timeTask
                    (\() ->
                        let
                            payload =
                                UnitRecord.encode record

                            write () =
                                Store.writeFragment cache.store fragment.hash fragment.bytes
                                    |> Task.andThen
                                        (\ok ->
                                            if ok then
                                                Store.writeEntry cache.store Store.UnitEntry key payload

                                            else
                                                Task.succeed False
                                        )

                            used =
                                ( key, fragment.hash ) :: cache.used

                            readBack ok =
                                if ok && cache.mode == Config.CacheVerify then
                                    lookupUnit cache.store cache.named unit key
                                        |> Task.map
                                            (\again ->
                                                { cache
                                                    | written = cache.written + 1
                                                    , used = used
                                                    , unread =
                                                        if again.state == "hit" && Maybe.map Tuple.second again.record == Just (Slices.hashBytes payload) then
                                                            cache.unread

                                                        else
                                                            cache.unread + 1
                                                }
                                            )

                                else if ok then
                                    Task.succeed { cache | written = cache.written + 1, used = used }

                                else
                                    Task.succeed { cache | unwritten = cache.unwritten + 1 }
                        in
                        case found.record of
                            Just ( stored, storedHash ) ->
                                if storedHash /= Slices.hashBytes payload then
                                    write ()
                                        |> Task.map (\_ -> crash (cacheMismatch cache.store unit key stored record))

                                else if found.fragment == Nothing then
                                    write () |> Task.andThen readBack

                                else
                                    Task.succeed cache

                            Nothing ->
                                write () |> Task.andThen readBack
                    )
                    |> Task.map (\( cache1, ms ) -> Just { cache1 | writeMs = cache1.writeMs + ms })


{-| Returns the message of the crash on two results under one unit key.
-}
cacheMismatch : Store.Store -> Units.UnitId -> String -> UnitRecord -> UnitRecord -> String
cacheMismatch store unit key stored made =
    let
        differing : List String
        differing =
            List.filterMap identity
                [ ifDiffers "fragment" (stored.fragment /= made.fragment)
                , ifDiffers "symbols" (stored.symbols /= made.symbols || stored.ops /= made.ops)
                , ifDiffers "lambdas" (stored.lambdas /= made.lambdas)
                , ifDiffers "kernel declarations" (stored.decls /= made.decls)
                , ifDiffers "effect managers" (stored.managers /= made.managers)
                , ifDiffers "types" (UnitRecord.typeKeys stored.types /= UnitRecord.typeKeys made.types)
                ]

        ifDiffers what differs =
            if differs then
                Just what

            else
                Nothing
    in
    String.concat
        [ "fragment cache: the unit "
        , Units.unitLabel unit
        , " has two results under the key "
        , key
        , " (they differ in: "
        , String.join ", " differing
        , "). Stored fragment "
        , stored.fragment
        , ", generated "
        , made.fragment
        , ", both in "
        , store.dir
        , "/frag. Code generation read something the unit's slices do not cover (plans/incremental-front-end-04-mlir-fragment-cache.md, G9)"
        ]


{-| Renders the counts of the cache as `--stats` prints them.
-}
renderCache : CacheState -> String
renderCache c =
    [ ( "hits", c.hits )
    , ( "misses", c.misses )
    , ( "pool", c.pool )
    , ( "damaged", c.damaged )
    , ( "noFragment", c.noFragment )
    , ( "written", c.written )
    , ( "unwritten", c.unwritten )
    , ( "unread", c.unread )
    , ( "poolHit"
      , if c.poolLookup == PoolHit then
            1

        else
            0
      )
    ]
        |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
        |> String.join " "


{-| Returns `rows` with the dump rows of one unit put in front, newest first: a row
`op <unit> <symbol> <hash>` for each op, and the unit's `unit` row with `key`.
-}
unitOpRows : Units.UnitId -> String -> List ( String, String ) -> List String -> List String
unitOpRows unit key opHashes rows =
    let
        label =
            Units.unitLabel unit
    in
    String.join "\t" [ "unit", label, key, String.fromInt (List.length opHashes) ]
        :: List.foldl (\( sym, h ) acc -> String.join "\t" [ "op", label, sym, h ] :: acc) rows opHashes


{-| Returns each op's symbol and hash, in order.
-}
opHashesOf : List MlirOp -> List ( String, String )
opHashesOf ops =
    List.map (\op -> ( Units.opSymbol op, Slices.opHash op )) ops


{-| Generates the whole program unit by unit in the order the module docstring
describes, and hands each unit's ops to `writer`. Returns the writer's final state and
the census, with the time of each step.

A unit's code is that of its specs' nodes and then of lambdas they queued
(`unitLambdas`). With `Config.bundleOn` the unit also has the kernel declarations its own
code uses, and the accumulators that record them are emptied between units
(`nextUnitContext`).

With `cache`, each unit of specs is looked up in the fragment cache by its unit key,
and written to it if it is not there. With `CacheOn`, one that is found whole is taken
from the cache and not generated. The units of the type descriptor pool are looked up too,
all at once (`findPool`) or one by one (`emitPoolUnits`).

-}
streamUnits : Config.EcoConfig -> FactsUse -> Mono.MonoGraph -> Maybe CacheState -> Writer s -> s -> Task Never ( s, TypeCensus )
streamUnits ecoConfig facts0 monoGraph0 cache writer s0 =
    let
        (Mono.MonoGraph { main, ports, flagsDecoder, flagsType }) =
            monoGraph0
    in
    buildContextTimed ecoConfig facts0 monoGraph0
        |> Task.andThen
            (\prepared ->
                let
                    -- Bound here so that the loop does not keep `prepared`, whose units hold every node.
                    tableTimes =
                        List.reverse prepared.timings
                in
                unitLoop ecoConfig
                    writer
                    { ctx =
                        if cache == Nothing then
                            prepared.ctx

                        else
                            Ctx.collectUsedTypes prepared.ctx
                    , remaining = prepared.units
                    , plan = { units = [], unitOf = prepared.plan.unitOf, buckets = prepared.plan.buckets }
                    , owners = prepared.owners
                    , generated = Dict.empty
                    , out = s0
                    , census = Units.emptyCensus
                    , nodesMs = 0
                    , lambdasMs = 0
                    , sortMs = 0
                    , emitMs = 0
                    , unitEmitMs = []
                    , lambdaSymbols = []
                    , dumpRows = []
                    , shared = emptyShared
                    , slices =
                        if slicesOn ecoConfig || cache /= Nothing then
                            Just { stamp = Slices.stamp ecoConfig, memo = Slices.emptyMemo, rows = [], slicesMs = 0, opHashMs = 0 }

                        else
                            Nothing
                    , cache = cache
                    , managers = Set.empty
                    , reusedLambdas = Set.empty
                    , reusedTypes = []
                    , asked = Set.empty
                    , guarded = { units = 0, types = 0 }
                    , readGuard = { units = 0, asked = 0, rounds = 0, memo = Slices.emptyMemo }
                    , facts = prepared.facts
                    , missed = []
                    , sliceOnly = False
                    , others = Nothing
                    , gone = []
                    }
                    |> Task.map (\loop -> ( loop, tableTimes ))
            )
        |> Task.andThen (finishUnits ecoConfig main ports flagsDecoder flagsType writer)


{-| What `besideUnits` returns: the facts of the build's own specializations with those of their units, what the slices asked for that was not read, the
times of the steps, and `whole`, which makes the whole output.
-}
type alias BesideMade =
    { facts : Maybe Gather.Gathered
    , missed : List Reads.Asked
    , timings : List ( String, Int )
    , whole : WholeAsk -> Task Never WholeMade
    }


{-| What is needed to make the whole output of a build that has the nodes of a part of the program: for each unit that is not the build's own the key that
the last build stored (`keys`, by the label of the unit), the directory of the fragment cache and the name of the manifest of this entry point there, and
whether the units that are generated are written to the cache.
-}
type alias WholeAsk =
    { keys : Dict.Dict String String
    , cacheRoot : String
    , entry : String
    , write : Bool
    }


{-| The whole output of a build that has the nodes of a part of the program. `output` has the fragments of all units, the newest first, and the census, as
`streamUnits` gives them. There is none when the fragment cache is not there to be used (`refused` says so), when it does not have a unit of another part
under the key that was stored (`gone` has their labels), or when a unit or the main entry asks for a row that was not read (`missed`).
-}
type alias WholeMade =
    { output : Maybe ( List Bundle.Fragment, TypeCensus )
    , gone : List String
    , missed : List Reads.Asked
    , refused : Maybe String
    }


{-| Makes the slices of the units that are wanted of a graph that has the nodes of a part of the program (`Beside`), and returns the facts of the build's own
specializations with what these units add to them, and the times of the steps. No unit is generated. A unit whose slices ask for a row that was not read is
left out, and `missed` has what to read then.

`whole` then makes the whole output from the same tables: it generates the build's own units, or takes them from the fragment cache when it has them under
their key, takes every other unit of the program from there by the key that the last build stored for it, and makes what follows the units as every build does
(`finishUnits`): the units of the type descriptors by the key of the pool, and the link unit. So nothing of the output is carried over from the last build
without a key that says that it is still right.

-}
besideUnits : Config.EcoConfig -> Beside -> Mono.MonoGraph -> Task Never BesideMade
besideUnits ecoConfig beside monoGraph0 =
    let
        (Mono.MonoGraph { main, ports, flagsDecoder, flagsType }) =
            monoGraph0
    in
    buildContextTimed ecoConfig (BesideFacts beside) monoGraph0
        |> Task.andThen
            (\prepared ->
                let
                    tableTimes =
                        List.reverse prepared.timings

                    start : Loop (List Bundle.Fragment)
                    start =
                        { ctx = Ctx.collectUsedTypes prepared.ctx
                        , remaining = prepared.units
                        , plan = { units = [], unitOf = prepared.plan.unitOf, buckets = prepared.plan.buckets }
                        , owners = prepared.owners
                        , generated = Dict.empty
                        , out = []
                        , census = Units.emptyCensus
                        , nodesMs = 0
                        , lambdasMs = 0
                        , sortMs = 0
                        , emitMs = 0
                        , unitEmitMs = []
                        , lambdaSymbols = []
                        , dumpRows = []
                        , shared = emptyShared
                        , slices = Just { stamp = Slices.stamp ecoConfig, memo = Slices.emptyMemo, rows = [], slicesMs = 0, opHashMs = 0 }
                        , cache = Nothing
                        , managers = Set.empty
                        , reusedLambdas = Set.empty
                        , reusedTypes = []
                        , asked = Set.empty
                        , guarded = { units = 0, types = 0 }
                        , readGuard = { units = 0, asked = 0, rounds = 0, memo = Slices.emptyMemo }
                        , facts = prepared.facts
                        , missed = []
                        , sliceOnly = True
                        , others = Just { own = Dict.empty, keys = Dict.empty }
                        , gone = []
                        }

                    nodesOf : Dict.Dict String (List ( Int, Mono.MonoNode ))
                    nodesOf =
                        Dict.fromList (List.map (\( unit, specs ) -> ( Units.unitLabel unit, specs )) prepared.units)

                    -- All units of the program, each with the nodes of its specializations if the build makes it.
                    all : List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
                    all =
                        List.map (\( unit, _ ) -> ( unit, Maybe.withDefault [] (Dict.get (Units.unitLabel unit) nodesOf) )) prepared.plan.units

                    whole : Loop (List Bundle.Fragment) -> WholeAsk -> Task Never WholeMade
                    whole sliced ask =
                        openCache ecoConfig ask.cacheRoot ask.entry
                            |> Task.andThen
                                (\maybeCache ->
                                    case maybeCache of
                                        Just cache ->
                                            if cache.mode /= Config.CacheOn || not (Config.bundleOn ecoConfig.names) then
                                                Task.succeed { output = Nothing, gone = [], missed = [], refused = Just "no-unit-cache" }

                                            else
                                                unitLoop ecoConfig
                                                    bundleWriter
                                                    { start
                                                        | remaining = all
                                                        , slices = Maybe.map (\ss -> { ss | memo = Slices.withoutAsked ss.memo }) sliced.slices
                                                        , cache = Just { cache | write = ask.write }
                                                        , facts = Nothing
                                                        , sliceOnly = False
                                                        , others = Maybe.map (\others -> { others | keys = ask.keys }) sliced.others
                                                    }
                                                    |> Task.andThen
                                                        (\loop ->
                                                            let
                                                                missed : List Reads.Asked
                                                                missed =
                                                                    if List.isEmpty loop.missed then
                                                                        Slices.linkMisses loop.ctx main flagsDecoder

                                                                    else
                                                                        loop.missed
                                                            in
                                                            if List.isEmpty loop.gone && List.isEmpty missed then
                                                                finishUnits ecoConfig main ports flagsDecoder flagsType bundleWriter ( loop, tableTimes )
                                                                    |> Task.map (\made -> { output = Just made, gone = [], missed = [], refused = Nothing })

                                                            else
                                                                Task.succeed { output = Nothing, gone = loop.gone, missed = missed, refused = Nothing }
                                                        )

                                        Nothing ->
                                            Task.succeed { output = Nothing, gone = [], missed = [], refused = Just "no-unit-cache" }
                                )
                in
                unitLoop ecoConfig bundleWriter start
                    |> Task.map
                        (\loop ->
                            { facts = loop.facts
                            , missed = loop.missed
                            , timings = tableTimes ++ [ ( "units: slices", Maybe.withDefault 0 (Maybe.map .slicesMs loop.slices) ) ]
                            , whole = whole loop
                            }
                        )
            )


{-| Says what came of the lookup of the type descriptor pool, as `--stats` prints it.
-}
poolText : PoolLookup -> String
poolText lookup =
    case lookup of
        PoolNotAsked ->
            "none"

        PoolHit ->
            "hit"

        PoolMiss ->
            "miss"


{-| Assembles the bundle from the fragments of a whole output, which are given newest first.
-}
bundleOf : List Bundle.Fragment -> Bytes.Bytes
bundleOf revFrags =
    Bundle.encode (List.reverse revFrags)


{-| Writes the whole output of a build that made a part of the program (`besideUnits`) to `target`, as `streamMlirBytecode` writes that of a build that
makes everything, and returns the census with the time of the write.
-}
writeWhole : String -> TypeCensus -> Bytes.Bytes -> Task Never TypeCensus
writeWhole target census bytes =
    writeOutput target census ( bytes, [] ) |> Task.map Tuple.second


{-| Emits the units left in `st.remaining`, one after the other.
-}
unitLoop : Config.EcoConfig -> Writer s -> Loop s -> Task Never (Loop s)
unitLoop ecoConfig writer st =
    case st.remaining of
        [] ->
            Task.succeed st

        ( unit, specs ) :: rest ->
            (case ( st.sliceOnly, Maybe.map (keyOfOther unit) st.others ) of
                ( False, Just (Stored maybeKey) ) ->
                    replayStored ecoConfig writer st unit rest maybeKey

                ( False, Just (Own key) ) ->
                    -- The slices of the unit were made before, and its key with them.
                    lookupOrGenerate ecoConfig writer st unit specs rest (Just key)

                _ ->
                    unitSliceStep ecoConfig (askedFor st.facts st.slices) st.ctx unit specs
                        |> Task.andThen
                            (\( ( slices, maybeKey, made ), missing ) ->
                                if not (List.isEmpty missing) then
                                    -- Code generation reads what the slices read, so it would miss the same.
                                    Task.succeed { st | remaining = rest, missed = missing ++ st.missed }

                                else
                                    let
                                        st1 : Loop s
                                        st1 =
                                            { st | slices = slices, facts = Maybe.map2 (Gather.withUnit unit) made st.facts }
                                    in
                                    if st.sliceOnly then
                                        Task.succeed { st1 | remaining = rest, others = Maybe.map2 (noteOwn unit) maybeKey st1.others }

                                    else
                                        lookupOrGenerate ecoConfig writer st1 unit specs rest maybeKey
                            )
            )
                |> Task.andThen (unitLoop ecoConfig writer)


{-| Which key a unit has in a loop that is given `Others`: the one that this build made for it, or the one that was stored, if any.
-}
type OtherKey
    = Own String
    | Stored (Maybe String)


keyOfOther : Units.UnitId -> Others -> OtherKey
keyOfOther unit others =
    let
        label : String
        label =
            Units.unitLabel unit
    in
    case Dict.get label others.own of
        Just key ->
            Own key

        Nothing ->
            Stored (Dict.get label others.keys)


noteOwn : Units.UnitId -> String -> Others -> Others
noteOwn unit key others =
    { others | own = Dict.insert (Units.unitLabel unit) key others.own }


{-| Looks the unit up in the fragment cache under its key, and takes it from there or generates it.
-}
lookupOrGenerate :
    Config.EcoConfig
    -> Writer s
    -> Loop s
    -> Units.UnitId
    -> List ( Int, Mono.MonoNode )
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> Maybe String
    -> Task Never (Loop s)
lookupOrGenerate ecoConfig writer st unit specs rest maybeKey =
    cacheLookupStep st.cache unit maybeKey
        |> Task.andThen
            (\( cache, maybeLookup ) ->
                let
                    st1 =
                        { st | slices = noteLookup ecoConfig unit maybeLookup st.slices, cache = cache }
                in
                case reusable cache maybeLookup of
                    Just ( record, bytes ) ->
                        timeTask (\() -> Task.succeed (reuseUnit ecoConfig writer st1 unit rest record bytes))
                            |> Task.map
                                (\( st2, ms ) ->
                                    { st2 | cache = Maybe.map (\c -> { c | replayMs = c.replayMs + ms }) st2.cache }
                                )

                    Nothing ->
                        generateUnit ecoConfig writer st1 unit specs rest maybeKey maybeLookup
            )


{-| Takes a unit that is not the build's own from the fragment cache by the key that the last build stored for it. When there is no such key, or the cache has
not both the record and the fragment, the unit is noted in `gone`.
-}
replayStored : Config.EcoConfig -> Writer s -> Loop s -> Units.UnitId -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) ) -> Maybe String -> Task Never (Loop s)
replayStored ecoConfig writer st unit rest maybeKey =
    case maybeKey of
        Nothing ->
            Task.succeed { st | remaining = rest, gone = Units.unitLabel unit :: st.gone }

        Just key ->
            cacheLookupStep st.cache unit (Just key)
                |> Task.andThen
                    (\( cache, maybeLookup ) ->
                        case reusable cache maybeLookup of
                            Just ( record, bytes ) ->
                                timeTask (\() -> Task.succeed (reuseUnit ecoConfig writer { st | cache = cache } unit rest record bytes))
                                    |> Task.map
                                        (\( st2, ms ) ->
                                            { st2 | cache = Maybe.map (\c -> { c | replayMs = c.replayMs + ms }) st2.cache }
                                        )

                            Nothing ->
                                Task.succeed { st | remaining = rest, cache = cache, gone = Units.unitLabel unit :: st.gone }
                    )


{-| Makes the slices of the next unit note the types whose layout they have in them, if the build collects facts.
-}
askedFor : Maybe Gather.Gathered -> Maybe SliceState -> Maybe SliceState
askedFor facts slices =
    case ( facts, slices ) of
        ( Just _, Just ss ) ->
            let
                memo : Slices.Memo
                memo =
                    ss.memo
            in
            Just { ss | memo = { memo | asked = Just Kv.empty } }

        _ ->
            slices


{-| Returns the unit's record and fragment, when the cache has both and is there to be
used (`CacheOn`).
-}
reusable : Maybe CacheState -> Maybe Lookup -> Maybe ( UnitRecord, Bytes.Bytes )
reusable maybeCache maybeLookup =
    case ( Maybe.map .mode maybeCache, maybeLookup ) of
        ( Just Config.CacheOn, Just found ) ->
            Maybe.map2 (\( record, _ ) bytes -> ( record, bytes )) found.record found.fragment

        _ ->
            Nothing


{-| Takes the unit `unit` from the cache in place of generating it: adds its fragment
to the output, and passes on to the rest of the build what its record `record` holds,
such as:

  - its symbols and kernel declarations, for the duplicate check;
  - its types, for the descriptor pool. When the pool is looked up as a whole (`poolAsked`),
    their keys are enough and they are kept for a build that does not find it. Otherwise
    they are registered, so that the pool has their descriptors;
  - the effect managers it reaches, for the main entry;
  - its row of the census.

A lambda that the unit shares with another is not compared here. The back end
compares the two functions when it merges the bundle (`eco::loadProgramModule`).

-}
reuseUnit :
    Config.EcoConfig
    -> Writer s
    -> Loop s
    -> Units.UnitId
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> UnitRecord
    -> Bytes.Bytes
    -> Loop s
reuseUnit ecoConfig writer st unit rest record bytes =
    let
        shared : Shared
        shared =
            noteSymbols (isLambdaOf st) unit record.decls [] (List.map Tuple.first record.decls ++ record.symbols) st.shared

        asksPool : Bool
        asksPool =
            poolAsked ecoConfig st.cache

        ctx : Ctx.Context
        ctx =
            if asksPool then
                st.ctx

            else
                registerTypes record.types st.ctx

        isForeign : String -> Bool
        isForeign name =
            case Dict.get name st.owners of
                Just owner ->
                    Units.unitOfSymbol st.plan owner /= unit

                Nothing ->
                    False
    in
    { st
        | ctx = nextUnitContext ecoConfig ctx
        , remaining = rest
        , out = writer.reuse { unit = unit, bytes = bytes, hash = record.fragment } st.out
        , census =
            Units.addUnitCensus
                { specs = record.specs
                , ops = record.ops
                , foreign = List.length (List.filter isForeign record.lambdas)
                , requeued = List.length (List.filter (isLambdaOf st) record.lambdas)
                }
                st.census
        , shared = shared
        , managers = List.foldl Set.insert st.managers record.managers
        , reusedLambdas = List.foldl Set.insert st.reusedLambdas record.lambdas
        , reusedTypes =
            if asksPool then
                record.types :: st.reusedTypes

            else
                st.reusedTypes
        , asked =
            if asksPool then
                addAsked record.types st.asked

            else
                st.asked
    }


{-| Registers the types of a unit that was taken from the cache.
-}
registerTypes : UnitRecord.Types -> Ctx.Context -> Ctx.Context
registerTypes types ctx =
    case UnitRecord.readTypes types of
        Just read ->
            List.foldl (\t c -> Tuple.second (Ctx.getOrCreateTypeIdForMonoType t c)) ctx read

        Nothing ->
            -- The entry passed its check, so these are the bytes that this compiler wrote.
            crash "fragment cache: the types of a unit record cannot be read, although the record is not damaged"


{-| Adds the descriptor keys of a unit's types to those of the units before.
-}
addAsked : UnitRecord.Types -> Set.Set ( Int, Int ) -> Set.Set ( Int, Int )
addAsked types asked =
    List.foldl
        (\key acc ->
            if Set.member key acc then
                acc

            else
                Set.insert key acc
        )
        asked
        (UnitRecord.typeKeys types)


{-| Tells whether a unit before this one has a lambda of the name `name`, generated or
from the cache.
-}
isLambdaOf : Loop s -> String -> Bool
isLambdaOf st name =
    Dict.member name st.generated || Set.member name st.reusedLambdas


{-| Generates and emits the unit `unit`, writes it to the cache when that is on, and
returns the loop's state after it, with `rest` left to do.
-}
generateUnit :
    Config.EcoConfig
    -> Writer s
    -> Loop s
    -> Units.UnitId
    -> List ( Int, Mono.MonoNode )
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> Maybe String
    -> Maybe Lookup
    -> Task Never (Loop s)
generateUnit ecoConfig writer st0 unit specs rest maybeKey maybeLookup =
    let
        guard : Maybe Layouts.Guard
        guard =
            guardOf ecoConfig st0.ctx unit specs

        st1 : Loop s
        st1 =
            case guard of
                Just { types } ->
                    { st0 | guarded = { units = st0.guarded.units + 1, types = st0.guarded.types + Mono.layoutMapSize types } }

                Nothing ->
                    st0

        ( readGuard, tables ) =
            guardReads ecoConfig st1.ctx unit specs st1.readGuard

        st : Loop s
        st =
            { st1 | readGuard = readGuard }

        -- The guards are for the nodes and the lambdas. What comes after them is not part of the unit.
        guardedCtx : Ctx.Context
        guardedCtx =
            withTables tables <|
                if guard == Nothing then
                    st.ctx

                else
                    Ctx.withLayoutGuard guard st.ctx

        unguarded : UnitLambdas -> UnitLambdas
        unguarded lam =
            let
                ctx : Ctx.Context
                ctx =
                    withTables (Maybe.map (\_ -> st.ctx.tables) tables) lam.ctx
            in
            if guard == Nothing then
                { lam | ctx = ctx }

            else
                { lam | ctx = Ctx.withLayoutGuard Nothing ctx }

        withTables : Maybe Ctx.Tables -> Ctx.Context -> Ctx.Context
        withTables maybeTables ctx =
            case maybeTables of
                Just some ->
                    { ctx | tables = some }

                Nothing ->
                    ctx
    in
    timeTask (\() -> Task.succeed (generateUnitNodes guardedCtx specs))
        |> Task.andThen
            (\( ( chunks, ctxNodes ), nodesMs ) ->
                timeTask (\() -> Task.succeed (unguarded (unitLambdas ecoConfig st.generated ctxNodes)))
                    |> Task.andThen
                        (\( lam, lambdasMs ) ->
                            timeTask (\() -> Task.succeed (unitOutput ecoConfig st unit (List.concatMap Tuple.second chunks ++ lam.ops) lam.ctx))
                                |> Task.andThen
                                    (\( uo, sortMs ) ->
                                        timeTask (\() -> writer.emit uo.out st.out)
                                            |> Task.andThen
                                                (\( out, emitMs ) ->
                                                    unitOpHashStep ecoConfig st.slices unit maybeKey uo.out.ops
                                                        |> Task.andThen
                                                            (\slices ->
                                                                let
                                                                    made : Maybe ( UnitRecord, Bundle.Fragment )
                                                                    made =
                                                                        writer.last out
                                                                            |> Maybe.map (\fragment -> ( unitRecordOf unit chunks lam uo fragment, fragment ))

                                                                    asked : Set.Set ( Int, Int )
                                                                    asked =
                                                                        if poolAsked ecoConfig st.cache then
                                                                            addAsked (Maybe.withDefault (UnitRecord.typesOf (Ctx.usedTypes lam.ctx)) (Maybe.map (Tuple.first >> .types) made)) st.asked

                                                                        else
                                                                            st.asked
                                                                in
                                                                cacheStoreStep st.cache unit maybeKey maybeLookup made
                                                                    |> Task.map
                                                                        (\cache ->
                                                                            afterUnit ecoConfig { st | slices = slices, cache = cache, asked = asked } unit rest chunks lam uo out nodesMs lambdasMs sortMs emitMs
                                                                        )
                                                            )
                                                )
                                    )
                        )
            )


{-| Tells whether the layouts that code generation reads are checked, which is the value
256 of `test.loopCheck`.
-}
guardOn : Config.EcoConfig -> Bool
guardOn ecoConfig =
    modBy 2 (ecoConfig.test.loopCheck // 256) == 1


{-| Returns the guard on the layouts that generating the unit `unit` may read, those that
its key covers, when they are checked (`guardOn`). The bit of value 8 in `test.inject`
leaves out the types named `Maybe`, to show that the check finds a read.
-}
guardOf : Config.EcoConfig -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Maybe Layouts.Guard
guardOf ecoConfig ctx unit specs =
    if guardOn ecoConfig then
        let
            covered : Mono.LayoutMap ()
            covered =
                Reads.everythingLoaded (Slices.typesWithLayout ctx unit specs)

            isMaybe : Mono.MonoType -> Bool
            isMaybe t =
                case t of
                    Mono.MCustom _ "Maybe" _ ->
                        True

                    _ ->
                        False
        in
        Just
            { unit = Units.unitLabel unit
            , types =
                if modBy 2 (ecoConfig.test.inject // 8) == 1 then
                    Mono.layoutMapFoldl
                        (\t () acc ->
                            if isMaybe t then
                                acc

                            else
                                Mono.layoutMapInsert t () acc
                        )
                        Mono.layoutMapEmpty
                        covered

                else
                    covered
            }

    else
        Nothing


{-| Tells whether code generation may read only what the slice of the unit asked for, which is the value 512 of
`test.loopCheck`.
-}
readGuardOn : Config.EcoConfig -> Bool
readGuardOn ecoConfig =
    modBy 2 (ecoConfig.test.loopCheck // 512) == 1


{-| What the check of the reads has counted: the units generated under it, what their slices asked for, and in how many rounds.
`memo` is that of the slices it computes.
-}
type alias ReadGuard =
    { units : Int
    , asked : Int
    , rounds : Int
    , memo : Slices.Memo
    }


{-| Returns the tables that the unit `unit` may read, with what its slice asks for and nothing else, when that is checked
(`readGuardOn`), and the counts with it added. The slice is computed for this whatever else needs it.
-}
guardReads : Config.EcoConfig -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> ReadGuard -> ( ReadGuard, Maybe Ctx.Tables )
guardReads ecoConfig ctx unit specs guard =
    if readGuardOn ecoConfig then
        let
            ( asked, memo ) =
                Slices.asksOf ctx unit specs guard.memo
        in
        ( countReads asked { guard | memo = memo }
        , Just (askedTables ecoConfig (Units.unitLabel unit) asked ctx.tables)
        )

    else
        ( guard, Nothing )


{-| Does for the link unit what `guardReads` does for a unit of specs. Without the check the tables are those of `ctx`.
-}
guardLinkReads : Config.EcoConfig -> Ctx.Context -> Mono.MainInfo -> Maybe Mono.SpecId -> ReadGuard -> ( ReadGuard, Ctx.Tables )
guardLinkReads ecoConfig ctx main flagsInit guard =
    if readGuardOn ecoConfig then
        let
            asked =
                Slices.linkAsks ctx main flagsInit
        in
        ( countReads asked guard, askedTables ecoConfig (Units.unitLabel Units.linkUnit) asked ctx.tables )

    else
        ( guard, ctx.tables )


countReads : Slices.Asked -> ReadGuard -> ReadGuard
countReads { asks, rounds } guard =
    { guard | units = guard.units + 1, asked = guard.asked + Reads.countAsks asks, rounds = guard.rounds + rounds }


{-| Returns the tables with what was asked for. The bit of value 16 in `test.inject` leaves out the signatures, to show that
the check finds a read.
-}
askedTables : Config.EcoConfig -> String -> Slices.Asked -> Ctx.Tables -> Ctx.Tables
askedTables ecoConfig label { asks } whole =
    let
        tables : Ctx.Tables
        tables =
            Ctx.onlyAsked label asks whole
    in
    if modBy 2 (ecoConfig.test.inject // 16) == 1 then
        { tables | signatures = Reads.onlyAsked label Reads.noAsks whole.signatures }

    else
        tables


{-| Returns the record that the cache keeps of a generated unit.
-}
unitRecordOf : Units.UnitId -> List ( String, List MlirOp ) -> UnitLambdas -> UnitResult -> Bundle.Fragment -> UnitRecord
unitRecordOf unit chunks lam uo fragment =
    let
        declSymbols : Set.Set String
        declSymbols =
            Set.fromList (List.map Tuple.first uo.declHashes)
    in
    { unit = Units.unitLabel unit
    , fragment = fragment.hash
    , specs = List.length chunks
    , ops = List.length uo.out.ops
    , symbols = List.map Units.opSymbol uo.out.ops |> List.filter (\sym -> not (Set.member sym declSymbols))
    , lambdas = lam.own
    , decls = uo.declHashes
    , managers = Set.toList lam.ctx.ecoSystemManagers
    , types = UnitRecord.typesOf (Ctx.usedTypes lam.ctx)
    }


{-| Computes the slices of the unit's specs when there is slice state, timing it, and
returns the unit's key. With `names.slicesDump` set it adds their dump rows, and under the
value 128 of `test.loopCheck` a row for the entry of each (`Slices.entryRow`) and one for
its facts (`SpecFacts.countsRow`).
-}
unitSliceStep : Config.EcoConfig -> Maybe SliceState -> Ctx.Context -> Units.UnitId -> List ( Int, Mono.MonoNode ) -> Task Never ( ( Maybe SliceState, Maybe String, Maybe Gather.UnitMade ), List Reads.Asked )
unitSliceStep ecoConfig maybeState ctx unit specs =
    case maybeState of
        Nothing ->
            Task.succeed ( ( Nothing, Nothing, Nothing ), [] )

        Just ss ->
            timeTask (\() -> Task.succeed (Slices.unitSlices (slicesOn ecoConfig) ss.stamp ctx unit specs ss.memo))
                |> Task.map
                    (\( ( slices, memo0 ), slicesMs ) ->
                        case Reads.outcome slices of
                            Reads.ToLoad missing ->
                                ( ( maybeState, Nothing, Nothing ), missing )

                            Reads.Whole us ->
                                ( unitSlicesMade ecoConfig ss ctx specs us memo0 slicesMs, [] )
                    )


{-| Adds the slices of a unit to the slice state, and returns the key of the unit and what the facts take of it.
-}
unitSlicesMade : Config.EcoConfig -> SliceState -> Ctx.Context -> List ( Int, Mono.MonoNode ) -> Slices.UnitSlices -> Slices.Memo -> Int -> ( Maybe SliceState, Maybe String, Maybe Gather.UnitMade )
unitSlicesMade ecoConfig ss ctx specs us memo0 slicesMs =
    let
        ( rows, memo ) =
            if slicesOn ecoConfig && modBy 2 (ecoConfig.test.loopCheck // 128) == 1 then
                List.foldl
                    (\( specId, node ) ( acc, m ) -> Tuple.mapFirst (\entry -> SpecFacts.countsRow ecoConfig (Layouts.allCtorShapes ctx.layouts) specId node :: Reads.everythingLoaded entry :: acc) (Slices.entryRow ctx specId node m))
                    ( List.reverse us.rows ++ ss.rows, memo0 )
                    specs

            else
                ( List.reverse us.rows ++ ss.rows, memo0 )
    in
    ( Just
        { ss
            | memo = memo
            , rows = rows
            , slicesMs = ss.slicesMs + slicesMs
        }
    , Just us.key
    , Maybe.map (\asked -> { key = us.key, slices = us.slices, reached = Set.toList (List.foldl Set.union Set.empty us.reached), layouts = Kv.foldUnordered (\t _ acc -> ( t, Maybe.withDefault "" (Kv.get t memo0.types) ) :: acc) [] asked }) memo0.asked
    )


{-| Hashes the unit's ops `ops` with `names.slicesDump` set, timing it, and adds their
dump rows and the unit's.
-}
unitOpHashStep : Config.EcoConfig -> Maybe SliceState -> Units.UnitId -> Maybe String -> List MlirOp -> Task Never (Maybe SliceState)
unitOpHashStep ecoConfig maybeState unit maybeKey ops =
    case ( maybeState, slicesOn ecoConfig ) of
        ( Just ss, True ) ->
            timeTask (\() -> Task.succeed (opHashesOf ops))
                |> Task.map
                    (\( hashes, opHashMs ) ->
                        Just { ss | rows = unitOpRows unit (Maybe.withDefault "" maybeKey) hashes ss.rows, opHashMs = ss.opHashMs + opHashMs }
                    )

        _ ->
            Task.succeed maybeState


{-| Adds the row `cache <unit> <what was found>` with `names.slicesDump` set.
-}
noteLookup : Config.EcoConfig -> Units.UnitId -> Maybe Lookup -> Maybe SliceState -> Maybe SliceState
noteLookup ecoConfig unit maybeLookup maybeState =
    case ( maybeLookup, maybeState, slicesOn ecoConfig ) of
        ( Just found, Just ss, True ) ->
            Just { ss | rows = String.join "\t" [ "cache", Units.unitLabel unit, found.state ] :: ss.rows }

        _ ->
            maybeState


{-| The lambdas one unit generated, as `Lambdas.processLambdasUnit` returns them.
-}
type alias UnitLambdas =
    { ops : List MlirOp, ctx : Ctx.Context, generated : Dict.Dict String Ctx.PendingLambda, requeued : Int, own : List String }


{-| One unit's output (`unitOutput`): the ops for the writer and the duplicate check's
state after it, and with `Config.bundleOn` its kernel declarations (`sharedOps`) and the
hash of each of them under its symbol.
-}
type alias UnitResult =
    { out : UnitOut, shared : Shared, sharedOps : List MlirOp, declHashes : List ( String, String ) }


{-| Generates the lambdas one unit's nodes queued: with `Config.bundleOn` all of them
(`Lambdas.processLambdasUnit`), otherwise those no earlier unit generated
(`Lambdas.processLambdasAfter`).
-}
unitLambdas : Config.EcoConfig -> Dict.Dict String Ctx.PendingLambda -> Ctx.Context -> UnitLambdas
unitLambdas ecoConfig generated ctx =
    if Config.bundleOn ecoConfig.names then
        Lambdas.processLambdasUnit generated ctx

    else
        Lambdas.processLambdasAfter generated ctx


{-| Returns a unit's output from its code ops and the context after them, sorted by
symbol. With `Config.bundleOn` that is the code ops together with the unit's own kernel
declarations, after the duplicate check (`checkShared`), and otherwise the code ops
alone.
-}
unitOutput :
    Config.EcoConfig
    -> Loop s
    -> Units.UnitId
    -> List MlirOp
    -> Ctx.Context
    -> UnitResult
unitOutput ecoConfig st unit codeOps ctx =
    if Config.bundleOn ecoConfig.names then
        let
            declOps =
                kernelDeclOpsOf ctx

            declHashes =
                opHashesOf declOps

            ops =
                Units.sortOps (codeOps ++ declOps)

            ( shared, fresh ) =
                checkShared (isLambdaOf st) unit declHashes [] ops st.shared
        in
        { out = { unit = unit, ops = ops, fresh = fresh }, shared = shared, sharedOps = declOps, declHashes = declHashes }

    else
        let
            ops =
                Units.sortOps codeOps
        in
        { out = { unit = unit, ops = ops, fresh = ops }, shared = st.shared, sharedOps = [], declHashes = [] }


{-| Runs the duplicate check of `noteSymbols` over one unit's ops `ops`, and returns
the state with them added and the ops no earlier unit emitted.
-}
checkShared : (String -> Bool) -> Units.UnitId -> List ( String, String ) -> List ( String, String ) -> List MlirOp -> Shared -> ( Shared, List MlirOp )
checkShared isLambda unit decls descs ops shared0 =
    ( noteSymbols isLambda unit decls descs (List.map Units.opSymbol ops) shared0
    , List.filter (\op -> not (Units.opSymbol op /= "" && Set.member (Units.opSymbol op) shared0.emitted)) ops
    )


{-| Checks the symbols `syms` of one unit's ops against those of the units before it,
and returns the state with them added. `decls` are the unit's kernel declarations and
`descs` its type descriptors, each with the hash of the op.

A kernel declaration or type descriptor must be equal to the first one with its symbol.
A symbol that no declaration or descriptor so far has, and that an earlier unit emitted,
must be that of a lambda an earlier unit has (`isLambda`, on the lambda's name).
Otherwise the compile crashes. Whether two lambdas of one name are the same is not
checked here.

-}
noteSymbols : (String -> Bool) -> Units.UnitId -> List ( String, String ) -> List ( String, String ) -> List String -> Shared -> Shared
noteSymbols isLambda unit decls descs syms shared0 =
    let
        firstCopy kind ( sym, opHash ) firsts =
            case Dict.get sym firsts of
                Just first ->
                    if first == opHash then
                        firsts

                    else
                        crash
                            ("output units: two units emit different "
                                ++ kind
                                ++ " under the symbol "
                                ++ sym
                                ++ " (the second in "
                                ++ Units.unitLabel unit
                                ++ "; plans/incremental-front-end-04-mlir-fragment-cache.md C2)"
                            )

                Nothing ->
                    Dict.insert sym opHash firsts

        firstDecls =
            List.foldl (firstCopy "kernel declarations") shared0.firstDecls decls

        firstDescs =
            List.foldl (firstCopy "type descriptors") shared0.firstDescs descs

        lambdaRepeats =
            List.foldl
                (\sym n ->
                    if sym == "" || not (Set.member sym shared0.emitted) || Dict.member sym firstDecls || Dict.member sym firstDescs then
                        n

                    else if isLambda (dropCapSuffix sym) then
                        n + 1

                    else
                        crash
                            ("output units: the symbol "
                                ++ sym
                                ++ " is emitted by two units (the second "
                                ++ Units.unitLabel unit
                                ++ "), and it is no kernel declaration, type descriptor or lambda (NAME_001)"
                            )
                )
                0
                syms
    in
    { emitted = List.foldl Set.insert shared0.emitted syms
    , firstDecls = firstDecls
    , firstDescs = firstDescs
    , declCopies = shared0.declCopies + List.length decls
    , descCopies = shared0.descCopies + List.length descs
    , lambdaCopies = shared0.lambdaCopies + lambdaRepeats
    }


{-| Generates the nodes `specs` of one unit, in order, and returns each one's
ops under its symbol, with the context after the last.
-}
generateUnitNodes : Ctx.Context -> List ( Int, Mono.MonoNode ) -> ( List ( String, List MlirOp ), Ctx.Context )
generateUnitNodes ctx0 specs =
    let
        ( revChunks, ctxOut ) =
            List.foldl
                (\( specId, node ) ( acc, ctx ) ->
                    let
                        ( ops, ctx1 ) =
                            generateNodeOps ctx specId node
                    in
                    ( ( Ctx.symbolOf specId ctx, ops ) :: acc, ctx1 )
                )
                ( [], ctx0 )
                specs
    in
    ( List.reverse revChunks, ctxOut )


{-| Returns the context for the next unit: `ctx` with function-local fields emptied, so
that what one unit's last function recorded in them does not reach the next unit.

With `Config.bundleOn` the kernel declarations, the effect managers and, when they are
collected, the types asked for are emptied too, so that the next unit records only
those of its own code (`Loop.managers` has those of the units so far). The registered
types are kept, since the units share one registry. That does not make a unit's code
depend on the units before it, because a type's descriptor symbol does not depend on
when it was registered.

-}
nextUnitContext : Config.EcoConfig -> Ctx.Context -> Ctx.Context
nextUnitContext ecoConfig lctx =
    let
        cleared =
            { lctx
                | nextVar = 0
                , varMappings = Dict.empty
                , currentLetSiblings = Dict.empty
                , leftLets = Dict.empty
                , letChain = []
                , fusionScope = Scope.empty
                , currentFuncName = ""
                , localFnOrdinal = 0
                , localEvaluatorParams = Dict.empty
                , fwdRefdLetNames = Set.empty
                , tailRecLetBody = Nothing
                , splitAggParams = Dict.empty
                , sretTailLayout = Nothing
                , sretTailCtor = Nothing
            }
    in
    if not (Config.bundleOn ecoConfig.names) then
        cleared

    else if cleared.typeRegistry.used == Nothing then
        { cleared | kernelDecls = Dict.empty, ecoSystemManagers = Set.empty }

    else
        Ctx.collectUsedTypes { cleared | kernelDecls = Dict.empty, ecoSystemManagers = Set.empty }


{-| Returns the loop state after one generated unit: the next unit's context
(`nextUnitContext`), the census and the dumps with the unit's rows added, and the
times added up.
-}
afterUnit :
    Config.EcoConfig
    -> Loop s
    -> Units.UnitId
    -> List ( Units.UnitId, List ( Int, Mono.MonoNode ) )
    -> List ( String, List MlirOp )
    -> UnitLambdas
    -> UnitResult
    -> s
    -> Int
    -> Int
    -> Int
    -> Int
    -> Loop s
afterUnit ecoConfig st unit rest chunks lam uo out nodesMs lambdasMs sortMs emitMs =
    let
        lctx =
            lam.ctx

        lambdaSyms =
            List.map Units.opSymbol lam.ops

        ownerOf sym =
            Dict.get (dropCapSuffix sym) st.owners

        foreign =
            List.foldl
                (\sym n ->
                    case ownerOf sym of
                        Just owner ->
                            if Units.unitOfSymbol st.plan owner /= unit then
                                n + 1

                            else
                                n

                        Nothing ->
                            n
                )
                0
                lambdaSyms

        label =
            Units.unitLabel unit

        dumpRows =
            if String.isEmpty ecoConfig.names.unitsDump then
                []

            else
                List.concatMap
                    (\( specSym, nodeOps ) ->
                        List.map (\op -> String.join "\t" [ label, Units.opSymbol op, "spec", specSym ]) nodeOps
                    )
                    chunks
                    ++ List.map (\sym -> String.join "\t" [ label, sym, "lambda", Maybe.withDefault "-" (ownerOf sym) ]) lambdaSyms
                    ++ List.map (\op -> String.join "\t" [ label, Units.opSymbol op, "shared", "-" ]) uo.sharedOps
    in
    { st
        | ctx = nextUnitContext ecoConfig lctx
        , remaining = rest
        , generated = lam.generated
        , out = out
        , census =
            Units.addUnitCensus
                { specs = List.length chunks, ops = List.length uo.out.ops, foreign = foreign, requeued = lam.requeued }
                st.census
        , nodesMs = st.nodesMs + nodesMs
        , lambdasMs = st.lambdasMs + lambdasMs
        , sortMs = st.sortMs + sortMs
        , emitMs = st.emitMs + emitMs
        , unitEmitMs = emitMs :: st.unitEmitMs
        , lambdaSymbols =
            if String.isEmpty ecoConfig.names.dump then
                st.lambdaSymbols

            else
                lambdaSyms ++ st.lambdaSymbols
        , dumpRows = List.reverse dumpRows ++ st.dumpRows
        , shared = uo.shared
        , managers = Set.union lctx.ecoSystemManagers st.managers
    }


{-| Returns a lambda's function symbol without the `$cap` suffix of a fast clone.
-}
dropCapSuffix : String -> String
dropCapSuffix sym =
    if String.endsWith "$cap" sym then
        String.dropRight 4 sym

    else
        sym


{-| Generates and emits what follows the units of specs, and returns the writer's state
and the census with the times.

Without `Config.bundleOn` that is the shared unit (the kernel declarations, then the
type information) and the link unit (the main entry), whose ops are not sorted. With it,
that is the units of the type descriptor pool (`descPoolUnits`), which can come from the
fragment cache, and then the link unit with its own kernel declarations, which is never
kept there. When the whole pool is found (`findPool`), no descriptor is made. Otherwise
they all are, and each unit is looked up by itself (`emitPoolUnits`).

-}
finishUnits :
    Config.EcoConfig
    -> Mono.MainInfo
    -> List Mono.PortRegistration
    -> Maybe Mono.SpecId
    -> Maybe Mono.MonoType
    -> Writer s
    -> ( Loop s, List ( String, Int ) )
    -> Task Never ( s, TypeCensus )
finishUnits ecoConfig main ports flagsDecoder flagsType writer ( st0, tableTimes ) =
    let
        ( readGuard, linkTables ) =
            guardLinkReads ecoConfig st0.ctx main flagsDecoder st0.readGuard

        st =
            { st0 | readGuard = readGuard }

        bundle =
            Config.bundleOn ecoConfig.names

        unitsCtx =
            st.ctx

        tailCtx =
            { unitsCtx | ecoSystemManagers = Set.union st.managers unitsCtx.ecoSystemManagers, tables = linkTables }
    in
    findPool ecoConfig ports flagsType st
        |> Task.andThen
            (\found ->
                timeTask
                    (\() ->
                        Task.succeed
                            (case found.pool of
                                Just whole ->
                                    let
                                        tail =
                                            generateTail main ports flagsDecoder flagsType st.lambdaSymbols tailCtx

                                        census =
                                            tail.typeCensus
                                    in
                                    ( { tail | typeCensus = { census | typeKeys = whole.record.types, typeKeyCollisions = whole.record.collisions } }, [] )

                                Nothing ->
                                    let
                                        tail =
                                            generateTail main ports flagsDecoder flagsType st.lambdaSymbols (List.foldr registerTypes tailCtx st.reusedTypes)
                                    in
                                    ( tail, typeOpsOf tail.typedCtx )
                            )
                    )
                    |> Task.map (Tuple.pair found)
            )
        |> Task.andThen
            (\( found, ( ( tail, typeOps ), tailMs ) ) ->
                let
                    ( linkOut, sharedAfter ) =
                        if bundle then
                            let
                                ops =
                                    Units.sortOps (tail.mainOps ++ tail.kernelDeclOps)

                                ( shared, fresh ) =
                                    checkShared (isLambdaOf st) Units.linkUnit (opHashesOf tail.kernelDeclOps) [] ops st.shared
                            in
                            ( { unit = Units.linkUnit, ops = ops, fresh = fresh }, shared )

                        else
                            ( { unit = Units.linkUnit, ops = tail.mainOps, fresh = tail.mainOps }, st.shared )

                    before =
                        if bundle then
                            descPoolUnits typeOps

                        else
                            let
                                ops =
                                    tail.kernelDeclOps ++ typeOps
                            in
                            [ { unit = Units.sharedUnit, ops = ops, fresh = ops } ]
                in
                (case found.pool of
                    Just whole ->
                        Task.succeed { out = List.foldl writer.reuse st.out whole.fragments, cache = found.cache, slices = st.slices, made = 0, emitMs = 0, parts = [] }

                    Nothing ->
                        emitPoolUnits ecoConfig writer before { out = st.out, cache = found.cache, slices = st.slices, made = 0, emitMs = 0, parts = [] }
                            |> Task.andThen (storePool found tail.typeCensus (List.length before))
                )
                    |> Task.andThen
                        (\pool ->
                            timeTask (\() -> writer.emit linkOut pool.out)
                                |> Task.map (\( out, linkMs ) -> ( pool, out, linkMs ))
                        )
                    |> Task.map
                        (\( pool, out, linkMs ) ->
                            let
                                linkLabel =
                                    Units.unitLabel Units.linkUnit

                                unitsDump =
                                    if String.isEmpty ecoConfig.names.unitsDump then
                                        []

                                    else
                                        (Dict.toList st.plan.buckets
                                            |> List.map (\( home, k ) -> String.join "\t" [ "module", home, String.fromInt k ])
                                        )
                                            ++ List.reverse st.dumpRows
                                            ++ List.concatMap
                                                (\u -> List.map (\op -> String.join "\t" [ Units.unitLabel u.unit, Units.opSymbol op, "shared", "-" ]) u.ops)
                                                before
                                            ++ (if bundle then
                                                    List.map (\op -> String.join "\t" [ linkLabel, Units.opSymbol op, "shared", "-" ]) tail.kernelDeclOps

                                                else
                                                    []
                                               )
                                            ++ List.map (\op -> String.join "\t" [ linkLabel, Units.opSymbol op, "link", "-" ]) tail.mainOps

                                tc =
                                    tail.typeCensus

                                ( slicesRows, sliceTimes ) =
                                    case ( pool.slices, slicesOn ecoConfig ) of
                                        ( Just ss, False ) ->
                                            ( [], [ ( "slices", ss.slicesMs ) ] )

                                        ( Just ss, True ) ->
                                            let
                                                poolRows u acc =
                                                    unitOpRows u.unit (Maybe.withDefault "" (Slices.descPoolKey ss.stamp u.unit u.ops)) (opHashesOf u.ops) acc

                                                linkHashes =
                                                    opHashesOf linkOut.ops

                                                linkKey =
                                                    Slices.contentUnitKey ss.stamp linkOut.unit (List.map Tuple.second linkHashes)
                                            in
                                            ( List.reverse (unitOpRows linkOut.unit linkKey linkHashes (List.foldl poolRows ss.rows before))
                                            , [ ( "slices", ss.slicesMs ), ( "op hashes", ss.opHashMs ) ]
                                            )

                                        ( Nothing, _ ) ->
                                            ( [], [] )

                                cacheTimes =
                                    case pool.cache of
                                        Just cache ->
                                            [ ( "cache lookup", cache.lookupMs ), ( "cache replay", cache.replayMs ), ( "cache: descriptor pool", cache.poolMs ), ( "cache write", cache.writeMs ) ]

                                        Nothing ->
                                            []

                                fragmentsInfo =
                                    if bundle then
                                        " fragments="
                                            ++ String.fromInt (List.length st.unitEmitMs + pool.made + 1)
                                            ++ " kernelDecls="
                                            ++ String.fromInt (Dict.size sharedAfter.firstDecls)
                                            ++ "/"
                                            ++ String.fromInt sharedAfter.declCopies
                                            ++ " typeDescs="
                                            ++ String.fromInt tail.typeCensus.typeKeys
                                            ++ " requeuedLambdaCopies="
                                            ++ String.fromInt sharedAfter.lambdaCopies
                                            ++ " encodeMsPerUnit(median/p90/max)="
                                            ++ String.fromInt (percentile 50 st.unitEmitMs)
                                            ++ "/"
                                            ++ String.fromInt (percentile 90 st.unitEmitMs)
                                            ++ "/"
                                            ++ String.fromInt (List.maximum st.unitEmitMs |> Maybe.withDefault 0)

                                    else
                                        ""
                            in
                            ( out
                            , { tc
                                | timings =
                                    tableTimes
                                        ++ [ ( "node generation", st.nodesMs )
                                           , ( "lambda processing", st.lambdasMs )
                                           , ( "unit sorting", st.sortMs )
                                           , ( "trailer generation", tailMs )
                                           , ( "encoding", st.emitMs + pool.emitMs + linkMs )
                                           ]
                                        ++ sliceTimes
                                        ++ cacheTimes
                                , slicesDump = slicesRows
                                , unitsLine = Units.renderSizes st.census ++ fragmentsInfo
                                , unitsDump = unitsDump
                                , cacheLine = Maybe.withDefault "" (Maybe.map renderCache pool.cache)
                                , guardLine =
                                    if guardOn ecoConfig then
                                        "lgUnits=" ++ String.fromInt st.guarded.units ++ " lgTypes=" ++ String.fromInt st.guarded.types

                                    else
                                        ""
                                , readsLine =
                                    if readGuardOn ecoConfig then
                                        "rgUnits=" ++ String.fromInt st.readGuard.units ++ " rgAsked=" ++ String.fromInt st.readGuard.asked ++ " rgRounds=" ++ String.fromInt st.readGuard.rounds

                                    else
                                        ""
                                , cacheUse = Maybe.map cacheUseOf pool.cache
                                , replayed = Maybe.withDefault 0 (Maybe.map .hits pool.cache)
                                , built = Maybe.withDefault 0 (Maybe.map .misses pool.cache)
                                , pool = Maybe.withDefault PoolNotAsked (Maybe.map .poolLookup pool.cache)
                                , facts = st.facts
                              }
                            )
                        )
            )



-- ====== THE POOL AS A WHOLE ======


{-| Tells whether the type descriptor pool is looked up as a whole before it is made. That
is so with the fragment cache on, unless the build shows something of each descriptor (the
slice dump) or picks other types to describe (`test.permutePicks`, which no key covers).
-}
poolAsked : Config.EcoConfig -> Maybe CacheState -> Bool
poolAsked ecoConfig cache =
    (cache /= Nothing) && not (slicesOn ecoConfig) && (ecoConfig.test.permutePicks == 0)


{-| What `findPool` gives: the key of the pool, `Nothing` when it was not asked for, the
record found under it, the pool if it can be used, and the cache with the lookup counted.
-}
type alias FoundPool =
    { key : Maybe String
    , record : Maybe PoolRecord
    , pool : Maybe { record : PoolRecord, fragments : List Bundle.Fragment }
    , cache : Maybe CacheState
    }


{-| Looks the whole type descriptor pool up under one key (`Slices.poolKey`), made from the
types that the units asked for, those the runtime is given (`Functions.registerRuntimeTypes`)
and the layouts. On a hit its units count as found, each as if it had been looked up by itself.

With `CacheVerify` the record is only read, for `storePool` to compare.

-}
findPool : Config.EcoConfig -> List Mono.PortRegistration -> Maybe Mono.MonoType -> Loop s -> Task Never FoundPool
findPool ecoConfig ports flagsType st =
    case ( poolAsked ecoConfig st.cache, st.cache, st.slices ) of
        ( True, Just cache, Just ss ) ->
            timeTask
                (\() ->
                    let
                        runtimeTypes : List Mono.MonoType
                        runtimeTypes =
                            Maybe.withDefault [] (Maybe.map List.singleton flagsType) ++ List.map .payloadType ports

                        key : String
                        key =
                            Slices.poolKey ss.stamp st.ctx ss.memo (List.foldl (\t acc -> Set.insert (StableNames.typeKeyPair t) acc) st.asked runtimeTypes)

                        miss : Maybe PoolRecord -> CacheState -> FoundPool
                        miss record cache1 =
                            { key = Just key, record = record, pool = Nothing, cache = Just { cache1 | poolLookup = PoolMiss } }
                    in
                    Store.readEntry cache.store Store.PoolEntry key UnitRecord.decodePool
                        |> Task.andThen
                            (\entry ->
                                case ( entry, cache.mode ) of
                                    ( Store.Found record, Config.CacheOn ) ->
                                        readPoolParts cache.store record.parts []
                                            |> Task.andThen
                                                (\read ->
                                                    case read of
                                                        Ok fragments ->
                                                            touchPool cache key record.parts
                                                                |> Task.map
                                                                    (\_ ->
                                                                        { key = Just key
                                                                        , record = Just record
                                                                        , pool = Just { record = record, fragments = fragments }
                                                                        , cache =
                                                                            Just
                                                                                { cache
                                                                                    | hits = cache.hits + List.length fragments
                                                                                    , pool = cache.pool + List.length fragments
                                                                                    , used = usedByPool key record.parts ++ cache.used
                                                                                    , poolLookup = PoolHit
                                                                                }
                                                                        }
                                                                    )

                                                        Err damaged ->
                                                            Task.succeed (miss (Just record) { cache | poolDamaged = damaged })
                                                )

                                    ( Store.Found record, _ ) ->
                                        Task.succeed (miss (Just record) cache)

                                    _ ->
                                        Task.succeed (miss Nothing cache)
                            )
                )
                |> Task.map (\( found, ms ) -> { found | cache = Maybe.map (\c -> { c | poolMs = c.poolMs + ms }) found.cache })

        _ ->
            Task.succeed { key = Nothing, record = Nothing, pool = Nothing, cache = st.cache }


{-| Reads the fragments of the pool's units. It stops at the first that cannot be used, and
then gives that one's hash if it was damaged.
-}
readPoolParts : Store.Store -> List PoolPart -> List Bundle.Fragment -> Task Never (Result (Set.Set String) (List Bundle.Fragment))
readPoolParts store parts revRead =
    case parts of
        [] ->
            Task.succeed (Ok (List.reverse revRead))

        part :: rest ->
            Store.readFragment store part.fragment
                |> Task.andThen
                    (\found ->
                        case found of
                            Store.Found bytes ->
                                readPoolParts store rest ({ unit = Units.descUnit part.bucket, bytes = bytes, hash = part.fragment } :: revRead)

                            Store.Missing ->
                                Task.succeed (Err Set.empty)

                            Store.Damaged ->
                                Task.succeed (Err (Set.singleton part.fragment))
                    )


{-| Sets the times of the files that a found pool stands for, as `lookupUnit` does for a
unit. The records of the single units are among them: a build that does not find the whole
pool needs them.
-}
touchPool : CacheState -> String -> List PoolPart -> Task Never ()
touchPool cache key parts =
    (if Set.member key cache.named.entries then
        Task.succeed ()

     else
        Store.touchEntry cache.store Store.PoolEntry key
    )
        |> Task.andThen (\_ -> Utils.listTraverse_ (\part -> touchUnnamed cache.store cache.named Store.UnitEntry part.key part.fragment) parts)


{-| Returns what the manifest names for the pool (`CacheState.used`): its own record,
beside a fragment that is named anyway, and the record and fragment of each of its units.
-}
usedByPool : String -> List PoolPart -> List ( String, String )
usedByPool key parts =
    case parts of
        [] ->
            []

        first :: _ ->
            ( key, first.fragment ) :: List.map (\part -> ( part.key, part.fragment )) parts


{-| Keeps the units just emitted under the key of the whole pool, unless the record found
there says the same. `count` is how many units the pool has. If one of them has no key or
no fragment, or there is none, nothing is kept.

A record found under the key must be the one this build makes, or the compile crashes. With
`CacheVerify` one just written is read back.

-}
storePool : FoundPool -> TypeCensus -> Int -> PoolState s -> Task Never (PoolState s)
storePool found census count st =
    let
        record : PoolRecord
        record =
            { parts = List.reverse st.parts, types = census.typeKeys, collisions = census.typeKeyCollisions }
    in
    case ( found.key, st.cache, count > 0 && List.length record.parts == count ) of
        ( Just key, Just cache, True ) ->
            if not cache.write then
                Task.succeed st

            else if found.record == Just record then
                Task.succeed { st | cache = Just { cache | used = usedByPool key record.parts ++ cache.used } }

            else if found.record /= Nothing then
                crash
                    ("fragment cache: the type descriptors have two results under the key "
                        ++ key
                        ++ ", in "
                        ++ cache.store.dir
                        ++ ". They are made from something that Slices.poolKey does not cover (CGEN_123)"
                    )

            else
                timeTask
                    (\() ->
                        Store.writeEntry cache.store Store.PoolEntry key (UnitRecord.encodePool record)
                            |> Task.andThen
                                (\ok ->
                                    if ok && cache.mode == Config.CacheVerify then
                                        Store.readEntry cache.store Store.PoolEntry key UnitRecord.decodePool
                                            |> Task.map (\again -> ( ok, again == Store.Found record ))

                                    else
                                        Task.succeed ( ok, True )
                                )
                    )
                    |> Task.map
                        (\( ( ok, readBack ), ms ) ->
                            { st
                                | cache =
                                    Just
                                        { cache
                                            | poolWritten = ok
                                            , writeMs = cache.writeMs + ms
                                            , unread =
                                                if readBack then
                                                    cache.unread

                                                else
                                                    cache.unread + 1
                                            , used =
                                                if ok then
                                                    usedByPool key record.parts ++ cache.used

                                                else
                                                    cache.used
                                        }
                            }
                        )

        _ ->
            Task.succeed st



-- ====== THE POOL, UNIT BY UNIT ======


{-| What `emitPoolUnits` passes from one unit to the next: the writer's state `out`, the
cache and the slice state as in `Loop`, how many units were encoded (`made`), and the time
that took. `parts` has the units that have a key and a fragment, newest first.
-}
type alias PoolState s =
    { out : s
    , cache : Maybe CacheState
    , slices : Maybe SliceState
    , made : Int
    , emitMs : Int
    , parts : List PoolPart
    }


{-| Emits the units before the link unit, one after the other. With the fragment cache
on, these are the units of the type descriptor pool, and each goes through the same steps
as a unit of specs: it is looked up under its key (`Slices.descPoolKey`), and then taken
from the cache, or encoded and written to it. Without a cache each is encoded.

The time of making a key counts as time spent on slices.

-}
emitPoolUnits : Config.EcoConfig -> Writer s -> List UnitOut -> PoolState s -> Task Never (PoolState s)
emitPoolUnits ecoConfig writer units st =
    case units of
        [] ->
            Task.succeed st

        u :: rest ->
            poolKeyStep st.cache st.slices u
                |> Task.andThen
                    (\( slices, maybeKey ) ->
                        cacheLookupStep st.cache u.unit maybeKey
                            |> Task.andThen
                                (\( cache, maybeLookup ) ->
                                    let
                                        counted : Maybe CacheState
                                        counted =
                                            if Maybe.map .state maybeLookup == Just "hit" then
                                                Maybe.map (\c -> { c | pool = c.pool + 1 }) cache

                                            else
                                                cache

                                        st1 : PoolState s
                                        st1 =
                                            { st | cache = counted, slices = noteLookup ecoConfig u.unit maybeLookup slices }

                                        ( _, _, bucket ) =
                                            u.unit

                                        withPart : String -> List PoolPart
                                        withPart fragment =
                                            case maybeKey of
                                                Just key ->
                                                    { bucket = bucket, key = key, fragment = fragment } :: st.parts

                                                Nothing ->
                                                    st.parts
                                    in
                                    case reusable counted maybeLookup of
                                        Just ( record, bytes ) ->
                                            Task.succeed { st1 | out = writer.reuse { unit = u.unit, bytes = bytes, hash = record.fragment } st1.out, parts = withPart record.fragment }

                                        Nothing ->
                                            timeTask (\() -> writer.emit u st1.out)
                                                |> Task.andThen
                                                    (\( out, ms ) ->
                                                        writer.last out
                                                            |> Maybe.map (\fragment -> ( poolRecordOf u fragment, fragment ))
                                                            |> cacheStoreStep counted u.unit maybeKey maybeLookup
                                                            |> Task.map
                                                                (\stored ->
                                                                    { st1
                                                                        | out = out
                                                                        , cache = stored
                                                                        , made = st1.made + 1
                                                                        , emitMs = st1.emitMs + ms
                                                                        , parts = Maybe.withDefault st1.parts (Maybe.map (.hash >> withPart) (writer.last out))
                                                                    }
                                                                )
                                                    )
                                )
                    )
                |> Task.andThen (emitPoolUnits ecoConfig writer rest)


{-| Returns the key of a unit of the type descriptor pool when the cache is on, with the
slice state, to which the time of making the key is added.
-}
poolKeyStep : Maybe CacheState -> Maybe SliceState -> UnitOut -> Task Never ( Maybe SliceState, Maybe String )
poolKeyStep maybeCache maybeState u =
    case ( maybeCache, maybeState ) of
        ( Just _, Just ss ) ->
            timeTask (\() -> Task.succeed (Slices.descPoolKey ss.stamp u.unit u.ops))
                |> Task.map (\( maybeKey, ms ) -> ( Just { ss | slicesMs = ss.slicesMs + ms }, maybeKey ))

        _ ->
            Task.succeed ( maybeState, Nothing )


{-| Returns the record that the cache keeps of a unit of the type descriptor pool. The
rest of the build needs nothing from such a unit, so the record holds no symbols and no
types.
-}
poolRecordOf : UnitOut -> Bundle.Fragment -> UnitRecord
poolRecordOf u fragment =
    { unit = Units.unitLabel u.unit
    , fragment = fragment.hash
    , specs = 0
    , ops = List.length u.ops
    , symbols = []
    , lambdas = []
    , decls = []
    , managers = []
    , types = UnitRecord.noTypes
    }


{-| Returns the units of the type descriptor pool (`Units.typeDescUnit`) that hold
any of the descriptors `descOps`, in unit order, each with its descriptors by
symbol.
-}
descPoolUnits : List MlirOp -> List UnitOut
descPoolUnits descOps =
    List.foldl
        (\op acc ->
            let
                ( _, _, bucket ) =
                    Units.typeDescUnit (Units.opSymbol op)
            in
            Dict.update bucket (\ops -> Just (op :: Maybe.withDefault [] ops)) acc
        )
        Dict.empty
        descOps
        |> Dict.toList
        |> List.map
            (\( bucket, revOps ) ->
                let
                    ops =
                        Units.sortOps revOps
                in
                { unit = Units.descUnit bucket, ops = ops, fresh = ops }
            )


{-| Returns about the `p`-th percentile of `xs`: the element at index `p * n / 100`,
rounded down, of the `n` elements in order, or the last one if that is past the end.
Returns 0 for an empty list.
-}
percentile : Int -> List Int -> Int
percentile p xs =
    let
        sorted =
            List.sort xs

        n =
            List.length sorted
    in
    if n == 0 then
        0

    else
        List.drop (min (n - 1) ((p * n) // 100)) sorted |> List.head |> Maybe.withDefault 0


{-| Returns the census of the constant thunks of this graph (`Compiler.GenerateMlir.ConstThunksRun.report`), computed from what
code generation decides them from.
-}
constThunkReport : Config.EcoConfig -> Mono.MonoGraph -> String
constThunkReport ecoConfig ((Mono.MonoGraph { nodes }) as monoGraph) =
    let
        facts =
            TablesRun.collect (Reads.loadedOf monoGraph) ecoConfig monoGraph
    in
    ConstThunksRun.report ecoConfig.constThunks (Tuple.second (TablesRun.thunks monoGraph facts)) nodes


{-| Returns the constructor census table of the program as `CtorCensus.render`
writes it, for the file named by `repr.census`.
-}
ctorCensusText : Config.EcoConfig -> Mono.MonoGraph -> String
ctorCensusText ecoConfig monoGraph =
    CtorCensus.render (ctorCensusTable ecoConfig monoGraph)


{-| Returns the census of the program's `Hash.hashed` call sites and `$hashed` workers
(`Compiler.GenerateMlir.HashedSpineRun.census`), for the `hashedCensus` report.
-}
hashedCensusReport : Config.EcoConfig -> Mono.MonoGraph -> String
hashedCensusReport ecoConfig ((Mono.MonoGraph { nodes }) as monoGraph) =
    let
        facts =
            TablesRun.collect (Reads.loadedOf monoGraph) ecoConfig monoGraph

        constructors =
            TablesRun.constructors facts
    in
    HashedSpineRun.census nodes constructors (TablesRun.hashed ecoConfig constructors facts)
