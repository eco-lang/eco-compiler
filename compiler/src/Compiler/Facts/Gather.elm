module Compiler.Facts.Gather exposing
    ( Gathered, Forms, Mentions, UnitFacts, UnitMade, source, sourceBeside, withCopied, keepOnly, stampsOf, withChosen, inlined, optimized, emitted, withUnit, withLayouts
    , formsOf, homeTypesOf, timed, sizes
    )

{-| Collects, while a build runs, what it keeps of each specialization for the next build
(`Compiler.Facts.Rows`). Each function here takes the program as it is at one step and adds the rows of that step.
The rows are written at once, so that no node of an earlier step is held.

The rows of all steps share one table of types, members and strings. It is only for this build;
`Compiler.Facts.Parts` gives each part of the program a table of its own.

@docs Gathered, Forms, Mentions, UnitFacts, UnitMade, source, sourceBeside, withCopied, keepOnly, stampsOf, withChosen, inlined, optimized, emitted, withUnit, withLayouts
@docs formsOf, homeTypesOf, timed, sizes

-}

import Array exposing (Array)
import Bytes
import Compiler.Config as Config
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.Decisions as Decisions
import Compiler.Facts.Parts exposing (Name)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Types as Types
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.MonoOpt.WrapCallables as WrapCallables
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Data.BitSet as BitSet exposing (BitSet)
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Set exposing (Set)
import Task exposing (Task)
import Time


{-| What has been collected so far. The arrays are by SpecId, and shorter than the registry when
specializations were added after their step.

  - `source`, `inline`, `optimize`, `closures` and `emit` are the rows of the four steps, as items of `tables`.
  - `adds`, `graph` and `chain` are the rows that are read again for the whole program in each build. A row of `adds` is a
    `SourceRow` with only those uses that are of another type than what they use, and there is one for what they use.
  - `lambdaModules` are the modules of the specializations made for a lambda alone, where that is not the module of the lambda.
  - `hashes`, `origins` and `blocked` are what the monomorphizer said of the lambda-set members, and
    `forms` is what was chosen for the types.
  - `mentions` is what the node of the monomorphizer names.
  - `refs` are the specializations that the final node refers to.
  - `copies` has for each specialization those whose body the inliner copied into it.
  - `closureSymbols` has the symbol of each closure of the final program by its number.
  - `plan` says which specializations are in which output unit, and `made` and `units` have what is known of each unit,
    before and after the types in it are in the table.
  - `given` is the number of specializations that the monomorphizer made. Those from there on were made later.
  - `declared` are the constructors as the monomorphizer has them, and `customs` what was chosen for the types (`Compiler.Facts.Types`).
  - `roots` are the specializations that the program starts from, and `called` those that a node keeps in the program through the lambdas it calls.
  - `loops` are the specializations in a cycle of calls when the inliner runs.
  - `stamped` are the specializations that a node of the final program calls through a function value, by the stamps of its calls. They are no references of
    the node (`Compiler.IR.Mono.Traverse.specEdgesOfNode`). The wrapper of a kernel function is named only there.
  - `values` are the types of the function values in a node that global optimization may find a specialization for (`valueTypes`).
  - `holds` has for each specialization the members of lambda sets that its row of closures says something of, each once.
  - `shows` is what global optimization sees of the number of parameters, and `arities` has the number in the final program. `decided` is what code
    generation decided with the help of others.
  - `times` are the milliseconds that each step took, the last first (`timed`).

-}
type alias Gathered =
    { tables : Codec.Tables
    , source : Array (Maybe Codec.Item)
    , given : Int
    , declared : Mono.LayoutMap (List Mono.CtorShape)
    , customs : Types.Customs
    , roots : List Mono.SpecId
    , called : Array (List Mono.SpecId)
    , loops : BitSet
    , stamped : Array (List Mono.SpecId)
    , arities : Array (Maybe Int)
    , shows : Array (Maybe (Result String Int))
    , holds : Array (List Int)
    , values : Array (List Int)
    , decided : Array (Maybe Codec.Item)
    , inline : Array (Maybe Codec.Item)
    , optimize : Array (Maybe Codec.Item)
    , closures : Array (Maybe Codec.Item)
    , emit : Array (Maybe Codec.Item)
    , adds : Array (Maybe Codec.Item)
    , graph : Array (Maybe Codec.Item)
    , chain : Array (Maybe Codec.Item)
    , homeTypes : Dict Mono.SpecId Name
    , hashes : Dict Int Int
    , registry : Mono.SpecializationRegistry
    , origins : Dict Int Mono.MemberOrigin
    , blocked : Dict Int ()
    , lambdaModules : Dict Int ModuleName.Canonical
    , forms : Forms
    , mentions : Array (Maybe Mentions)
    , inlineRefs : Array (Maybe (List Mono.SpecId))
    , refs : Array (Maybe (List Mono.SpecId))
    , copies : Dict Mono.SpecId (List Mono.SpecId)
    , closureSymbols : Dict Int String
    , plan : Units.Plan
    , made : List ( Units.UnitId, UnitMade )
    , units : List ( Units.UnitId, UnitFacts )
    , times : List ( String, Int )
    }


{-| What is known of an output unit when its slices are made: its key in the fragment cache, the symbol and the hash
of the slice of each of its specializations, the specializations of which the slices have something (`Slices.UnitSlices`), and the hashes of the layouts that are in a slice, each with the row of the type.
-}
type alias UnitFacts =
    { key : String
    , slices : List ( String, String )
    , reached : List Mono.SpecId
    , layouts : List ( String, Int )
    }


{-| What code generation hands over of a unit: `UnitFacts` with the types themselves, each with the hash of its layout.
-}
type alias UnitMade =
    { key : String
    , slices : List ( String, String )
    , reached : List Mono.SpecId
    , layouts : List ( Mono.MonoType, String )
    }


{-| The types that did not get the ordinary representation, as rows of the table, and what was chosen for each.
-}
type alias Forms =
    { erased : List ( Int, String )
    , nullable : List ( Int, String )
    , tagged : List ( Int, String )
    }


{-| What a node names: the specializations, the types as rows of the table, and
of these the ones on the paths of its `case` trees.
-}
type alias Mentions =
    { refs : List Mono.SpecId
    , types : Set Int
    , tested : Set Int
    }


{-| Runs a step of the collection and adds the time it took under the name `label`.
-}
timed : String -> (() -> Gathered) -> Task Never Gathered
timed label step =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed (step ())
                    |> Task.andThen
                        (\done ->
                            Time.now
                                |> Task.map (\t1 -> { done | times = ( label, Time.posixToMillis t1 - Time.posixToMillis t0 ) :: done.times })
                        )
            )


{-| Encodes a row for each entry that `write` has one for.
-}
encodeAll : (Mono.SpecId -> a -> Maybe (Codec.Acc -> Codec.Acc)) -> Array (Maybe a) -> Codec.Tables -> ( Array (Maybe Codec.Item), Codec.Tables )
encodeAll write entries tables =
    let
        step : Maybe a -> ( Mono.SpecId, Array (Maybe Codec.Item), Codec.Tables ) -> ( Mono.SpecId, Array (Maybe Codec.Item), Codec.Tables )
        step maybeEntry ( specId, items, t ) =
            case Maybe.andThen (write specId) maybeEntry of
                Just encoder ->
                    case Codec.encodeWith encoder t of
                        ( item, t1 ) ->
                            ( specId + 1, Array.push (Just item) items, t1 )

                Nothing ->
                    ( specId + 1, Array.push Nothing items, t )
    in
    case Array.foldl step ( 0, Array.empty, tables ) entries of
        ( _, items, t ) ->
            ( items, t )


{-| Starts the collection with the graph as the monomorphizer returned it, with its lambda facts complete
(`Compiler.Monomorphize.LambdaFacts.markComplete`).
-}
source : Mono.MonoGraph -> Gathered
source ((Mono.MonoGraph g) as graph) =
    sourceFrom (Array.length g.nodes) (Array.map (Maybe.map RepresentationChoice.factsOfNode) g.nodes) (\_ -> True) graph


{-| Starts the collection as `source` does, for a graph that has the nodes of a part of the program. `given` is the number of specializations that the
monomorphizer made. `facts` has what the choice of the representations takes from each specialization of the whole program, by SpecId: from the nodes of the
build's own (`isOwn`), and from the rows of an earlier build for the others. These must be the whole rows, which have the type of the node and every use: a
use by one of the build's own is compared with the type of what it uses. Only the build's own get rows.
-}
sourceBeside : { given : Int, facts : Array (Maybe RepresentationChoice.Facts), isOwn : Mono.SpecId -> Bool } -> Mono.MonoGraph -> Gathered
sourceBeside { given, facts, isOwn } graph =
    sourceFrom given facts isOwn graph


{-| Does what `source` does, given the facts of all specializations and which of them get rows.
-}
sourceFrom : Int -> Array (Maybe RepresentationChoice.Facts) -> (Mono.SpecId -> Bool) -> Mono.MonoGraph -> Gathered
sourceFrom given facts isOwn (Mono.MonoGraph g) =
    let
        ownOnly : Mono.SpecId -> Maybe a -> Maybe a
        ownOnly specId row =
            if isOwn specId then
                row

            else
                Nothing

        differs : ( Mono.SpecId, Mono.MonoType ) -> Bool
        differs ( specId, tipe ) =
            case Array.get specId facts |> Maybe.andThen identity of
                Just callee ->
                    not (Mono.eqKeyLayout tipe (Tuple.first callee.meets.nodeType))

                Nothing ->
                    True

        -- A use of another type is compared with the type of what it uses, so that one has a row too.
        compared : Set Mono.SpecId
        compared =
            Array.foldl
                (\maybeOwn acc ->
                    case maybeOwn of
                        Just own ->
                            List.foldl
                                (\use used ->
                                    if differs use then
                                        Set.insert (Tuple.first use) used

                                    else
                                        used
                                )
                                acc
                                own.meets.uses

                        Nothing ->
                            acc
                )
                Set.empty
                facts

        ctx : Codec.Ctx
        ctx =
            Rows.context g.lssMemberHashes g.registry

        disabled : Engine.MonoKeys
        disabled =
            Engine.disabledMonoKeys

        ( rows, tables ) =
            encodeAll
                (\specId own -> ownOnly specId (Just (Rows.sourceE ctx { meets = own.meets, ctor = own.ctor, homeType = Dict.get specId g.lambdaFacts.homeTypes })))
                facts
                (Codec.emptyTables { disabled | holders = g.registry.lambdaPlaces })

        ( adds, tables0 ) =
            encodeAll
                (\specId own ->
                    ownOnly specId <|
                        let
                            meets : RepresentationMeets.NodeFacts
                            meets =
                                own.meets

                            uses : List ( Mono.SpecId, Mono.MonoType )
                            uses =
                                List.filter differs meets.uses
                        in
                        if List.isEmpty uses && List.isEmpty meets.meets && own.ctor == Nothing && Tuple.second meets.nodeType == RepresentationMeets.ViaOther && not (Set.member specId compared) then
                            Nothing

                        else
                            Just (Rows.sourceE ctx { meets = { meets | uses = uses }, ctor = own.ctor, homeType = Nothing })
                )
                facts
                tables

        ( mentions, tables1 ) =
            Array.foldl
                (\maybeNode ( acc, t ) ->
                    case ownOnly (Array.length acc) maybeNode of
                        Just node ->
                            case mentionsOf ctx node t of
                                ( m, t1 ) ->
                                    ( Array.push (Just m) acc, t1 )

                        Nothing ->
                            ( Array.push Nothing acc, t )
                )
                ( Array.empty, tables0 )
                g.nodes
    in
    { tables = tables1
    , source = rows
    , given = given
    , declared = g.ctorShapes
    , customs = { early = [], late = [] }
    , roots = []
    , called = Array.empty
    , loops = BitSet.empty
    , stamped = Array.empty
    , arities = Array.empty
    , shows = Array.empty
    , holds = Array.empty
    , values = Array.empty
    , decided = Array.empty
    , inline = Array.empty
    , optimize = Array.empty
    , closures = Array.empty
    , emit = Array.empty
    , adds = adds
    , graph = Array.empty
    , chain = Array.empty
    , homeTypes = homeTypesOf (Mono.MonoGraph g)
    , hashes = g.lssMemberHashes
    , registry = g.registry
    , origins = g.lssMemberOrigins
    , blocked = g.lssBlockedMembers
    , lambdaModules = g.lambdaFacts.unitModules
    , forms = { erased = [], nullable = [], tagged = [] }
    , mentions = mentions
    , inlineRefs = Array.empty
    , refs = Array.empty
    , copies = Dict.empty
    , closureSymbols = Dict.empty
    , plan = { units = [], unitOf = Dict.empty, buckets = Dict.empty }
    , made = []
    , units = []
    , times = []
    }


{-| Adds what the inliner copied from specializations whose nodes the graph of the build has not. This is for a build that has the nodes of a part of the program
and runs after `inlined`.

A part names what the bodies in it mention, also those that were copied into the copied ones in an earlier build. `copies` has these for a specialization that
is not the build's own, `nodeOf` the node of the monomorphizer for any specialization, and `isOwn` says which are the build's own. Returns the specializations
whose copies are not known with the rest: for these `copies` returns `Nothing`.

-}
withCopied : { copies : Mono.SpecId -> Maybe (List Mono.SpecId), nodeOf : Mono.SpecId -> Maybe Mono.MonoNode, isOwn : Mono.SpecId -> Bool } -> Gathered -> ( List Mono.SpecId, Gathered )
withCopied { copies, nodeOf, isOwn } gathered =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes gathered.registry

        -- Every specialization that was copied into one of the build's own, at any depth, with the copies of those that are not its own.
        visit : Mono.SpecId -> { seen : Set Mono.SpecId, unknown : List Mono.SpecId, added : Dict Mono.SpecId (List Mono.SpecId) } -> { seen : Set Mono.SpecId, unknown : List Mono.SpecId, added : Dict Mono.SpecId (List Mono.SpecId) }
        visit specId acc =
            if Set.member specId acc.seen then
                acc

            else
                let
                    seen : Set Mono.SpecId
                    seen =
                        Set.insert specId acc.seen
                in
                if isOwn specId then
                    List.foldl visit { acc | seen = seen } (Maybe.withDefault [] (Dict.get specId gathered.copies))

                else
                    case copies specId of
                        Just [] ->
                            { acc | seen = seen }

                        Just more ->
                            List.foldl visit { acc | seen = seen, added = Dict.insert specId more acc.added } more

                        Nothing ->
                            { acc | seen = seen, unknown = specId :: acc.unknown }

        found : { seen : Set Mono.SpecId, unknown : List Mono.SpecId, added : Dict Mono.SpecId (List Mono.SpecId) }
        found =
            Dict.foldl
                (\into from acc ->
                    if isOwn into then
                        List.foldl visit acc from

                    else
                        acc
                )
                { seen = Set.empty, unknown = [], added = Dict.empty }
                gathered.copies

        hasMentions : Mono.SpecId -> Bool
        hasMentions specId =
            case Array.get specId gathered.mentions of
                Just (Just _) ->
                    True

                _ ->
                    False

        ( mentions, tables ) =
            Set.foldl
                (\specId ( acc, t ) ->
                    if hasMentions specId || specId >= Array.length acc then
                        ( acc, t )

                    else
                        case nodeOf specId of
                            Just node ->
                                case mentionsOf ctx node t of
                                    ( m, t1 ) ->
                                        ( Array.set specId (Just m) acc, t1 )

                            Nothing ->
                                ( acc, t )
                )
                ( gathered.mentions, gathered.tables )
                found.seen
    in
    ( found.unknown
    , { gathered
        | mentions = mentions
        , tables = tables
        , copies = Dict.union (Dict.filter (\into _ -> isOwn into) gathered.copies) found.added
      }
    )


{-| Drops the rows of the specializations that are not the build's own. This is for a build that has the nodes of a part of the program: a node that is
loaded for what a step makes of it for others gets rows too, and they are not to be kept.
-}
keepOnly : (Mono.SpecId -> Bool) -> Gathered -> Gathered
keepOnly isOwn gathered =
    let
        own : Array (Maybe a) -> Array (Maybe a)
        own =
            Array.indexedMap
                (\specId row ->
                    if isOwn specId then
                        row

                    else
                        Nothing
                )
    in
    { gathered
        | source = own gathered.source
        , adds = own gathered.adds
        , inline = own gathered.inline
        , graph = own gathered.graph
        , optimize = own gathered.optimize
        , closures = own gathered.closures
        , emit = own gathered.emit
        , chain = own gathered.chain
        , decided = own gathered.decided
    }


{-| Returns a hash of the home type of each specialization that has one.
-}
homeTypesOf : Mono.MonoGraph -> Dict Mono.SpecId Name
homeTypesOf (Mono.MonoGraph g) =
    Dict.map
        (\specId homeType -> StableHash.finishW (Rows.homeTypeHash homeType (StableHash.stringW (StableNames.symbolOf g.registry specId) StableHash.initW)))
        g.lambdaFacts.homeTypes


{-| Returns what a node names, and the tables with its types.
-}
mentionsOf : Codec.Ctx -> Mono.MonoNode -> Codec.Tables -> ( Mentions, Codec.Tables )
mentionsOf ctx node tables =
    let
        add : Mono.MonoType -> { types : Set Int, t : Codec.Tables } -> ( Maybe Mono.MonoType, { types : Set Int, t : Codec.Tables } )
        add tipe st =
            case Codec.filingRow ctx tipe st.t of
                ( i, t ) ->
                    ( Nothing
                    , { types =
                            if i < 6 || Set.member i st.types then
                                st.types

                            else
                                Set.insert i st.types
                      , t = t
                      }
                    )

        ( _, found ) =
            Traverse.mapNodeTypesMaybe add { types = Set.empty, t = tables } node

        ( _, tested ) =
            List.foldl (\tipe ( _, st ) -> add tipe st) ( Nothing, { types = Set.empty, t = found.t } ) (testedTypes node)
    in
    ( { refs = Traverse.specEdgesOfNode node, types = found.types, tested = tested.types }, tested.t )


{-| Returns the specializations that the stamps of a node name, given the one of the node itself.
-}
stampsOf : Maybe Mono.CallbackStamp -> Mono.MonoNode -> List Mono.SpecId
stampsOf own node =
    let
        named : Mono.CallbackStamp -> List Mono.SpecId
        named stamp =
            case stamp of
                Mono.CallbackLambda _ home _ ->
                    maybeList home

                Mono.CallbackSpec specId ->
                    [ specId ]

                Mono.CallbackPap specId _ ->
                    [ specId ]

        maybeList : Maybe a -> List a
        maybeList =
            Maybe.map List.singleton >> Maybe.withDefault []

        ofExpr : List Mono.SpecId -> Mono.MonoExpr -> List Mono.SpecId
        ofExpr acc expr =
            case expr of
                Mono.MonoCall _ _ _ _ info ->
                    maybeList info.fastEvaluatorSpec ++ List.concatMap named (maybeList info.callbackStamp) ++ acc

                _ ->
                    acc

        ofBody : Mono.MonoExpr -> List Mono.SpecId
        ofBody =
            Traverse.foldExprAccFirst ofExpr (List.concatMap named (maybeList own))
    in
    case node of
        Mono.MonoDefine body _ ->
            ofBody body

        Mono.MonoTailFunc _ body _ ->
            ofBody body

        Mono.MonoPortIncoming body _ ->
            ofBody body

        Mono.MonoPortOutgoing body _ ->
            ofBody body

        _ ->
            List.concatMap named (maybeList own)


{-| Returns the types on the paths of the `case` trees of a node.
-}
testedTypes : Mono.MonoNode -> List Mono.MonoType
testedTypes node =
    let
        ofExpr : List Mono.MonoType -> Mono.MonoExpr -> List Mono.MonoType
        ofExpr acc expr =
            case expr of
                Mono.MonoCase _ _ decider _ _ ->
                    ofDecider decider acc

                _ ->
                    acc

        ofDecider : Mono.Decider Mono.MonoChoice -> List Mono.MonoType -> List Mono.MonoType
        ofDecider decider acc =
            case decider of
                Mono.Leaf _ ->
                    acc

                Mono.Chain tests yes no ->
                    neFold (\( path, _ ) -> ofPath path) acc tests |> ofDecider yes |> ofDecider no

                Mono.FanOut path edges other ->
                    neFold (\( _, d ) -> ofDecider d) (ofPath path acc) edges |> ofDecider other

        ofPath : Mono.MonoDtPath -> List Mono.MonoType -> List Mono.MonoType
        ofPath path acc =
            case path of
                Mono.DtRoot _ t ->
                    t :: acc

                Mono.DtIndex _ _ t rest ->
                    ofPath rest (t :: acc)

                Mono.DtUnbox t rest ->
                    ofPath rest (t :: acc)

        neFold f acc (NE.Nonempty first rest) =
            List.foldl f (f first acc) rest
    in
    case bodyOf node of
        Just expr ->
            Traverse.foldExprAccFirst ofExpr [] expr

        Nothing ->
            []


bodyOf : Mono.MonoNode -> Maybe Mono.MonoExpr
bodyOf node =
    case node of
        Mono.MonoDefine expr _ ->
            Just expr

        Mono.MonoTailFunc _ expr _ ->
            Just expr

        Mono.MonoPortIncoming expr _ ->
            Just expr

        Mono.MonoPortOutgoing expr _ ->
            Just expr

        _ ->
            Nothing


{-| Adds what was chosen for the custom types, from a graph after the choice of the representations (`Compiler.Pipeline.Steps.representation`), for a
build that needs it before the inliner has run. `inlined` adds the same.
-}
withChosen : Mono.MonoGraph -> Gathered -> Gathered
withChosen (Mono.MonoGraph g) gathered =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes g.registry

        ( forms, tables1 ) =
            formsOf ctx g.repr gathered.tables

        ( customs, tables2 ) =
            Types.customsOf ctx
                { declared = gathered.declared, erased = g.repr.erasedKeys, nullable = g.repr.nullable, tagged = g.repr.tagged, shapes = g.ctorShapes }
                tables1
    in
    { gathered | tables = tables2, customs = customs, forms = forms }


{-| Adds the rows of the inliner. `before` is the graph that the inliner reads, in which the specializations from `given` on were
made for lambdas (`Compiler.MonoOpt.LambdaHomeRun.settle`), `copies` the pairs of
`InlineSimplify.Metrics`, and `after` the graph after the known `case`s were folded. `loops` are the specializations in a cycle of calls, when
`before` has not the calls of the whole program to find them from.
-}
inlined : Config.InlineConfig -> { before : Mono.MonoGraph, given : Int, after : Mono.MonoGraph, copies : Dict ( Int, Int ) (), loops : Maybe BitSet } -> Gathered -> Gathered
inlined config { before, given, after, copies, loops } gathered =
    let
        (Mono.MonoGraph g) =
            before

        (Mono.MonoGraph done) =
            after

        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes g.registry

        keys : LambdaHome.Keys
        keys =
            LambdaHomeRun.keysOf (Reads.tablesOf before) before

        rowOf : Mono.SpecId -> Mono.MonoNode -> Rows.InlineRow
        rowOf specId node =
            { summary = InlineSimplify.summaryOf config specId node
            , constructor = KnownCtorCase.knownCtorOf node
            }

        graphOf : Mono.SpecId -> Mono.MonoNode -> Rows.GraphRow
        graphOf specId node =
            { lambdas =
                if specId < given then
                    Reads.everythingLoaded (LambdaHome.heldBy keys specId node)
                        |> List.map (\held -> { member = held.member, complete = Set.member held.member g.lambdaFacts.complete, verdict = held.verdict })

                else
                    []
            , calls = Array.get specId g.callEdges |> Maybe.andThen identity |> Maybe.map (Set.fromList >> Set.toList)
            }

        ( rows, tables ) =
            encodeAll (\specId node -> Just (Rows.inlineE ctx (rowOf specId node))) g.nodes gathered.tables

        ( graphRows, tables1 ) =
            encodeAll (\specId node -> Just (Rows.graphE ctx (graphOf specId node))) g.nodes tables

        ( forms, tables2 ) =
            formsOf ctx g.repr tables1

        ( customs, tables3 ) =
            Types.customsOf ctx
                { declared = gathered.declared, erased = g.repr.erasedKeys, nullable = g.repr.nullable, tagged = g.repr.tagged, shapes = g.ctorShapes }
                tables2

        inlineRefs : Array (Maybe (List Mono.SpecId))
        inlineRefs =
            Traverse.collectSpecEdges done.nodes

        calledBy : Mono.SpecId -> List Mono.SpecId
        calledBy =
            AbiCloningRun.calledHomes after

        (Mono.StaticMain main) =
            done.main
    in
    { gathered
        | tables = tables3
        , declared = Mono.layoutMapEmpty
        , customs = customs
        , roots = main :: Maybe.withDefault [] (Maybe.map List.singleton done.flagsDecoder)
        , called = Array.initialize (Array.length done.nodes) calledBy
        , loops =
            case loops of
                Just found ->
                    found

                Nothing ->
                    InlineRun.recursiveSpecs g.nodes g.callEdges
        , registry = g.registry
        , inline = rows
        , graph = graphRows
        , forms = forms
        , inlineRefs = inlineRefs
        , copies = Dict.foldr (\( into, from ) () acc -> Dict.update into (\old -> Just (from :: Maybe.withDefault [] old)) acc) Dict.empty copies
    }


{-| Adds the rows of global optimization, given the graph before it, that before the calls are stamped
and that after.
-}
optimized : { given : Mono.MonoGraph, before : Mono.MonoGraph, stamped : Mono.MonoGraph } -> Gathered -> Gathered
optimized { given, before, stamped } gathered =
    let
        (Mono.MonoGraph g0) =
            given

        (Mono.MonoGraph g) =
            before

        (Mono.MonoGraph s) =
            stamped

        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes s.registry

        tablesOfNode : { homes : Reads.MemberTable Mono.SpecId, names : Instances.Names }
        tablesOfNode =
            { homes = Reads.membersFromAll (Reads.tablesOf before) "homes" g.memberHomes, names = AbiCloningRun.namesOf (Reads.loadedOf before) before }

        nodeAt : Mono.SpecId -> Array (Maybe Mono.MonoNode) -> Maybe Mono.MonoNode
        nodeAt specId nodes =
            Array.get specId nodes |> Maybe.andThen identity

        rowOf : Mono.SpecId -> Mono.MonoNode -> Rows.OptimizeRow
        rowOf specId after =
            { split = Maybe.withDefault False (Maybe.map WrapCallables.isSplit (nodeAt specId g0.nodes))
            , signature = Maybe.andThen AbiCloning.signatureOf (nodeAt specId g.nodes)
            , own = MemberArity.nodeArity after
            , callee = CallStaging.calleeOf after
            }

        closuresOf : Mono.SpecId -> Mono.MonoNode -> Maybe Rows.ClosuresRow
        closuresOf specId after =
            let
                -- A specialization that the stamping made was not there before it.
                instances : Instances.Facts
                instances =
                    nodeAt specId g.nodes
                        |> Maybe.map (Instances.factsOfNode tablesOfNode specId >> Reads.everythingLoaded)
                        |> Maybe.withDefault { homed = [], copies = [], adopted = [] }

                closures : List ( Int, Int )
                closures =
                    (MemberArity.factsOfNode after).closures

                stamp : Maybe Mono.CallbackStamp
                stamp =
                    Dict.get specId s.listCallbacks
            in
            if List.isEmpty instances.homed && List.isEmpty instances.copies && List.isEmpty instances.adopted && List.isEmpty closures && stamp == Nothing then
                Nothing

            else
                Just { instances = instances, closures = closures, stamp = stamp }

        ( rows, tables ) =
            encodeAll (\specId node -> Just (Rows.optimizeE ctx (rowOf specId node))) s.nodes gathered.tables

        closureFacts : Array (Maybe Rows.ClosuresRow)
        closureFacts =
            Array.indexedMap (\specId -> Maybe.andThen (closuresOf specId)) s.nodes

        ( closureRows, tables1 ) =
            encodeAll (\_ row -> Just (Rows.closuresE ctx row)) closureFacts tables

        ( values, tables2 ) =
            Array.foldl
                (\maybeNode ( acc, t ) ->
                    Maybe.withDefault [] (Maybe.map valueTypes maybeNode)
                        |> List.foldl (\tipe ( found, t1 ) -> Codec.filingRow ctx tipe t1 |> Tuple.mapFirst (\row -> row :: found)) ( [], t )
                        |> Tuple.mapFirst (\found -> Array.push found acc)
                )
                ( Array.empty, tables1 )
                g.nodes
    in
    { gathered
        | tables = tables2
        , optimize = rows
        , values = values
        , closures = closureRows
        , shows = Array.map (Maybe.map MemberArity.nodeArity) s.nodes
        , holds = Array.map (Maybe.map Rows.membersOfClosures >> Maybe.withDefault []) closureFacts
    }


{-| Returns the types of the local variables and the parameters of a node whose lambda set has one member. A call can only be made direct to the
specialization of a global when it calls such a variable or passes it on (`AbiCloning.postSettleTarget`).
-}
valueTypes : Mono.MonoNode -> List Mono.MonoType
valueTypes node =
    let
        add : Mono.MonoType -> List Mono.MonoType -> List Mono.MonoType
        add tipe acc =
            if Mono.singletonHeadMember tipe == Nothing then
                acc

            else
                tipe :: acc

        ofExpr : List Mono.MonoType -> Mono.MonoExpr -> List Mono.MonoType
        ofExpr acc expr =
            case expr of
                Mono.MonoVarLocal _ tipe ->
                    add tipe acc

                _ ->
                    acc
    in
    List.foldl (\expr acc -> Traverse.foldExprAccFirst ofExpr acc expr)
        (List.foldl add [] (Maybe.withDefault [] (Maybe.map Tuple.first (AbiCloning.signatureOf node))))
        (AbiCloning.nodeExprs node)


{-| Adds the rows of code generation, given the final graph, the facts of its nodes, the symbols of its closures, the plan
of the output units and the tables with what was decided.
-}
emitted : Mono.MonoGraph -> { facts : Array (Maybe SpecFacts.Facts), symbols : Dict Int String, plan : Units.Plan, tables : Decisions.Tables } -> Gathered -> Gathered
emitted (Mono.MonoGraph g) made gathered =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes g.registry

        facts : Array (Maybe SpecFacts.Facts)
        facts =
            made.facts

        rowOf : Mono.SpecId -> SpecFacts.Facts -> Rows.EmitRow
        rowOf specId own =
            { signature = own.signature
            , constructor = own.constructor
            , copyable = own.copyable
            , thunkBody = Maybe.map .body own.thunk
            , body =
                if own.copyable then
                    Array.get specId g.nodes
                        |> Maybe.andThen identity
                        |> Maybe.andThen InlineSimplify.getInlinableBody
                        |> Maybe.map (\( params, body, _ ) -> ( params, body ))

                else
                    Nothing
            }

        ( rows, tables ) =
            encodeAll (\specId own -> Just (Rows.emitE ctx (rowOf specId own))) facts gathered.tables

        ( chains, tables1 ) =
            encodeAll (\specId own -> Maybe.map (Rows.chainE ctx) (Rows.chainOf { isTemplate = isTemplate specId, stamp = Dict.get specId g.listCallbacks } own)) facts tables

        ( decided, tables2 ) =
            encodeAll (\specId _ -> Maybe.map (Rows.decidedE ctx) (Decisions.decidedOf made.tables specId)) facts tables1

        isTemplate : Mono.SpecId -> Bool
        isTemplate specId =
            case Array.get specId g.registry.reverseMapping of
                Just (Just ( global, _ )) ->
                    ListCombinators.ofGlobal global /= Nothing

                _ ->
                    False
    in
    { gathered
        | tables = tables2
        , emit = rows
        , chain = chains
        , decided = decided
        , arities = Array.map (Maybe.map (\own -> List.length own.signature.paramTypes)) facts
        , refs = Traverse.collectSpecEdges g.nodes
        , stamped = Array.indexedMap (\specId -> Maybe.map (stampsOf (Dict.get specId g.listCallbacks)) >> Maybe.withDefault []) g.nodes
        , closureSymbols = made.symbols
        , plan = made.plan
        , registry = withDropped gathered.registry g.registry
    }


{-| Returns the second registry, of the final program, with the entries of the first for the specializations that were dropped in between.
Rows name those too.
-}
withDropped : Mono.SpecializationRegistry -> Mono.SpecializationRegistry -> Mono.SpecializationRegistry
withDropped before after =
    let
        entry : Int -> Maybe ( Mono.Global, Mono.MonoType ) -> Maybe ( Mono.Global, Mono.MonoType )
        entry specId now =
            case now of
                Just _ ->
                    now

                Nothing ->
                    Array.get specId before.reverseMapping |> Maybe.andThen identity

        symbol : Int -> String -> String
        symbol specId now =
            if now == "" then
                Maybe.withDefault "" (Array.get specId before.symbols)

            else
                now
    in
    { after | reverseMapping = Array.indexedMap entry after.reverseMapping, symbols = Array.indexedMap symbol after.symbols }


{-| Adds what is known of a unit. Its types become rows with `withLayouts`.
-}
withUnit : Units.UnitId -> UnitMade -> Gathered -> Gathered
withUnit unit made gathered =
    { gathered | made = ( unit, made ) :: gathered.made }


{-| Ends the collection: adds the types of the units to the table.
-}
withLayouts : Gathered -> Gathered
withLayouts gathered =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes gathered.registry

        step : ( Units.UnitId, UnitMade ) -> ( List ( Units.UnitId, UnitFacts ), Codec.Tables ) -> ( List ( Units.UnitId, UnitFacts ), Codec.Tables )
        step ( unit, made ) ( acc, tables ) =
            let
                ( layouts, tables1 ) =
                    List.foldl
                        (\( tipe, digest ) ( rows, t ) -> Codec.filingRow ctx tipe t |> Tuple.mapFirst (\row -> ( digest, row ) :: rows))
                        ( [], tables )
                        made.layouts
            in
            ( ( unit, { key = made.key, slices = made.slices, reached = made.reached, layouts = layouts } ) :: acc, tables1 )

        ( units, all ) =
            List.foldl step ( [], gathered.tables ) gathered.made
    in
    { gathered | tables = all, units = units, made = [] }


{-| Returns the types that did not get the ordinary representation, as rows of the table, with what was chosen for each in words.
-}
formsOf : Codec.Ctx -> Mono.ReprInfo -> Codec.Tables -> ( Forms, Codec.Tables )
formsOf ctx info tables =
    let
        all : (a -> String) -> Mono.LayoutMap a -> Codec.Tables -> ( List ( Int, String ), Codec.Tables )
        all text chosen t0 =
            Mono.layoutMapFoldl (\tipe form ( acc, t ) -> Codec.filingRow ctx tipe t |> Tuple.mapFirst (\row -> ( row, text form ) :: acc)) ( [], t0 ) chosen

        ( erased, t1 ) =
            all (\() -> "") info.erasedKeys tables

        ( nullable, t2 ) =
            all Rows.nullableText info.nullable t1

        ( tagged, t3 ) =
            all Rows.taggedText info.tagged t2
    in
    ( { erased = erased, nullable = nullable, tagged = tagged }, t3 )


{-| Returns how much has been collected: for each step the rows and their bytes, and the size of the table.
-}
sizes : Gathered -> List ( String, Int )
sizes gathered =
    let
        of_ : String -> Array (Maybe Codec.Item) -> List ( String, Int )
        of_ label items =
            let
                ( n, bytes, links ) =
                    Array.foldl
                        (\maybeItem ( k, b, l ) ->
                            case maybeItem of
                                Just item ->
                                    ( k + 1, b + Bytes.width item.blob, l + List.length item.rows + List.length item.strings + List.length item.specs )

                                Nothing ->
                                    ( k, b, l )
                        )
                        ( 0, 0, 0 )
                        items
            in
            [ ( "count: " ++ label ++ " rows", n ), ( "count: " ++ label ++ " bytes", bytes ), ( "count: " ++ label ++ " links", links ) ]
    in
    of_ "source" gathered.source
        ++ of_ "inliner" gathered.inline
        ++ of_ "optimizer" gathered.optimize
        ++ of_ "closures" gathered.closures
        ++ of_ "code" gathered.emit
        ++ of_ "adds" gathered.adds
        ++ of_ "graph" gathered.graph
        ++ of_ "chain" gathered.chain
        ++ [ ( "count: table rows", gathered.tables.rowCount )
           , ( "count: table strings", gathered.tables.stringCount )
           , ( "count: types named", Array.foldl (\m n -> n + Maybe.withDefault 0 (Maybe.map (.types >> Set.size) m)) 0 gathered.mentions )
           , ( "count: copies", Dict.foldl (\_ l n -> n + List.length l) 0 gathered.copies )
           ]
