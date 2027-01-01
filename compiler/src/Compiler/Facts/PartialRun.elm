module Compiler.Facts.PartialRun exposing (Start, Place, start, Round, Made, Ended, Output, Facts, run, summaryOf, Report, check, logOf)

{-| Makes the parts of the program that an edit concerns the way a build would that leaves the other parts out: from the nodes of these parts alone, and for all
else from the rows that the last build left (`Compiler.Facts.Load`, `Compiler.Facts.GivenRows`). This is what `names.facts` does with the value `partial`,
before the build makes everything. `check` then compares what was made here with what the build made.

**Rounds.** `Compiler.Facts.Predict` says which parts are concerned. It starts with those that the monomorphizer made something else for, and those that ask
for a type whose form is another one now. A declaration can change the form of a type while no record of a specialization changes, so the forms are chosen
for the program as it is in every round, the first too, and the run never ends without a round (`Predict.startBefore`, `Predict.again`). A round runs the
choice of the representations, the inliner, global optimization and the tables and slices of code generation on the specializations of all parts that have
joined so far, from the nodes that the monomorphizer returned. Nothing of an earlier round is kept, so the last round is one run on the last set of parts. After
a round the new facts of its parts are compared with the old ones, and what depends on the whole program is solved again from the rows. The parts that this
concerns join, and there is another round, until nothing joins. There is a round even when no part joins at the start.

**The whole output.** After the last round the run makes the output of the whole program (`finishing`): the units of the parts that joined are generated, or
taken from the fragment cache under the key that their slices gave, every other unit is taken from there by the key that the last build stored for it, and the
units of the type descriptors and the link unit are made as in every build. So the run never says of anything that it is as it was without a key or a
comparison that says so.

**Own and other specializations.** A specialization is the round's _own_ when its part has joined, or when the last build has no row of it. Its rows are
made from its node. The rows of any other one are those of the last build. Some of the others have a node in the round all the same: those that make a
specialization of a part that has joined, such as the first function that holds a lambda which has a specialization of its own. What the steps make of such
a node is used, and its rows are not.

**What is read.** The index of the last build has rows of every specialization, and all of them are read at the start. The other rows are in the files of
the parts. Of these a round reads only those of the specializations that it asks for: before it starts, those that the parts which have joined asked for in the
last build, those that their nodes name, and those that hold a member of a lambda set that they asked for. Of a member the whole program says something only
when the rows of all that hold it were read (`Compiler.Facts.GivenRows.Mixed`).

**What is not loaded.** A step that asks for something that the round has not says so (`Compiler.IR.Mono.Reads`), and the node that asked stays as it was. The
round then makes no parts. What was asked for is read or loaded, or its part joins, and the next round has it. A round that can load nothing new ends
the run.

@docs Start, Place, start, Round, Made, Ended, Output, Facts, run, summaryOf, Report, check, logOf

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.Files as Files
import Compiler.Facts.Gather as Gather
import Compiler.Facts.GivenRows as GivenRows
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Load as Load
import Compiler.Facts.IndexFile as IndexFile
import Compiler.Facts.Parts as Parts exposing (Name)
import Compiler.Facts.Predict as Predict
import Compiler.Facts.PredictRun as PredictRun
import Compiler.Facts.Program as Program
import Compiler.Facts.Rows as Rows
import Compiler.Facts.UnitFile as UnitFile
import Compiler.GenerateMlir.Backend as Backend
import Compiler.GenerateMlir.Store as Store exposing (Store)
import Compiler.GenerateMlir.UnitRecord as UnitRecord
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Pipeline.Steps as Steps
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Set exposing (Set)
import Task exposing (Task)
import Time



-- ====== THE START ======


{-| What all rounds start from.

  - `graph` is the graph of the monomorphizer, and `given` the number of its specializations. `left` are the nodes that the monomorphizer left in the
    state file (`SpecState.Left`): the graph gets the node of such a specialization when a round has it among its `Sets.loaded` (`withNodes`).
  - The specializations that a later step of the last build made have the numbers from `given` up to `from`. `kept` has them by symbol, and `entries`,
    `symbols` and `homes` what its registry said of each.
  - `labels` has the label of the part of each specialization in the last build, by its number here, and an empty text for one that the last build has no
    row of. `live` are those that its final program had.
  - `numbers`, `tables` and `next` are the rows of the last build as far as they were read, and `old` those of its parts by label whose files were read.
    Both grow from round to round (`reading`). `rows` has the row of each part in the index, by label, and `ids` the number here of each function of the index, or -1.
    `listing` finds what the columns of the index say of a specialization, and `fixed` has all that the index says of each as the steps read it. `open` has
    the members of lambda sets that a specialization holds with a key that does not say all, as its row has it.
  - `holds` has the specializations whose rows of closures say something of members of lambda sets, with these, and `holders` for each member the
    specializations whose rows say something of it, `byGlobal` the specializations of each global
    (`Reads.globalKey`), and `wanted` the specializations of other parts whose rows a step asked for.
  - `users` has for a specialization that a later step made those that name it in the last build.

-}
type alias Start =
    { config : Config.EcoConfig
    , store : Store
    , typeEnv : TypeEnv.GlobalTypeEnv
    , graph : Mono.MonoGraph
    , left : SpecState.Left
    , files : Assemble.StateFiles
    , prior : Predict.Prior
    , unnamed : List ( String, Mono.Global )
    , given : Int
    , from : Int
    , labels : Array String
    , live : BitSet
    , kept : Dict String Mono.SpecId
    , entries : Array (Maybe ( Mono.Global, Mono.MonoType ))
    , symbols : Array String
    , homes : Dict Mono.SpecId ModuleName.Canonical
    , numbers : Load.Numbers
    , tables : Load.Tables
    , fixed : Load.Fixed
    , next : Load.Next
    , users : Dict Mono.SpecId (List Mono.SpecId)
    , listing : Load.Listing
    , old : Dict String UnitFile.File
    , whole : Dict String Parts.Part
    , rows : Dict String Parts.PartRow
    , ids : Array Int
    , holds : List ( Mono.SpecId, List Int )
    , open : List ( Mono.SpecId, List Int )
    , holders : Dict Int (List Mono.SpecId)
    , byGlobal : Dict ( String, String ) (List Mono.SpecId)
    , wanted : Set Mono.SpecId
    , place : Place
    , times : List ( String, Int )
    }


{-| The time now, in milliseconds.
-}
clock : Task Never Int
clock =
    Time.now |> Task.map Time.posixToMillis


{-| Runs a step and adds the milliseconds it took under a name.
-}
timed : String -> (() -> a) -> List ( String, Int ) -> Task Never ( a, List ( String, Int ) )
timed label step times =
    clock
        |> Task.andThen
            (\t0 ->
                Task.succeed ()
                    |> Task.map step
                    |> Task.andThen (\a -> clock |> Task.map (\t1 -> ( a, ( label, t1 - t0 ) :: times )))
            )


{-| Where the fragment cache is, and the name of the manifest of this entry point there (`Compiler.GenerateMlir.StoreSweep`). The run takes the units of the
parts that it does not make from there. With `write` it puts the units that it generates there, as a build does that makes everything; a run beside such a
build leaves that to the build.
-}
type alias Place =
    { cacheRoot : String
    , entry : String
    , write : Bool
    }


{-| Reads the index of the last build for the graph that the monomorphizer returned. The result is `Err` with a reason when the facts are of no use. No
file of a part is read yet.
-}
start : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Store -> Place -> Assemble.StateFiles -> PredictRun.Before -> SpecState.Left -> Mono.MonoGraph -> Task Never (Result String Start)
start config typeEnv store place files before left graph =
    case before.prior of
        Err reason ->
            Task.succeed (Err reason)

        Ok prior ->
            timed "reading the rows of the index" (\() -> Maybe.map (startWith config typeEnv store place files prior before.unnamed left graph) (Load.beside graph prior.program)) []
                |> Task.map
                    (\( found, times ) ->
                        case found of
                            Just (Err reason) ->
                                Err reason

                            Just (Ok begun) ->
                                Ok { begun | times = times ++ [ ( "comparing the state files", before.compareMs ), ( "reading the index", before.readMs ) ] }

                            Nothing ->
                                Err "damaged-index"
                    )


{-| Makes the start from what was read of the index (`Load.beside`), whose specializations have the SpecIds of this build, with those that a later step of
the last build made after those of the monomorphizer. It is `Err` when the index names a member of a lambda set that is not filed (`Load.Member`).
-}
startWith : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Store -> Place -> Assemble.StateFiles -> Predict.Prior -> List ( String, Mono.Global ) -> SpecState.Left -> Mono.MonoGraph -> Load.Beside -> Result String Start
startWith config typeEnv store place files prior unnamed left ((Mono.MonoGraph g) as graph) first =
    let
        ( numbers, tables, next ) =
            ( first.numbers, first.tables, first.next )

        from : Int
        from =
            numbers.count

        labels : Array String
        labels =
            Array.initialize from (Load.labelAt first.listing)

        live : BitSet
        live =
            List.foldl
                (\specId acc ->
                    if Load.isLive first.listing specId then
                        BitSet.insertGrowing specId acc

                    else
                        acc
                )
                (BitSet.fromSize from)
                everyId

        everyId : List Mono.SpecId
        everyId =
            List.range 0 (from - 1)

        heldBy : Result String (List ( Mono.SpecId, List Int ))
        heldBy =
            List.foldr
                (\specId ->
                    Result.andThen
                        (\acc ->
                            case Load.holdsOf numbers first.listing specId of
                                Ok [] ->
                                    Ok acc

                                Ok members ->
                                    Ok (( specId, members ) :: acc)

                                Err reason ->
                                    Err reason
                        )
                )
                (if Load.waits tables then
                    Err Load.notFiled

                 else
                    Ok []
                )
                everyId

        -- A constant that was moved out has a name with a number that runs through the program. Here it is the number of the specialization, so that no
        -- two have one name.
        entryOf : ( Mono.SpecId, Rows.MadeRow ) -> Maybe ( Mono.Global, Mono.MonoType )
        entryOf ( specId, row ) =
            case row.global of
                Mono.Global home name ->
                    if String.startsWith CafHoistRun.hoistPrefix name then
                        Just ( Mono.Global home (CafHoistRun.hoistPrefix ++ String.fromInt specId), row.tipe )

                    else
                        Just ( row.global, row.tipe )

                Mono.Accessor _ ->
                    Just ( row.global, row.tipe )

        users : Dict Mono.SpecId (List Mono.SpecId)
        users =
            let
                add : Mono.SpecId -> Dict Mono.SpecId (List Mono.SpecId) -> Dict Mono.SpecId (List Mono.SpecId)
                add user acc =
                    List.foldl
                        (\specId found ->
                            if specId >= first.given && specId /= user then
                                Dict.update specId (\known -> Just (user :: Maybe.withDefault [] known)) found

                            else
                                found
                        )
                        acc
                        (Load.keptBy first.listing user)
            in
            List.foldl add Dict.empty everyId
    in
    Result.map
        (\holds ->
            { config = config
            , store = store
            , typeEnv = typeEnv
            , graph = graph
            , left = left
            , files = files
            , prior = prior
            , unnamed = unnamed
            , given = first.given
            , from = from
            , labels = labels
            , live = live
            , kept = Dict.fromList (List.map (\( specId, row ) -> ( row.symbol, specId )) first.made)
            , entries = Array.fromList (List.map entryOf first.made)
            , symbols = Array.fromList (List.map (Tuple.second >> .symbol) first.made)
            , homes = Dict.fromList (List.filterMap (\( specId, row ) -> Maybe.map (Tuple.pair specId) row.unit) first.made)
            , numbers = numbers
            , tables = tables
            , fixed = Load.fixedOf from (Load.linksBeside first.listing) tables
            , next = next
            , users = users
            , listing = first.listing
            , old = Dict.empty
            , whole = Dict.empty
            , rows = Dict.fromList (List.map (\row -> ( row.label, row )) prior.index.parts)
            , ids = first.specIds
            , holds = holds
            , open =
                Dict.foldl
                    (\specId row acc ->
                        case List.filter (\lambda -> not lambda.complete) row.lambdas of
                            [] ->
                                acc

                            lambdas ->
                                ( specId, List.map .member lambdas ) :: acc
                    )
                    []
                    tables.graph
            , holders =
                List.foldl
                    (\( specId, members ) acc -> List.foldl (\member -> Dict.update member (\known -> Just (specId :: Maybe.withDefault [] known))) acc members)
                    Dict.empty
                    holds
            , byGlobal =
                Array.foldl
                    (\entry ( specId, acc ) ->
                        ( specId + 1
                        , case entry of
                            Just global ->
                                Dict.update (Reads.globalKey global) (\known -> Just (specId :: Maybe.withDefault [] known)) acc

                            Nothing ->
                                acc
                        )
                    )
                    ( 0, Dict.empty )
                    (Registry.globals g.registry)
                    |> Tuple.second
            , wanted = Set.empty
            , place = place
            , times = []
            }
        )
        heldBy



-- ====== THE SPECIALIZATIONS OF A ROUND ======


{-| Which specializations a round has. `own` are its own, of those below `from`. `loaded` are those with a node of the monomorphizer: its own, and the others
that make something for it (`ring` is their number). `nodes` counts those of them that have a node, which are the ones that the passes work on. `read`,
`live`, `final` and `incomplete` are as in `GivenRows.Mixed`: `read` has the others of which the rows of their part were read.
-}
type alias Sets =
    { joined : Set String
    , own : BitSet
    , loaded : BitSet
    , read : BitSet
    , live : BitSet
    , final : BitSet
    , incomplete : Set Int
    , owned : Int
    , ring : Int
    , nodes : Int
    }


{-| Whether a round makes this specialization itself: it is of a part that joined, or the last build has no row of it, or a step of the round makes it.
-}
isOwnIn : Start -> Sets -> Mono.SpecId -> Bool
isOwnIn begun sets specId =
    specId >= begun.from || BitSet.member specId sets.own


{-| Returns the specializations of a round, given the parts that have joined and the others whose nodes a step asked for.
-}
setsOf : Start -> Set String -> Set Mono.SpecId -> Sets
setsOf begun joined asked =
    let
        ids : List Mono.SpecId
        ids =
            List.range 0 (begun.from - 1)

        ownOf : Mono.SpecId -> Bool
        ownOf specId =
            case Array.get specId begun.labels of
                Just "" ->
                    True

                Just label ->
                    Set.member label joined

                Nothing ->
                    True

        own : BitSet
        own =
            List.foldl
                (\specId acc ->
                    if ownOf specId then
                        BitSet.insert specId acc

                    else
                        acc
                )
                (BitSet.fromSize begun.from)
                ids

        -- Who makes a specialization of the round that a later step made in the last build: those that name it. One of these that was itself made later
        -- has no node to load, and is made by those that name it.
        makers : Mono.SpecId -> Set Mono.SpecId -> Set Mono.SpecId
        makers specId found =
            List.foldl
                (\user acc ->
                    if BitSet.member user own || Set.member user acc then
                        acc

                    else if user >= begun.given then
                        makers user (Set.insert user acc)

                    else
                        Set.insert user acc
                )
                found
                (Maybe.withDefault [] (Dict.get specId begun.users))

        ring : Set Mono.SpecId
        ring =
            List.foldl
                (\specId acc ->
                    if BitSet.member specId own then
                        makers specId acc

                    else
                        acc
                )
                (Set.filter (\specId -> not (BitSet.member specId own)) asked)
                (List.range begun.given (begun.from - 1))
                |> Set.filter (\specId -> specId < begun.given)

        loaded : BitSet
        loaded =
            List.foldl
                (\specId acc ->
                    if specId < begun.given && (BitSet.member specId own || Set.member specId ring) then
                        BitSet.insert specId acc

                    else
                        acc
                )
                (BitSet.fromSize begun.from)
                ids

        others : (Mono.SpecId -> Bool) -> BitSet
        others isIn =
            List.foldl
                (\specId acc ->
                    if not (BitSet.member specId own) && not (Dict.member specId begun.tables.damaged) && isIn specId then
                        BitSet.insert specId acc

                    else
                        acc
                )
                (BitSet.fromSize begun.from)
                ids

        isRead : Mono.SpecId -> Bool
        isRead specId =
            Dict.member specId begun.tables.offers

        isLive : Mono.SpecId -> Bool
        isLive specId =
            BitSet.member specId begun.live

        read : BitSet
        read =
            others isRead
    in
    { joined = joined
    , own = own
    , loaded = loaded
    , read = read
    , live = others isLive
    , final = others (\specId -> isRead specId && isLive specId)
    , incomplete =
        List.foldl
            (\( specId, members ) acc ->
                if specId >= begun.from || BitSet.member specId own || BitSet.member specId read then
                    acc

                else
                    List.foldl Set.insert acc members
            )
            Set.empty
            begun.holds
    , owned = BitSet.count own
    , ring = Set.size ring
    , nodes =
        let
            (Mono.MonoGraph g) =
                begun.graph
        in
        List.foldl
            (\specId count ->
                if BitSet.member specId loaded && ((Array.get specId g.nodes |> Maybe.andThen identity) /= Nothing || SpecState.isLeft begun.left specId) then
                    count + 1

                else
                    count
            )
            0
            ids
    }


{-| What a round starts its steps with: the specializations of other parts whose nodes it loads, its sets, the rows as its first step reads them, and
the milliseconds that finding this took, as a step.
-}
type alias Opening =
    { asked : Set Mono.SpecId
    , sets : Sets
    , given : Load.Given
    , times : List ( String, Int )
    }


{-| Returns what a round with these parts starts with, given the specializations of other parts whose nodes a step of an earlier round asked for.

The step "inline: homes" ends a round when the first holder of a lambda is not loaded (`LambdaHomeRun.settle`), and the next round then does everything
before that step again. So the holders are found here, before the first step: the homes step runs once on the nodes as they are before the
representations are chosen, only for what it misses, and the nodes that it misses are loaded too. A holder that is loaded can hold a lambda whose first
holder is yet another, so this is done at most `tries` times. What the step misses after the representations are chosen and this run did not find ends
the round as before, and a node that is loaded here without need changes nothing: of a specialization that is not the round's own the rows count.

The start is returned with the nodes of the round in its graph (`withNodes`). The result is an `Err` with the reason when one of these cannot be read.

-}
opening : Int -> Start -> Set String -> Set Mono.SpecId -> Result String ( Start, Opening )
opening tries begun0 joined asked =
    let
        sets : Sets
        sets =
            setsOf begun0 joined asked

        from : Start -> Result String ( Start, Opening )
        from begun =
            let
                given : Load.Given
                given =
                    givenOf begun sets

                holders : List Mono.SpecId
                holders =
                    if tries > 0 then
                        (Steps.prepareInline (Just given.rows) (LambdaFacts.markCompleteWith (incompleteOf begun sets) (graphOf (firstLambda begun) begun sets))).graph
                            |> Reads.missedOf
                            |> List.foldl (toLoad begun sets) nothingToLoad
                            |> .nodes

                    else
                        []

                grown : Set Mono.SpecId
                grown =
                    List.foldl Set.insert asked holders
            in
            if Set.size grown == Set.size asked then
                Ok ( begun, { asked = asked, sets = sets, given = given, times = [] } )

            else
                opening (tries - 1) begun joined grown
    in
    withNodes sets begun0 |> Result.andThen from


{-| Returns the start with the nodes of a round in its graph: those of `sets.loaded` that the monomorphizer left in the state file are read
(`SpecState.readInto`). A node that was read stays in the graph for the rounds after. When a node cannot be read the result is `damaged`.
-}
withNodes : Sets -> Start -> Result String Start
withNodes sets begun =
    SpecState.readInto (List.filter (\specId -> BitSet.member specId sets.loaded) (List.range 0 (begun.given - 1))) ( begun.left, begun.graph )
        |> Result.map (\( left, graph ) -> { begun | left = left, graph = graph })
        |> Result.mapError (\_ -> damaged)


{-| The reason why a run gives up when a node that the monomorphizer left in the state file cannot be read. The build that then makes everything reads
all of these nodes, comes upon the same one, and monomorphizes again without the file (`Builder.Generate`).
-}
damaged : String
damaged =
    "damaged-state-file"


{-| Returns the rows of the last build as the steps of a round read them.
-}
givenOf : Start -> Sets -> Load.Given
givenOf begun sets =
    Load.givenOf
        (GivenRows.Beside
            { own = sets.own
            , given = begun.given
            , from = begun.from
            , read = sets.read
            , live = sets.live
            , final = sets.final
            , allRead = False
            , incomplete = sets.incomplete
            , named = begun.kept
            }
        )
        begun.fixed
        begun.tables


{-| Returns the graph of a round: that of the monomorphizer with the nodes of the round only, and with a place for each specialization that a later step of
the last build made. One of these that is not the round's own is in the registry already, as rows name it. `floor` is the first number that a step of the
round gives a new lambda (`firstLambda`).
-}
graphOf : Int -> Start -> Sets -> Mono.MonoGraph
graphOf floor begun sets =
    let
        (Mono.MonoGraph g) =
            begun.graph

        registry : Mono.SpecializationRegistry
        registry =
            g.registry

        others : Mono.SpecId -> Bool
        others specId =
            not (BitSet.member specId sets.own)

        padded : a -> Array a -> Array a
        padded filler items =
            if Array.length items < begun.given then
                Array.append items (Array.repeat (begun.given - Array.length items) filler)

            else
                items
    in
    Mono.MonoGraph
        { g
            | nodes =
                Array.initialize begun.from
                    (\specId ->
                        if BitSet.member specId sets.loaded then
                            Array.get specId g.nodes |> Maybe.andThen identity

                        else
                            Nothing
                    )
            , loaded = Loaded.nodesOnly sets.loaded
            , callEdges =
                Array.initialize begun.from
                    (\specId ->
                        if BitSet.member specId sets.loaded then
                            Array.get specId g.callEdges |> Maybe.andThen identity

                        else
                            Nothing
                    )
            , nextLambdaIndex = floor
            , registry =
                { registry
                    | nextId = begun.from
                    , reverseMapping =
                        Array.append (padded Nothing registry.reverseMapping)
                            (Array.indexedMap
                                (\i entry ->
                                    if others (begun.given + i) then
                                        entry

                                    else
                                        Nothing
                                )
                                begun.entries
                            )
                    , symbols = Array.append (padded "" registry.symbols) begun.symbols
                    , unitModules = Dict.union registry.unitModules (Dict.filter (\specId _ -> others specId) begun.homes)
                }
        }


{-| Returns the first number that a step of a round gives a new lambda, for a round that starts with what `begun` has read.

A closure that a row names gets a number when the row is read, the next free one (`Load.Numbers`). A step that makes a lambda numbers it from the graph's
`nextLambdaIndex` on. Rows are also read while the steps of a round run (`readingMore`), when the graph of the round is made already. So the graph starts
its numbers `test.closureRoom` above the free ones, and the closures that are read in the round get the numbers in between (`hasRoom`). Without the room a closure
that was read late got the number of a lambda that the inliner had made, and the row of the inliner named a closure of another function for it.

-}
firstLambda : Start -> Int
firstLambda begun =
    let
        (Mono.MonoGraph g) =
            begun.graph
    in
    max g.nextLambdaIndex (max begun.numbers.nextClosure begun.next.closure) + begun.config.test.closureRoom


{-| Whether the closures that were read so far have numbers below those that the steps of the round give out.
-}
hasRoom : Int -> Start -> Bool
hasRoom floor begun =
    max begun.numbers.nextClosure begun.next.closure <= floor


{-| Returns what the choice of the representations takes from each specialization: from the nodes of the round's own, and for the others from the rows of
their nodes if these were read, and else from what the index has of them. The index has the type of a node and its uses of globals only where a use is of
another type than what it uses, and the rows of a part have them always. A use by one of the round's own is compared with the type of what it uses: the second
result has the specializations of other parts that one of the round's own uses and of which neither is there. Their rows are to be read.
-}
factsOf : Start -> Sets -> Load.Given -> ( Array (Maybe RepresentationChoice.Facts), List Mono.SpecId )
factsOf begun sets given =
    let
        (Mono.MonoGraph g) =
            begun.graph

        at : Mono.SpecId -> Array (Maybe a) -> Maybe a
        at specId rows =
            Array.get specId rows |> Maybe.andThen identity

        facts : Array (Maybe RepresentationChoice.Facts)
        facts =
            Array.initialize begun.from
                (\specId ->
                    if BitSet.member specId sets.own then
                        if specId < begun.given then
                            Maybe.map RepresentationChoice.factsOfNode (at specId g.nodes)

                        else
                            Nothing

                    else
                        case at specId given.sources of
                            Just whole ->
                                Just whole

                            Nothing ->
                                at specId given.source.nodes
                )

        unknown : Mono.SpecId -> Bool
        unknown specId =
            not (BitSet.member specId sets.own) && not (BitSet.member specId sets.read) && labelOf begun specId /= Nothing && at specId facts == Nothing
    in
    ( facts
    , Array.foldl
        (\maybeFacts ( specId, acc ) ->
            ( specId + 1
            , case maybeFacts of
                Just own ->
                    if BitSet.member specId sets.own then
                        List.foldl
                            (\( used, _ ) found ->
                                if unknown used then
                                    used :: found

                                else
                                    found
                            )
                            acc
                            own.meets.uses

                    else
                        acc

                Nothing ->
                    acc
            )
        )
        ( 0, [] )
        facts
        |> Tuple.second
    )


{-| Returns the members of lambda sets that one of the other specializations holds with a key that does not say all, as its row has it.
-}
incompleteOf : Start -> Sets -> Set Int
incompleteOf begun sets =
    List.foldl
        (\( specId, members ) acc ->
            if BitSet.member specId sets.own then
                acc

            else
                List.foldl Set.insert acc members
        )
        Set.empty
        begun.open



-- ====== A ROUND ======


{-| A part that a round made: its label, the hash of its file, the bytes of the file, and what they say, with the key of its unit. `asks` is
what it asks for in terms that are the same in every build (`Assemble.asksOf`), `names` are the names of its specializations in the order of the index, `saw` is what it was told of
each specialization of another part that it asked for, and `answers` what it was told of types, layouts and members.
-}
type alias Made =
    { label : String
    , file : String
    , bytes : Bytes
    , part : Parts.Part
    , asks : IndexFile.Asks
    , names : List Name
    , saw : List Assemble.Saw
    , answers : Assemble.Answers
    }


{-| What came of a round. `missed` is what the steps asked for that was not loaded, and then there are no parts. `joins` are the parts that join after it,
each with the reason, and `asked` the specializations whose nodes the next round loads. `read` counts the files of parts and the specializations of other
parts whose rows were read up to this round. `times` are the milliseconds of each step, the last first.
-}
type alias Round =
    { number : Int
    , joined : List String
    , owned : Int
    , ring : Int
    , nodes : Int
    , missed : List String
    , parts : List Made
    , index : Maybe Parts.Index
    , joins : List Predict.Join
    , asked : List Mono.SpecId
    , read : { parts : Int, specs : Int }
    , times : List ( String, Int )
    }


{-| The graph and the rows of a round after the steps before code generation. `begun` has what was read up to then, and `floor` is the first number that
the steps gave a new lambda (`firstLambda`).
-}
type alias Passed =
    { begun : Start
    , sets : Sets
    , given : Load.Given
    , final : Mono.MonoGraph
    , gathered : Gather.Gathered
    , floor : Int
    , times : List ( String, Int )
    }


{-| Why the steps of a round stopped before their end: a step missed something that is no row of another part, or the representations cannot be chosen, or a
file of the last build cannot be read.
-}
type Stopped
    = Missed Start Sets (List Reads.Asked) (List ( String, Int ))
    | Failed String


{-| Where the steps of a round are: what was read so far, the specializations and the rows as the next step sees them, and what the last step made. `erase` is
what the choice of the representations did with the types that the graph has (`Steps.representationBeside`), and does nothing before that step.
-}
type alias Stage a =
    { begun : Start
    , sets : Sets
    , given : Load.Given
    , erase : Mono.MonoType -> Mono.MonoType
    , value : a
    , times : List ( String, Int )
    }


{-| Runs one step of a round under a name. The step returns what it made and what it missed. When all that it missed are rows of other parts that were not
read, they are read and the step runs once more, at most `tries` times: what the steps before it made does not depend on rows that none of them asked for.
So it is with types that are not filed, if there is a `file` that puts them into what the step works on. Anything else that is missed stops the round at this
step.
-}
stepOf : Int -> Set String -> Set Mono.SpecId -> Int -> Maybe (List Mono.SpecId -> Stage a -> Result String (Stage a)) -> String -> (Stage a -> ( b, List Reads.Asked )) -> Stage a -> Task Never (Result Stopped (Stage b))
stepOf floor joined asked tries file label step stage =
    timed label (\() -> step stage) stage.times
        |> Task.andThen
            (\( ( value, missed ), times ) ->
                if List.isEmpty missed then
                    Task.succeed (Ok { begun = stage.begun, sets = stage.sets, given = stage.given, erase = stage.erase, value = value, times = times })

                else
                    let
                        found : Loads
                        found =
                            List.foldl (toLoad stage.begun stage.sets) nothingToLoad missed

                        -- The stage with the types that were missed, or `Nothing` when these end the round.
                        filed : Maybe (Result String (Stage a))
                        filed =
                            if List.isEmpty found.types then
                                Just (Ok { stage | times = times })

                            else
                                Maybe.map (\f -> f found.types { stage | times = times }) file

                        again : Stage a -> Task Never (Result Stopped (Stage b))
                        again =
                            stepOf floor joined asked (tries - 1) file label step
                    in
                    if tries > 0 && List.isEmpty found.nodes && not (List.isEmpty found.rows && List.isEmpty found.types) then
                        case filed of
                            Just (Ok typed) ->
                                if List.isEmpty found.rows then
                                    again typed

                                else
                                    readingMore joined asked found.rows typed
                                        |> Task.andThen
                                            (\read ->
                                                case read of
                                                    Err reason ->
                                                        Task.succeed (Err (Failed reason))

                                                    Ok after ->
                                                        if hasRoom floor after.begun then
                                                            again after

                                                        else
                                                            -- The next round has a graph that numbers its lambdas above these closures.
                                                            Task.succeed (Err (Missed stage.begun stage.sets missed times))
                                            )

                            Just (Err reason) ->
                                Task.succeed (Err (Failed reason))

                            Nothing ->
                                Task.succeed (Err (Missed stage.begun stage.sets missed times))

                    else
                        Task.succeed (Err (Missed stage.begun stage.sets missed times))
            )


{-| Returns a stage whose step can fail as one that did not, or stops the round with the reason why it failed.
-}
orFailed : Stage (Result String a) -> Result Stopped (Stage a)
orFailed stage =
    case stage.value of
        Ok value ->
            Ok { begun = stage.begun, sets = stage.sets, given = stage.given, erase = stage.erase, value = value, times = stage.times }

        Err reason ->
            Err (Failed reason)


{-| Files the types of some specializations in the middle of a round (`SpecState.fileInto`): in the graph of the monomorphizer, for the rounds after, and in the
graph that the round's nodes are in by now. The first has the types as the monomorphizer gave them. In the second the wrappers were erased when the round chose
the representations, so a type that comes later is erased in the same way (`Stage.erase`). Without that a call through a lambda set finds no specialization with
the type of its callee and is not made a direct one, and the output is another than that of a clean build, with no error. No step after that choice changes the
type of a specialization that the round does not make itself.
-}
filing : List Mono.SpecId -> Stage { a | kept : Mono.MonoGraph } -> Result String (Stage { a | kept : Mono.MonoGraph })
filing wanted stage =
    SpecState.fileInto wanted ( stage.begun.left, stage.begun.graph )
        |> Result.map
            (\( left, ((Mono.MonoGraph whole) as graph) ) ->
                let
                    begun : Start
                    begun =
                        stage.begun

                    value : { a | kept : Mono.MonoGraph }
                    value =
                        stage.value

                    (Mono.MonoGraph kept) =
                        value.kept
                in
                { stage
                    | begun = { begun | left = left, graph = graph }
                    , value = { value | kept = Mono.MonoGraph { kept | registry = Registry.withTypesOf stage.erase whole.registry wanted kept.registry } }
                }
            )
        |> Result.mapError (\_ -> damaged)


{-| Reads the rows of some specializations of other parts in the middle of a round, and returns the round as its steps see it then. Every step that misses
rows gets them here, also code generation, as every type that is missed is filed by `filing`: whatever the round has done to what it read before has to be
done to what comes later too, and there is one place for that.
-}
readingMore : Set String -> Set Mono.SpecId -> List Mono.SpecId -> Stage a -> Task Never (Result String (Stage a))
readingMore joined asked rows stage =
    clock
        |> Task.andThen
            (\t0 ->
                reading followsOnDemand stage.begun joined (List.foldl Set.insert stage.begun.wanted rows)
                    |> Task.andThen (\read -> clock |> Task.map (\t1 -> ( read, t1 - t0 )))
            )
        |> Task.map
            (\( read, ms ) ->
                Result.map
                    (\after ->
                        let
                            sets : Sets
                            sets =
                                setsOf after joined asked
                        in
                        { stage | begun = after, sets = sets, given = givenOf after sets, times = ( "reading more", ms ) :: stage.times }
                    )
                    read
            )


{-| Runs the steps before code generation, given the parts that have joined and what the round starts with (`opening`).
-}
passes : Start -> Set String -> Opening -> Task Never (Result Stopped Passed)
passes begun0 joined opened =
    let
        asked : Set Mono.SpecId
        asked =
            opened.asked

        config : Config.EcoConfig
        config =
            begun0.config

        (Mono.MonoGraph mono) =
            begun0.graph

        -- Under two of the checks that leave a third of all types out, every type that is missed ends its round. Few do otherwise, and no test would come
        -- upon them.
        typesEndRounds : Bool
        typesEndRounds =
            List.member (SpecState.hiddenThird config.test) [ 1, 2 ]

        -- The node of any specialization of the program, also of one that the round has not loaded.
        nodeOf : Mono.SpecId -> Result String (Maybe Mono.MonoNode)
        nodeOf specId =
            SpecState.nodeIn begun0.left begun0.graph specId

        floor : Int
        floor =
            firstLambda begun0

        step : String -> (Stage a -> ( b, List Reads.Asked )) -> Result Stopped (Stage a) -> Task Never (Result Stopped (Stage b))
        step =
            stepFiling Nothing

        stepFiling : Maybe (List Mono.SpecId -> Stage a -> Result String (Stage a)) -> String -> (Stage a -> ( b, List Reads.Asked )) -> Result Stopped (Stage a) -> Task Never (Result Stopped (Stage b))
        stepFiling file label work before =
            case before of
                Ok stage ->
                    stepOf floor joined asked 4 file label work stage

                Err stopped ->
                    Task.succeed (Err stopped)

        rowsOf : Stage a -> Maybe GivenRows.Rows
        rowsOf stage =
            Just stage.given.rows
    in
    stepOf floor
        joined
        asked
        4
        Nothing
        "rows: source"
        (\stage ->
            let
                ( facts, unknownSources ) =
                    factsOf stage.begun stage.sets stage.given

                incomplete : Set Int
                incomplete =
                    incompleteOf stage.begun stage.sets

                graph : Mono.MonoGraph
                graph =
                    graphOf floor stage.begun stage.sets
            in
            ( { facts = facts
              , incomplete = incomplete
              , graph = graph
              , gathered =
                    Gather.sourceBeside { given = stage.begun.given, facts = facts, isOwn = isOwnIn stage.begun stage.sets }
                        (LambdaFacts.markCompleteWith incomplete graph)
              }
            , List.map (Reads.OfSpec "source") unknownSources
            )
        )
        { begun = begun0, sets = opened.sets, given = opened.given, erase = identity, value = (), times = opened.times }
        |> Task.andThen
            (\before ->
                case before of
                    Err stopped ->
                        Task.succeed (Err stopped)

                    Ok first ->
                        timed "representation"
                            (\() ->
                                -- The meets between two specializations of other parts are left to `otherForms`.
                                Steps.representationBeside (isOwnIn first.begun first.sets)
                                    { nodes = first.value.facts, homeTypes = mono.lambdaFacts.homeTypes, incomplete = first.value.incomplete }
                                    config
                                    first.begun.typeEnv
                                    first.value.graph
                            )
                            first.times
                            |> Task.map
                                (\( represented, times ) ->
                                    case represented of
                                        Err message ->
                                            -- One word for the reason, as for every other (CGEN_133), and what the step said after it.
                                            Err (Failed ("representation-failed what=" ++ String.join "-" (String.words (String.left 200 message))))

                                        Ok chosen ->
                                            Ok { begun = first.begun, sets = first.sets, given = first.given, erase = chosen.erase, value = { chosen = chosen.graph, gathered = first.value.gathered }, times = times }
                                )
            )
        -- The homes of the lambdas. A holder that is missed here is a node to load, so the round ends at this step.
        |> Task.andThen
            (step "inline: homes"
                (\stage ->
                    let
                        input : Steps.InlineInput
                        input =
                            Steps.prepareInline (rowsOf stage) stage.value.chosen
                    in
                    ( { input = input, gathered = stage.value.gathered }, Reads.missedOf input.graph )
                )
            )
        |> Task.andThen
            (step "inline"
                (\stage ->
                    let
                        ( inlined0, metrics ) =
                            Steps.inlinePrepared (rowsOf stage) config stage.value.input

                        ( inlined, _ ) =
                            Steps.knownCtorCase (rowsOf stage) config inlined0
                    in
                    ( { input = stage.value.input.graph, inlined = inlined, copies = metrics.copies, gathered = stage.value.gathered }, Reads.missedOf inlined )
                )
            )
        |> Task.andThen
            (step "rows: inliner"
                (\stage ->
                    let
                        (Mono.MonoGraph before) =
                            stage.value.input

                        withCopies : Result String ( List Mono.SpecId, Gather.Gathered )
                        withCopies =
                            Gather.inlined (Steps.inlineConfigOf config)
                                { before = stage.value.input
                                , given = stage.begun.given
                                , after = stage.value.inlined
                                , copies = stage.value.copies
                                , loops = Just (InlineRun.recursiveBeside (rowsOf stage) before.nodes before.callEdges)
                                }
                                stage.value.gathered
                                |> Gather.withCopied
                                    { copies =
                                        \specId ->
                                            if BitSet.member specId stage.sets.read then
                                                Just (Maybe.withDefault [] (Dict.get specId stage.begun.tables.copies))

                                            else
                                                Nothing
                                    , nodeOf = nodeOf
                                    , isOwn = isOwnIn stage.begun stage.sets
                                    }
                    in
                    case withCopies of
                        Ok ( unknown, gathered ) ->
                            ( Ok { input = stage.value.input, inlined = stage.value.inlined, copies = stage.value.copies, gathered = stage.value.gathered, made = gathered }
                            , List.map (Reads.OfSpec "copies") unknown
                            )

                        Err _ ->
                            ( Err damaged, [] )
                )
            )
        |> Task.map (Result.andThen orFailed)
        |> Task.andThen
            (step "prune"
                (\stage ->
                    let
                        ( kept, unreached ) =
                            pruned stage.begun stage.sets stage.given stage.value.inlined
                    in
                    ( { kept = kept, gathered = stage.value.made }, unreached )
                )
            )
        |> Task.andThen
            (stepFiling
                (if typesEndRounds then
                    Nothing

                 else
                    Just filing
                )
                "global optimization"
                (\stage ->
                    let
                        ( optimized, goStats, stages ) =
                            Steps.globalOptCoreWithStages (rowsOf stage) config stage.value.kept

                        final : Mono.MonoGraph
                        final =
                            Steps.cse config ( optimized, goStats ) |> Steps.dedupe config |> Steps.hoistWith (rowsOf stage) config |> Tuple.first
                    in
                    ( { kept = stage.value.kept, final = final, stages = stages, gathered = stage.value.gathered }
                    , Reads.missedOf final ++ dangling stage.begun stage.sets final
                    )
                )
            )
        |> Task.andThen
            (step "rows: optimizer"
                (\stage ->
                    ( { final = stage.value.final
                      , gathered = Gather.optimized { given = stage.value.kept, before = stage.value.stages.before, stamped = stage.value.stages.stamped } stage.value.gathered
                      }
                    , []
                    )
                )
            )
        -- The check that a build makes of its final nodes (`Generate.monoPipelineFrom`). It reads each node alone. One that fails here fails in a build that
        -- makes everything, which then has the message.
        |> Task.map
            (Result.andThen
                (\stage ->
                    case Steps.checkStageArity stage.value.final of
                        Ok _ ->
                            Ok stage

                        Err _ ->
                            Err (Failed "late-check")
                )
            )
        |> Task.map
            (Result.map
                (\stage ->
                    { begun = stage.begun
                    , sets = stage.sets
                    , given = stage.given
                    , final = stage.value.final
                    , gathered = stage.value.gathered
                    , floor = floor
                    , times = stage.times
                    }
                )
            )


{-| Drops the specializations that nothing in the program refers to any more, and returns with the graph those that are still referred to and are neither the
round's own nor in the final program of the last build. Of these nothing is known past this step.
-}
pruned : Start -> Sets -> Load.Given -> Mono.MonoGraph -> ( Mono.MonoGraph, List Reads.Asked )
pruned begun sets given inlined =
    let
        others : Array (Maybe (List Mono.SpecId))
        others =
            Array.initialize begun.from
                (\specId ->
                    if BitSet.member specId sets.live then
                        Just (Load.keptBy begun.listing specId)

                    else
                        Nothing
                )

        ((Mono.MonoGraph kept) as after) =
            Steps.pruneBeside (Just given.rows) others inlined

        (Mono.MonoGraph before) =
            inlined

    in
    ( after
    , List.filterMap
        (\specId ->
            if BitSet.member specId sets.own || BitSet.member specId sets.live then
                Nothing

            else if Registry.has specId kept.registry && Registry.has specId before.registry then
                Just (Reads.OfSpec "final program" specId)

            else
                Nothing
        )
        (List.range 0 (begun.from - 1))
    )


{-| Returns what the final nodes of the round's own specializations name that has neither a node nor rows of the final program of the last build.
-}
dangling : Start -> Sets -> Mono.MonoGraph -> List Reads.Asked
dangling begun sets (Mono.MonoGraph g) =
    let
        isOwn : Mono.SpecId -> Bool
        isOwn =
            isOwnIn begun sets

        known : Mono.SpecId -> Bool
        known specId =
            if isOwn specId then
                (Array.get specId g.nodes |> Maybe.andThen identity) /= Nothing

            else
                BitSet.member specId sets.live
    in
    Array.foldl
        (\maybeNode ( specId, acc ) ->
            ( specId + 1
            , case maybeNode of
                Just node ->
                    if isOwn specId then
                        List.foldl
                            (\named found ->
                                if known named then
                                    found

                                else
                                    Reads.OfSpec "final program" named :: found
                            )
                            acc
                            (Traverse.specEdgesOfNode node ++ Gather.stampsOf (Dict.get specId g.listCallbacks) node)

                    else
                        acc

                Nothing ->
                    acc
            )
        )
        ( 0, [] )
        g.nodes
        |> Tuple.second


{-| What a round has after code generation. `output` makes the whole output (`Backend.besideUnits`), and `merged` the index of the whole program with the
parts of the round in it (`Assemble.indexMerged`). `missed` is what code generation asked for and did not get, with the specializations of other parts that a part
of the round asks for and whose rows were not read: the hashes of what they offer are in these rows. With any of these the parts are not to be used.
-}
type alias Generated =
    { parts : List Made
    , index : Parts.Index
    , segments : Dict String Parts.Segment
    , whole : Assemble.Whole
    , moved : List Predict.Join
    , missed : List Reads.Asked
    , times : List ( String, Int )
    , output : Backend.WholeAsk -> Task Never Backend.WholeMade
    , merged : () -> Result String Parts.Index
    }


{-| Makes the tables of code generation and the slices of the units of the round's parts, and with them the files of these parts. No unit is generated
here: `output` in the result does that, for the round after which no part joins (`finishing`).
-}
generate : Start -> Passed -> Task Never (Result String Generated)
generate begun passed =
    let
        isOwn : Mono.SpecId -> Bool
        isOwn =
            isOwnIn begun passed.sets

        (Mono.MonoGraph final) =
            passed.final

        present : Array (Maybe ())
        present =
            Array.initialize (Array.length final.nodes)
                (\specId ->
                    if BitSet.member specId passed.sets.live && Registry.has specId final.registry then
                        Just ()

                    else
                        Nothing
                )

        closures : Dict Int String
        closures =
            Dict.foldl (\symbol uid acc -> Dict.insert uid symbol acc) Dict.empty begun.numbers.closures

        edges : Array (Maybe (List Mono.SpecId))
        edges =
            Array.initialize (Array.length final.nodes)
                (\specId ->
                    if isOwn specId then
                        Array.get specId passed.gathered.inlineRefs
                            |> Maybe.andThen identity
                            |> Maybe.map (\refs -> Maybe.withDefault [] (Array.get specId passed.gathered.called) ++ refs)

                    else if BitSet.member specId passed.sets.live then
                        Just (Maybe.withDefault [] ((Load.linksBeside begun.listing).edges specId))

                    else
                        Nothing
                )
    in
    Backend.besideUnits begun.config
        { given = passed.given
        , isOwn = isOwn
        , isRead = \specId -> BitSet.member specId passed.sets.read
        , gathered = passed.gathered
        , present = present
        , closures = closures
        , edges = edges
        }
        passed.final
        |> Task.andThen
            (\generated ->
                case generated.facts of
                    Nothing ->
                        Task.succeed (Err "no-rows")

                    Just facts ->
                        timed "making the parts"
                            (\() ->
                                Assemble.prepareBeside (Dict.filter (\specId _ -> not (isOwn specId)) begun.tables.offers)
                                    begun.files
                                    (Gather.withLayouts (Gather.keepOnly isOwn facts))
                                    |> Result.map (assembled begun passed.sets generated.whole)
                            )
                            (List.reverse generated.timings ++ passed.times)
                            |> Task.map (\( made, times ) -> Result.map (\done -> { done | times = times, missed = generated.missed ++ done.missed }) made)
            )


{-| Makes the parts of a round from what its steps gathered, with the units that code generation made for them.
-}
assembled : Start -> Sets -> (Backend.WholeAsk -> Task Never Backend.WholeMade) -> Assemble.Env -> Generated
assembled begun sets output env =
    let
        isOwn : Mono.SpecId -> Bool
        isOwn =
            isOwnIn begun sets

        -- Another specialization that this build puts in another part than the last build did: both parts are to be made anew.
        moved : List Predict.Join
        moved =
            List.foldl
                (\specId acc ->
                    case ( Array.get specId begun.labels, Array.get specId env.unitOf ) of
                        ( Just before, Just unit ) ->
                            if before == "" || isOwn specId || before == Units.unitLabel unit then
                                acc

                            else
                                ( "moved", before ) :: ( "moved", Units.unitLabel unit ) :: acc

                        _ ->
                            acc
                )
                []
                (List.range 0 (begun.from - 1))

        -- One of the round's own that is in a part which has not joined: a new one, or one that a step made. The part is made in the next round.
        outside : List Predict.Join
        outside =
            List.filterMap
                (\unit ->
                    if Set.member (Units.unitLabel unit) sets.joined then
                        Nothing

                    else
                        Just ( "new-in-part", Units.unitLabel unit )
                )
                (Assemble.labels env)

        mixed : Set String
        mixed =
            Set.fromList (List.map Tuple.second (outside ++ moved))

        made : List ( Units.UnitId, ( Made, List Mono.SpecId ) )
        made =
            List.filterMap
                (\unit ->
                    let
                        label : String
                        label =
                            Units.unitLabel unit
                    in
                    if Set.member label mixed then
                        Nothing

                    else
                        let
                            ( part, asked ) =
                                Assemble.partOf env unit

                            asks : IndexFile.Asks
                            asks =
                                Assemble.asksOf env asked

                            bytes : Bytes
                            bytes =
                                UnitFile.encode part
                        in
                        Just
                            ( unit
                            , ( { label = label
                                , file = Rows.hashOf bytes
                                , bytes = bytes
                                , part = part
                                , asks = asks
                                , names = Maybe.withDefault [] (Dict.get label names)
                                , saw = Assemble.sawOf env asked
                                , answers = Assemble.answersOf env asks
                                }
                              , List.filter (\specId -> not (isOwn specId) && not (Dict.member specId begun.tables.offers)) (asked.early ++ asked.late)
                              )
                            )
                )
                (Assemble.labels env)

        names : Dict String (List Name)
        names =
            Dict.fromList (List.map (Tuple.mapFirst Units.unitLabel) (Assemble.namesOf env))

        ours : Set Name
        ours =
            List.foldl (\( _, ( part, _ ) ) acc -> List.foldl Set.insert acc part.names) Set.empty made

        -- Whether the index after the round has a row of the specialization: one of a part of the round, or one of a part that did not join.
        inIndex : Name -> Bool
        inIndex name =
            Set.member name ours
                || (case Program.idOf begun.prior.program name |> Maybe.andThen (Program.unitAt begun.prior.program) of
                        Just ( unit, _ ) ->
                            not (Set.member unit.label sets.joined)

                        Nothing ->
                            False
                   )

        forIndex : List ( Units.UnitId, { file : String, unit : String, asks : List String, said : IndexFile.Asks } )
        forIndex =
            List.map
                (\( unit, ( part, _ ) ) -> ( unit, { file = part.file, unit = part.part.unit, asks = List.map .part part.part.asks, said = Assemble.placed inIndex part.asks } ))
                made

        piece : ( Parts.Index, List Parts.Segment )
        piece =
            Assemble.pieceOf env begun.files forIndex
    in
    { parts = List.map (Tuple.second >> Tuple.first) made
    , index = Tuple.first piece
    , segments = Dict.fromList (List.map2 (\( unit, _ ) segment -> ( Units.unitLabel unit, segment )) made (Tuple.second piece))
    , whole = Assemble.wholeOf env
    , moved = outside ++ moved
    , missed = List.map (Reads.OfSpec "offers") (Set.toList (Set.fromList (List.concatMap (Tuple.second >> Tuple.second) made)))
    , times = []
    , output = output
    , merged = \() -> Assemble.indexMerged env begun.files { index = begun.prior.index, joined = sets.joined } forIndex (Tuple.first piece).rows
    }



-- ====== THE ROUNDS ======


{-| How the run ended. `rounds` are its rounds in order. `last` is the round whose parts stand, when the run came to its end: nothing joined after it.
`gaveUp` is the reason why a build has to make everything instead. `joined` has every part that joined with its round, and `why` the reason of each.
`output` is the whole output, which a run that came to its end has made, and `facts` are the facts that it leaves.
-}
type alias Ended =
    { rounds : List Round
    , last : Maybe Round
    , gaveUp : Maybe String
    , joined : Dict String Int
    , why : Dict String String
    , reasons : Dict String Int
    , specs : Int
    , output : Maybe Output
    , facts : Maybe Facts
    }


{-| The facts of the whole program as a run leaves them for the next build: the parts that its last round made, and the index. The other parts are the
files that they were, and the index names them as the index of the last build did, with what each of them asks for as it was.
-}
type alias Facts =
    { parts : List Made
    , index : Parts.Index
    }


{-| The whole output that a run made after its last round: the bytes of the bundle, the census of code generation as a build that makes everything has it,
the hash of the fragment of each unit by its label, how many units were taken from the fragment cache and how many were generated, whether the units of the
type descriptors were found there as a whole, and the milliseconds that all of this took.
-}
type alias Output =
    { bytes : Bytes
    , census : Backend.TypeCensus
    , fragments : Dict String String
    , replayed : Int
    , generated : Int
    , pool : String
    , ms : Int
    }


{-| Runs the rounds.
-}
run : Start -> Task Never Ended
run begun =
    let
        -- A row that cannot be read names something that this build has not, so its specialization is not what it was.
        unreadable : List Predict.Join
        unreadable =
            List.filterMap (\specId -> Maybe.map (Tuple.pair "unreadable") (labelOf begun specId)) (Dict.keys begun.tables.damaged)
    in
    rounds begun (Predict.join unreadable (Predict.startBefore begun.unnamed begun.prior)) Set.empty []


{-| The part of the last build that has this specialization, if any.
-}
labelOf : Start -> Mono.SpecId -> Maybe String
labelOf begun specId =
    case Array.get specId begun.labels of
        Just "" ->
            Nothing

        found ->
            found


{-| How a run ended: the state of the prediction, its rounds, the last round if the run came to its end, and else why it gave up.
-}
ended : Predict.State -> List Round -> Maybe Round -> Maybe String -> Ended
ended state done last gaveUp =
    { rounds = List.reverse done
    , last = last
    , gaveUp = gaveUp
    , joined = state.joined
    , why = state.why
    , reasons = state.reasons
    , specs = Predict.size state
    , output = Nothing
    , facts = Nothing
    }


{-| Makes one round after the other until no part joins and nothing is missed, or until the run gives up. `asked` are the specializations of other
parts whose nodes a step of an earlier round asked for, and `done` the rounds so far, the last one first.

When no part joins at the start there is a round all the same, with no part. The run cannot say that nothing changed without it: the units of the type
descriptors and the link unit belong to no part, and are made from what the round has of the whole program (`finishing`).

-}
rounds : Start -> Predict.State -> Set Mono.SpecId -> List Round -> Task Never Ended
rounds begun0 state0 asked done =
    clock
        |> Task.andThen (\t0 -> prepared begun0 state0 |> Task.andThen (\found -> clock |> Task.map (\t1 -> ( found, t1 - t0 ))))
        |> Task.andThen
            (\( found, readMs ) ->
                case found of
                    Err reason ->
                        Task.succeed (ended state0 done Nothing (Just reason))

                    Ok ( begun, state ) ->
                        roundWith begun state asked done readMs
            )


{-| Reads what the next round needs of the files of the last build: the files of the parts that have joined, and the rows of the specializations of other parts
that the round is known to ask for (`ahead`, and `Start.wanted`). A part of which a row cannot be read joins, and then its file is read too. The result is
`Err` with the reason when a file is missing or is not what the index says.
-}
prepared : Start -> Predict.State -> Task Never (Result String ( Start, Predict.State ))
prepared begun0 state =
    let
        joined : Set String
        joined =
            Predict.predicted state

        -- `ahead` reads the nodes of the parts that have joined.
        read : Task Never (Result String Start)
        read =
            case withNodes (setsOf begun0 joined Set.empty) begun0 of
                Ok begun ->
                    case ahead begun joined of
                        Ok asked ->
                            reading followsAhead begun joined (Set.union begun.wanted asked)

                        Err reason ->
                            Task.succeed (Err reason)

                Err reason ->
                    Task.succeed (Err reason)
    in
    read
        |> Task.andThen
            (\found ->
                case found of
                    Err reason ->
                        Task.succeed (Err reason)

                    Ok after ->
                        let
                            unreadable : List Predict.Join
                            unreadable =
                                List.filterMap
                                    (\specId ->
                                        labelOf after specId
                                            |> Maybe.andThen
                                                (\label ->
                                                    if Set.member label joined then
                                                        Nothing

                                                    else
                                                        Just ( "unreadable", label )
                                                )
                                    )
                                    (Dict.keys after.tables.damaged)
                        in
                        if List.isEmpty unreadable then
                            Task.succeed (Ok ( after, state ))

                        else
                            prepared after (Predict.join unreadable state)
            )


{-| Reads the files of these parts of the last build for the prediction, which asks for them to see whether what a part of the round says anew of a
member of a lambda set is said by a part that did not join too (`Predict.wants`). Returns the start with these files among those that were read whole, the
files, and the milliseconds that the reading took, if anything was read.

A file that cannot be read does not end the run: the prediction then takes the member to have changed, and a part that is concerned by that joins and is
read as every part that joins.

-}
witnessed : Start -> List String -> Task Never ( Start, List Parts.Part, List ( String, Int ) )
witnessed begun labels =
    let
        have : Start -> List Parts.Part
        have from =
            List.filterMap (\label -> Dict.get label from.whole) labels
    in
    if List.all (\label -> Dict.member label begun.whole) labels then
        Task.succeed ( begun, have begun, [] )

    else
        clock
            |> Task.andThen
                (\t0 ->
                    reading 0 begun (Set.fromList labels) Set.empty
                        |> Task.andThen
                            (\read ->
                                clock
                                    |> Task.map
                                        (\t1 ->
                                            case read of
                                                Ok after ->
                                                    ( after, have after, [ ( "reading for the prediction", t1 - t0 ) ] )

                                                Err _ ->
                                                    ( begun, have begun, [ ( "reading for the prediction", t1 - t0 ) ] )
                                        )
                            )
                )


{-| Tells whether a specialization is one of another part of the last build than those with these labels.
-}
isOtherIn : Start -> Set String -> Mono.SpecId -> Bool
isOtherIn begun joined specId =
    case labelOf begun specId of
        Just label ->
            not (Set.member label joined)

        Nothing ->
            False


{-| Returns the specializations of other parts whose rows a round with these parts is known to ask for: those that the parts asked for in the last build,
those that the nodes of their specializations name, those that say something of a member of a lambda set that the parts asked for, and all specializations of
a global that a variable of the parts stood for, of which code generation looks for the one that fits a call. The result is `Err` when the parts asked
for a member that is not filed (`Load.Member`).
-}
ahead : Start -> Set String -> Result String (Set Mono.SpecId)
ahead begun joined =
    let
        (Mono.MonoGraph g) =
            begun.graph

        specOf : Name -> Maybe Mono.SpecId
        specOf name =
            Program.idOf begun.prior.program name |> Maybe.andThen (\id -> Load.numberAt id begun.ids)

        -- The specializations of the global that a member stands for.
        standsFor : Int -> List Mono.SpecId
        standsFor member =
            case Dict.get member g.lssMemberOrigins of
                Just (Mono.OriginGlobal home name) ->
                    Maybe.withDefault [] (Dict.get (Reads.globalKey (Mono.Global home name)) begun.byGlobal)

                Just (Mono.OriginPap home name _ _) ->
                    Maybe.withDefault [] (Dict.get (Reads.globalKey (Mono.Global home name)) begun.byGlobal)

                Just (Mono.OriginCtor home name) ->
                    Maybe.withDefault [] (Dict.get (Reads.globalKey (Mono.Global home name)) begun.byGlobal)

                _ ->
                    []

        ofReader : IndexFile.Asks -> Set Mono.SpecId -> Result String (Set Mono.SpecId)
        ofReader reader found0 =
            Result.map2
                (\fitting members ->
                    ofMembers reader (List.foldl (\member acc -> List.foldl Set.insert acc (standsFor member)) found0 fitting) members
                )
                (Load.membersAt begun.numbers (List.map Tuple.first reader.fits))
                (Load.membersAt begun.numbers reader.members)

        ofMembers : IndexFile.Asks -> Set Mono.SpecId -> List Int -> Set Mono.SpecId
        ofMembers reader found members =
            List.foldl
                (\member acc -> List.foldl Set.insert acc (Maybe.withDefault [] (Dict.get member begun.holders)))
                (List.foldl
                    (\name acc ->
                        case specOf name of
                            Just specId ->
                                Set.insert specId acc

                            Nothing ->
                                acc
                    )
                    found
                    (reader.early ++ reader.late)
                )
                members

        asked : Result String (Set Mono.SpecId)
        asked =
            List.foldl
                (\( row, reader ) found ->
                    if Set.member row.label joined then
                        Maybe.map (\asks -> Result.andThen (ofReader asks) found) (IndexFile.asksIn reader) |> Maybe.withDefault found

                    else
                        found
                )
                (Ok Set.empty)
                (List.map2 Tuple.pair begun.prior.index.parts begun.prior.index.rows)

        named : Set Mono.SpecId -> Set Mono.SpecId
        named found0 =
            Array.foldl
                (\maybeNode ( specId, found ) ->
                    ( specId + 1
                    , case maybeNode of
                        Just node ->
                            if isOtherIn begun joined specId then
                                found

                            else
                                List.foldl Set.insert found (Traverse.specEdgesOfNode node)

                        Nothing ->
                            found
                    )
                )
                ( 0, found0 )
                g.nodes
                |> Tuple.second
    in
    Result.map (named >> Set.filter (isOtherIn begun joined)) asked


{-| How far the rows that the bodies of read specializations name are read before a round, without a step having asked for them (`reading`): those that
the round's own specializations name, what their bodies name, and what the bodies of these name. A step that copies a body into a copy of a body asks for
more, and gets it while the round runs (`readingMore`).

Without a bound, an edit to a function that reaches much of the program read the rows of nearly all of it: every row names more specializations, and
only a body that is copied is ever asked for what it names.

-}
followsAhead : Int
followsAhead =
    2


{-| How far the same goes when a step has asked for rows: what the bodies of these name.
-}
followsOnDemand : Int
followsOnDemand =
    1


{-| Opens the files of the parts with these labels, and of the parts that have the specializations `wanted`, as far as they were not opened yet, and adds the
rows of these specializations to those that were read, and then of those that their bodies name (`Load.Tables.follows`), `follows` times over. A label
that the last build had no part for is passed over.

Of a file only what is asked for is read (`Compiler.Facts.UnitFile`). A specialization is read at the position that the index has it at, and the file
must have its name there: if it has another, the file is not the one that the index describes, and the run ends (`wrong-part`). The file of a part
that has joined is read whole, since the round compares all that the part said with what it makes of it (`stepped`); a file that cannot be read whole
ends the run (`damaged-part`).
-}
reading : Int -> Start -> Set String -> Set Mono.SpecId -> Task Never (Result String Start)
reading follows begun joined wanted =
    let
        -- The specializations whose rows are to be read, by the label of their part.
        need : Dict String (Set Mono.SpecId)
        need =
            Set.foldl
                (\specId acc ->
                    if Dict.member specId begun.tables.offers || Dict.member specId begun.tables.damaged then
                        acc

                    else
                        case labelOf begun specId of
                            Just label ->
                                Dict.update label (Maybe.withDefault Set.empty >> Set.insert specId >> Just) acc

                            Nothing ->
                                acc
                )
                Dict.empty
                wanted

        files : List Parts.PartRow
        files =
            Set.toList (Set.union joined (Set.fromList (Dict.keys need)))
                |> List.filter (\label -> not (Dict.member label begun.old))
                |> List.filterMap (\label -> Dict.get label begun.rows)

        -- The joined parts whose files are open and were not read whole yet.
        unread : Dict String UnitFile.File -> List ( String, UnitFile.File )
        unread old =
            List.filterMap
                (\label ->
                    if Dict.member label begun.whole then
                        Nothing

                    else
                        Maybe.map (Tuple.pair label) (Dict.get label old)
                )
                (Set.toList joined)

        wholeOf : Dict String UnitFile.File -> Result String (Dict String Parts.Part)
        wholeOf old =
            List.foldl
                (\( label, file ) -> Result.andThen (\whole -> Result.fromMaybe "damaged-part" (Maybe.map (\part -> Dict.insert label part whole) (UnitFile.partOf file))))
                (Ok begun.whole)
                (unread old)

        rowsOf : Dict String UnitFile.File -> Result String ( Load.Numbers, Load.Tables, Load.Next )
        rowsOf old =
            Dict.foldl
                (\label specs ->
                    Result.andThen
                        (\acc ->
                            case Dict.get label old of
                                Just file ->
                                    Result.fromMaybe "wrong-part" (Maybe.map (\positions -> Load.addSpecsBeside file positions acc) (positionsIn begun file specs))

                                Nothing ->
                                    Ok acc
                        )
                )
                (Ok ( begun.numbers, begun.tables, begun.next ))
                need

        addRows : Dict String UnitFile.File -> Result String Start
        addRows old =
            Result.map2 Tuple.pair (wholeOf old) (rowsOf old)
                |> Result.andThen
                    (\( whole, ( numbers, tables, next ) ) ->
                        let
                            -- The index says that the final program has it, so its part must have the row of code generation.
                            without : Bool
                            without =
                                Dict.foldl
                                    (\_ specs found ->
                                        found
                                            || Set.foldl
                                                (\specId any ->
                                                    any || (BitSet.member specId begun.live && Dict.member specId tables.offers && not (Dict.member specId tables.emit) && not (Dict.member specId tables.damaged))
                                                )
                                                False
                                                specs
                                    )
                                    False
                                    need
                        in
                        if Load.waits tables then
                            Err Load.notFiled

                        else if without then
                            Err "untrusted-rows"

                        else
                            Ok { begun | old = old, whole = whole, numbers = numbers, tables = tables, next = next }
                    )

        -- A body that is copied into one of the round's own names more specializations, and the steps ask for these next.
        followed : Start -> Set Mono.SpecId
        followed after =
            Dict.foldl
                (\_ specs found ->
                    Set.foldl
                        (\specId acc ->
                            List.foldl
                                (\named more ->
                                    if isOtherIn after joined named && not (Dict.member named after.tables.offers) && not (Dict.member named after.tables.damaged) then
                                        Set.insert named more

                                    else
                                        more
                                )
                                acc
                                (Maybe.withDefault [] (Dict.get specId after.tables.follows))
                        )
                        found
                        specs
                )
                Set.empty
                need
    in
    if List.isEmpty files && Dict.isEmpty need && List.isEmpty (unread begun.old) then
        Task.succeed (Ok begun)

    else
        Files.openParts begun.store files
            |> Task.map (Result.andThen (\opened -> addRows (List.foldl (\( row, file ) -> Dict.insert row.label file) begun.old (List.map2 Tuple.pair files opened))))
            |> Task.andThen
                (\read ->
                    case read of
                        Ok after ->
                            let
                                more : Set Mono.SpecId
                                more =
                                    followed after
                            in
                            if Set.isEmpty more || follows <= 0 then
                                Task.succeed (Ok after)

                            else
                                reading (follows - 1) after joined more

                        Err reason ->
                            Task.succeed (Err reason)
                )


{-| Returns the positions of these specializations in the file of their part, which are those that the index has them at, or `Nothing` when the file has
another name at one of these positions than the index.
-}
positionsIn : Start -> UnitFile.File -> Set Mono.SpecId -> Maybe (Set Int)
positionsIn begun file specs =
    Set.foldl
        (\specId found ->
            case ( found, Load.placeOf begun.listing specId ) of
                ( Just positions, Just ( held, position ) ) ->
                    if UnitFile.nameAt file position == IndexFile.nameAt held.unit.opened position then
                        Just (Set.insert position positions)

                    else
                        Nothing

                _ ->
                    found
        )
        (Just Set.empty)
        specs


{-| Makes the round of the parts that have joined, with what `prepared` has read for it in `readMs` milliseconds, and goes on with the next one.

When code generation misses rows of other parts and nothing else, they are read and code generation runs once more: what the steps before it made
does not depend on rows that none of them asked for.

-}
roundWith : Start -> Predict.State -> Set Mono.SpecId -> List Round -> Int -> Task Never Ended
roundWith begun0 state asked0 done readMs =
    timed "holders ahead" (\() -> opening 3 begun0 (Predict.predicted state) asked0) []
        |> Task.andThen
            (\( found, times ) ->
                case found of
                    Ok ( begun, opened ) ->
                        roundOpened begun state { opened | times = times } done readMs

                    Err reason ->
                        Task.succeed (ended state done Nothing (Just reason))
            )


{-| Does what `roundWith` does, given the start with the nodes of the round and what the round starts with. The rounds after this one keep the nodes that it loads.
-}
roundOpened : Start -> Predict.State -> Opening -> List Round -> Int -> Task Never Ended
roundOpened begun0 state opened done readMs =
    let
        joined : Set String
        joined =
            Predict.predicted state

        asked : Set Mono.SpecId
        asked =
            opened.asked

        number : Int
        number =
            List.length done + 1

        roundOf : Start -> Sets -> List String -> List Made -> Maybe Parts.Index -> List Predict.Join -> List Mono.SpecId -> List ( String, Int ) -> Round
        roundOf begun sets missed parts index joins more times =
            { number = number
            , joined = Set.toList joined
            , owned = sets.owned
            , ring = sets.ring
            , nodes = sets.nodes
            , missed = missed
            , parts = parts
            , index = index
            , joins = joins
            , asked = more
            , read = { parts = Dict.size begun.old, specs = Dict.size begun.tables.offers }
            , times = times ++ [ ( "reading", readMs ) ]
            }

        older : List Round
        older =
            done

        new : Predict.State -> List Predict.Join
        new after =
            List.filterMap
                (\( label, _ ) ->
                    if Set.member label joined then
                        Nothing

                    else
                        Just ( Maybe.withDefault "" (Dict.get label after.why), label )
                )
                (Dict.toList after.joined)

        -- Nothing that was made with something missing is used. What was asked for is there in the next round. While rows are still to be read no part
        -- joins for what was missed: a step that misses a row leaves its node as it was, and what a later step then misses of that node says nothing.
        withMissed : Start -> Sets -> List Reads.Asked -> List ( String, Int ) -> Task Never Ended
        withMissed begun sets missed times =
            let
                found : Loads
                found =
                    List.foldl (toLoad begun sets) nothingToLoad missed

                next : Predict.State
                next =
                    if List.isEmpty found.rows then
                        Predict.join found.joins state

                    else
                        state

                this : Round
                this =
                    roundOf begun sets (List.map (missedText begun sets) missed) [] Nothing (new next) found.nodes times

                grown : Set Mono.SpecId
                grown =
                    List.foldl Set.insert asked found.nodes

                wanted : Set Mono.SpecId
                wanted =
                    List.foldl Set.insert begun.wanted found.rows

                -- Every miss of a type is of one that is not filed, so this is something new.
                typed : Bool
                typed =
                    not (List.isEmpty found.types)
            in
            if List.isEmpty (new next) && Set.size grown == Set.size asked && Set.size wanted == Set.size begun.wanted && not typed then
                Task.succeed (ended next (this :: older) Nothing (Just "nothing-new"))

            else if number >= 8 then
                Task.succeed (ended next (this :: older) Nothing (Just "fifth-round"))

            else
                case SpecState.fileInto found.types ( begun.left, begun.graph ) of
                    Ok ( left, graph ) ->
                        rounds { begun | wanted = wanted, left = left, graph = graph } { next | waiting = [] } grown (this :: older)

                    Err _ ->
                        Task.succeed (ended next (this :: older) Nothing (Just damaged))

        -- The step that chooses the representations compared the forms of the two types of a meet only where one of the round's own specializations
        -- is a side (`Steps.representationBeside`). The meets between two others were compared by the build that made their rows, with what that build chose
        -- for each custom type. Its index says what it chose (`Parts.Index.types` and `layouts`, from `Compiler.Facts.Types.hashesOf`: for every
        -- custom type whether it is erased and to what, its form, and its constructors with the types of their fields), and the round knows what
        -- it chose itself when its parts are made. If both say the same of every custom type (`Assemble.sameForms`), the answer for those meets is the one of
        -- that build, which went on. If not, this returns the comparison of every meet, as the step makes it in a build of the whole program.
        -- This is a guard, so that a fault of the compiler that a full build would report is reported here too. No program is known in which it finds
        -- something. It is asked for the last round only, before the output is made. Of a meet that a round before that one did not compare, both sides are
        -- others in the last round too, and it is compared then, or one side has joined, and the step that chooses the representations compared it.
        otherForms : Start -> Sets -> Generated -> Maybe (() -> List String)
        otherForms begun sets made =
            if Assemble.sameForms begun.prior.index made.whole then
                Nothing

            else
                Just
                    (\() ->
                        let
                            (Mono.MonoGraph mono) =
                                begun.graph
                        in
                        Steps.twoFormsBeside
                            { nodes = Tuple.first (factsOf begun sets (givenOf begun sets))
                            , homeTypes = mono.lambdaFacts.homeTypes
                            , incomplete = incompleteOf begun sets
                            }
                            begun.config
                            begun.typeEnv
                            (graphOf (firstLambda begun0) begun sets)
                    )

        -- Runs code generation, at most `tries` times more when it misses rows of other parts only. It asks for no types.
        generating : Int -> Start -> Passed -> Task Never Ended
        generating tries begun passed =
            generate begun passed
                |> Task.andThen
                    (\generated ->
                        case generated of
                            Err reason ->
                                Task.succeed (ended state done Nothing (Just reason))

                            Ok made ->
                                if List.isEmpty made.missed then
                                    stepped begun passed.sets made

                                else
                                    let
                                        found : Loads
                                        found =
                                            List.foldl (toLoad begun passed.sets) nothingToLoad made.missed
                                    in
                                    if tries > 0 && not (List.isEmpty found.rows) && List.isEmpty found.nodes && List.isEmpty found.types then
                                        readingMore joined asked found.rows { begun = begun, sets = passed.sets, given = passed.given, erase = identity, value = (), times = made.times }
                                            |> Task.andThen
                                                (\read ->
                                                    case read of
                                                        Err reason ->
                                                            Task.succeed (ended state done Nothing (Just reason))

                                                        Ok after ->
                                                            if hasRoom passed.floor after.begun then
                                                                generating (tries - 1) after.begun { passed | begun = after.begun, sets = after.sets, given = after.given, times = after.times }

                                                            else
                                                                withMissed begun passed.sets made.missed made.times
                                                )

                                    else
                                        withMissed begun passed.sets made.missed made.times
                    )

        -- Makes the whole output after the round that no part joins after. A unit that the fragment cache does not have under the key that was stored for
        -- it ends the run. A row that the main entry asks for and that was not read is read for one more round, as for any other step.
        finishing : Start -> Sets -> Generated -> Round -> Predict.State -> Task Never Ended
        finishing begun sets made this after =
            let
                keys : Dict String String
                keys =
                    List.foldl
                        (\part acc ->
                            if part.unit == "" || Set.member part.label joined then
                                acc

                            else
                                Dict.insert part.label part.unit acc
                        )
                        Dict.empty
                        begun.prior.index.parts
            in
            clock
                |> Task.andThen
                    (\t0 ->
                        made.output { keys = keys, cacheRoot = begun.place.cacheRoot, entry = begun.place.entry, write = begun.place.write }
                            |> Task.map (\whole -> ( whole, Maybe.map (Tuple.first >> Backend.bundleOf) whole.output ))
                            |> Task.andThen (\whole -> clock |> Task.map (\t1 -> ( whole, t1 - t0, t1 )))
                    )
                |> Task.andThen
                    (\( ( whole, bundle ), ms, t1 ) ->
                        case ( ( whole.output, bundle ), whole.refused ) of
                            ( ( Just ( fragments, census ), Just bytes ), _ ) ->
                                case made.merged () of
                                    Err reason ->
                                        Task.succeed (ended after (this :: older) Nothing (Just reason))

                                    Ok index ->
                                        clock
                                            |> Task.map
                                                (\t2 ->
                                                    let
                                                        timed_ : Round
                                                        timed_ =
                                                            { this | times = ( "the index", t2 - t1 ) :: ( "the whole output", ms ) :: this.times }

                                                        run_ : Ended
                                                        run_ =
                                                            ended after (timed_ :: older) (Just timed_) Nothing
                                                    in
                                                    { run_
                                                        | output =
                                                            Just
                                                                { bytes = bytes
                                                                , census = census
                                                                , fragments = Dict.fromList (List.map (\fragment -> ( Units.unitLabel fragment.unit, fragment.hash )) fragments)
                                                                , replayed = census.replayed
                                                                , generated = census.built
                                                                , pool = Backend.poolText census.pool
                                                                , ms = ms
                                                                }
                                                        , facts = Just { parts = made.parts, index = index }
                                                    }
                                                )

                            ( _, Just reason ) ->
                                Task.succeed (ended after (this :: older) Nothing (Just reason))

                            ( _, Nothing ) ->
                                if List.isEmpty whole.gone then
                                    withMissed begun sets whole.missed (( "the whole output", ms ) :: this.times)

                                else
                                    Task.succeed (ended after (this :: older) Nothing (Just "unit-gone"))
                    )

        -- Compares the new facts of the round's parts with the old ones, and goes on with the parts that join.
        stepped : Start -> Sets -> Generated -> Task Never Ended
        stepped before sets made =
            let
                added : Predict.Added
                added =
                    { piece = { index = made.index, segments = made.segments, parts = List.map .part made.parts }
                    , old = List.filterMap (\label -> Dict.get label before.whole) (Set.toList joined)
                    }
            in
            timed "prediction"
                (\() ->
                    let
                        started : Predict.State
                        started =
                            Predict.again made.whole before.unnamed state
                    in
                    ( started, Predict.compare made.whole added started )
                )
                []
                |> Task.andThen
                    (\( ( started, differing ), first ) ->
                        witnessed before (Predict.wants differing)
                            |> Task.andThen
                                (\( begun, files, read ) ->
                                    timed "prediction" (\() -> Predict.stepWith begun.config made.whole added differing files started) first
                                        |> Task.map (\( outcome, both ) -> ( begun, outcome, ( "prediction", List.foldl (Tuple.second >> (+)) 0 both ) :: read ++ made.times ))
                                )
                    )
                |> Task.andThen
                    (\( begun, outcome, times ) ->
                        let
                            ( next, gaveUp ) =
                                case outcome of
                                    Predict.More found ->
                                        ( found, Nothing )

                                    Predict.Done found ->
                                        ( found, Nothing )

                                    Predict.GiveUp reason found ->
                                        ( found, Just reason )

                            after : Predict.State
                            after =
                                Predict.join made.moved next

                            this : Round
                            this =
                                roundOf begun sets [] made.parts (Just made.index) (new after) [] times
                        in
                        case ( gaveUp, new after ) of
                            ( Nothing, [] ) ->
                                case otherForms begun sets made of
                                    Nothing ->
                                        finishing begun sets made this after

                                    Just compare ->
                                        timed "forms: others" compare this.times
                                            |> Task.andThen
                                                (\( faults, timesNow ) ->
                                                    let
                                                        guarded : Round
                                                        guarded =
                                                            { this | times = timesNow }
                                                    in
                                                    if List.isEmpty faults then
                                                        finishing begun sets made guarded after

                                                    else
                                                        -- As when the step that chooses the representations finds them (`passes`).
                                                        Task.succeed
                                                            (ended after
                                                                (guarded :: older)
                                                                Nothing
                                                                (Just
                                                                    ("representation-failed what="
                                                                        ++ String.join "-"
                                                                            (String.words
                                                                                (String.left 200
                                                                                    (String.fromInt (List.length faults) ++ " representation faults\n" ++ String.join "\n" faults)
                                                                                )
                                                                            )
                                                                    )
                                                                )
                                                            )
                                                )

                            ( Just Predict.NothingNew, _ :: _ ) ->
                                -- A part joined for what only this build knows, so there is something new.
                                rounds begun after asked (this :: older)

                            ( Just reason, _ ) ->
                                Task.succeed (ended after (this :: older) Nothing (Just (Predict.givenUpText reason)))

                            ( Nothing, _ ) ->
                                if number >= 8 then
                                    Task.succeed (ended after (this :: older) Nothing (Just "fifth-round"))

                                else
                                    rounds begun after asked (this :: older)
                    )
    in
    passes begun0 joined opened
        |> Task.andThen
            (\result ->
                case result of
                    Err (Failed reason) ->
                        Task.succeed (ended state done Nothing (Just reason))

                    Err (Missed begun sets missed times) ->
                        withMissed begun sets missed times

                    Ok passed ->
                        generating 3 passed.begun passed
            )


{-| Says what was asked for and not loaded, for the log: the table and the specialization (`specText`), and for a member of a lambda set the
specializations whose rows say something of it.
-}
missedText : Start -> Sets -> Reads.Asked -> String
missedText begun sets asked =
    case asked of
        Reads.OfSpec table specId ->
            table ++ " of " ++ specText begun sets specId

        Reads.OfMember table member ->
            String.concat
                [ table
                , " of member "
                , String.fromInt member
                , " held by ["
                , String.join ", " (List.map (specText begun sets) (Maybe.withDefault [] (Dict.get member begun.holders)))
                , "]"
                ]

        _ ->
            Reads.askedText asked


{-| Says which specialization this is, for the log: its symbol, the part that it was in, whether the round has it as its own and has its node, whether its
rows were read, and why they cannot be read if they cannot.
-}
specText : Start -> Sets -> Mono.SpecId -> String
specText begun sets specId =
    let
        (Mono.MonoGraph g) =
            begun.graph

        symbol : String
        symbol =
            if specId < begun.given then
                StableNames.symbolOf g.registry specId

            else
                Maybe.withDefault "" (Array.get (specId - begun.given) begun.symbols)

        flag : String -> Bool -> String
        flag name is =
            if is then
                " " ++ name

            else
                ""
    in
    String.concat
        [ symbol
        , " (specialization "
        , String.fromInt specId
        , ", "
        , Maybe.withDefault "in no part of the last build" (labelOf begun specId)
        , flag "own" (isOwnIn begun sets specId)
        , flag "node" (BitSet.member specId sets.loaded)
        , flag "made-later" (specId >= begun.given)
        , flag "final" (BitSet.member specId sets.final)
        , flag "read" (BitSet.member specId sets.read)
        , Maybe.withDefault "" (Maybe.map (\why -> " unreadable: " ++ why) (Dict.get specId begun.tables.damaged))
        , ")"
        ]


{-| What to do about what a round missed: parts to join, each with the reason, nodes to load, types to file, and specializations of other parts whose rows are to be read.
-}
type alias Loads =
    { joins : List Predict.Join
    , nodes : List Mono.SpecId
    , types : List Mono.SpecId
    , rows : List Mono.SpecId
    }


nothingToLoad : Loads
nothingToLoad =
    { joins = [], nodes = [], types = [], rows = [] }


{-| The tables that have the type of a specialization as the monomorphizer gave it (`Reads.candidatesOf`). What these miss is a type that the graph has left
in the state file (`SpecState.fileInto`), whatever is known of the rows.
-}
typeTables : List String
typeTables =
    [ "candidates" ]


{-| Says what to do about something that was not loaded. The first function that holds a lambda is only needed for its node. Of a specialization of another
part whose rows were not read, they are read. When they were read and do not say what was asked, its part joins. For a member of a lambda set the rows of all
that say something of it are read, and the part of one whose rows cannot be read joins.
-}
toLoad : Start -> Sets -> Reads.Asked -> Loads -> Loads
toLoad begun sets asked loads =
    let
        unread : Mono.SpecId -> Bool
        unread specId =
            not (isOwnIn begun sets specId) && not (BitSet.member specId sets.read) && not (Dict.member specId begun.tables.damaged) && labelOf begun specId /= Nothing
    in
    case asked of
        Reads.OfSpec "lambda holder" specId ->
            if specId < begun.given && not (BitSet.member specId sets.loaded) then
                { loads | nodes = specId :: loads.nodes }

            else
                loads

        Reads.OfSpec table specId ->
            if List.member table typeTables then
                { loads | types = specId :: loads.types }

            else if unread specId then
                { loads | rows = specId :: loads.rows }

            else
                case labelOf begun specId of
                    Just label ->
                        { loads | joins = ( "not-loaded", label ) :: loads.joins }

                    Nothing ->
                        loads

        Reads.OfMember _ member ->
            let
                holders : List Mono.SpecId
                holders =
                    Maybe.withDefault [] (Dict.get member begun.holders)

                -- Rows that were read in the middle of a round and cannot be read: the part is made anew, as `prepared` has it for those read before a round.
                unreadable : List Predict.Join
                unreadable =
                    List.filterMap
                        (\specId ->
                            if Dict.member specId begun.tables.damaged && not (isOwnIn begun sets specId) then
                                Maybe.map (Tuple.pair "unreadable") (labelOf begun specId)

                            else
                                Nothing
                        )
                        holders
            in
            { loads | rows = List.filter unread holders ++ loads.rows, joins = unreadable ++ loads.joins }

        _ ->
            loads



-- ====== THE CHECK ======


{-| What came of the check: lines for `--stats`, whether the run came to its end and was compared, and what the run made that the build did not, if anything. `files` are then the files of the parts that
differ as the run made them, each with its label, for a tool that compares them with those of the build.
-}
type alias Report =
    { lines : List String
    , compared : Bool
    , wrong : Maybe String
    , files : List ( String, Bytes )
    }


{-| Compares what the run made with what the build made, given the store that the build has written its facts and its units to, the key of its index, and
the parts that the prediction from the facts of the build joined, each with its round and the reason (`PredictRun.run`), if that prediction came to an end.

Every part of the last round must be the file that the build wrote for it, which has every row of its specializations, the hash of each slice and the key of
its unit, and the unit must have the same bytes. The rows of the index for these specializations must say the same. Every part that did not join here
must be the file that it was, and the rows of the index for its specializations those of the last build: a part that the build changed and that did not
join was wrongly called unchanged, whatever the rounds were. What the index says of the whole program must be what the last round made of it
(`tablesDiffer`). What each part asks of the rest of the program is in its segment of the index, and is compared with it. `built` has the bytes of the output that the build wrote, and the whole output of the run must be the same bytes (`outputDiffers`).

That the last round is one run of the passes on the last set of parts makes its parts right only if what it read of the others still holds, and it says
nothing of what no round makes. So the comparison covers every part, every row of the index and the whole output, and not only what the rounds made.

The parts that joined here need not be those that the prediction from the facts of the build joined. That prediction has the final facts of a part as
soon as it joins, and a round here has the facts that follow when only the parts of the round are made anew. So one can join a part that the other
does not, in either direction, for a reason that the next facts take away again. The lines say how the two sets compare and name the parts.

`written` are the bytes of the index that the build wrote. When the index of another build is in its place by now, nothing is compared, and a line says
so (`Files.readIndexOf`).

-}
check : Store -> String -> Maybe Bytes -> Start -> Ended -> Maybe (Dict String ( Int, String )) -> Maybe Bytes -> Task Never Report
check store key written begun run_ maybePredicted built =
    let
        summary : List String
        summary =
            summaryOf begun run_

        predicted : Dict String Int
        predicted =
            Dict.map (\_ ( round, _ ) -> round) (Maybe.withDefault Dict.empty maybePredicted)

        against : String
        against =
            case maybePredicted of
                Just _ ->
                    againstPrediction run_ predicted

                Nothing ->
                    -- The prediction from the facts of the build did not come to an end. The run is compared with the build all the same.
                    "partialJoined=" ++ String.fromInt (Dict.size run_.joined) ++ " predicted=none"
    in
    case run_.last of
        Nothing ->
            -- The run gave up, and a build that follows it makes everything.
            Task.succeed { lines = summary ++ [ against ], compared = False, wrong = Nothing, files = [] }

        Just last ->
            (case written of
                Just bytes ->
                    Files.readIndexOf store key bytes

                Nothing ->
                    Files.readIndex store key
            )
                |> Task.andThen
                    (\found ->
                        case found of
                            Err "another-index" ->
                                Task.succeed { lines = summary ++ [ against, "partial=1 compared=0 reason=another-index" ], compared = False, wrong = Nothing, files = [] }

                            Err reason ->
                                Task.succeed { lines = summary, compared = False, wrong = Just ("the facts that were written cannot be read: " ++ reason), files = [] }

                            Ok index ->
                                compared store begun run_ last (Set.fromList (Dict.keys predicted)) index
                                    |> Task.map
                                        (\wrong ->
                                            case wrong of
                                                Just _ ->
                                                    wrong

                                                Nothing ->
                                                    firstOf [ \() -> outputDiffers run_ built, \() -> indexDiffers run_ index ]
                                        )
                                    |> Task.map
                                        (\wrong ->
                                            { lines = summary ++ [ against ]
                                            , compared = True
                                            , wrong = wrong
                                            , files =
                                                if wrong == Nothing then
                                                    []

                                                else
                                                    differingFrom index last |> List.take 16 |> List.map (\part -> ( part.label, part.bytes ))
                                            }
                                        )
                    )


{-| Says whether the index that the run leaves for the next build is another one than the index that the build wrote, and then which list of it differs
first and where. The index of the run has the rows of the parts that did not join as they were in the index of the last build, with other positions, and
names the files of the parts. So when the two are the same, a build that only runs the rounds leaves the facts of a build that
makes everything.
-}
indexDiffers : Ended -> Parts.Index -> Maybe String
indexDiffers run_ theirs =
    case run_.facts of
        Nothing ->
            Just "the partial run came to its end without the facts for the next build"

        Just facts ->
            let
                ours : Parts.Index
                ours =
                    facts.index

                firstAt : List a -> List a -> Int
                firstAt a b =
                    List.map2 (/=) a b |> List.indexedMap Tuple.pair |> List.filter Tuple.second |> List.head |> Maybe.map Tuple.first |> Maybe.withDefault (min (List.length a) (List.length b))

                list : String -> (Parts.Index -> List a) -> () -> Maybe String
                list what of_ () =
                    if of_ ours == of_ theirs then
                        Nothing

                    else
                        Just
                            (what
                                ++ " ("
                                ++ String.fromInt (List.length (of_ ours))
                                ++ " here, "
                                ++ String.fromInt (List.length (of_ theirs))
                                ++ " in the build, the first that differs is at "
                                ++ String.fromInt (firstAt (of_ ours) (of_ theirs))
                                ++ ")"
                            )
            in
            -- The rows of the parts are bytes, which are compared by their hashes.
            firstOf
                [ list "the hashes of the state file and of the definitions" (\index -> [ index.state, index.definitions ])
                , list "the parts" .parts
                , list "the rows of the specializations of a part" (\index -> List.map Rows.hashOf index.rows)
                , list "the units of the modules" .buckets
                , list "the blocked members" .blocked
                , list "the open declared types" .homeTypes
                , list "the roots" .roots
                , list "the tables of the types with another form" (\index -> [ ( index.forms.strings, index.forms.rows ) ])
                , list "the erased types" (\index -> index.forms.erased)
                , list "the types with another form" (\index -> index.forms.nullable ++ index.forms.tagged)
                , list "the custom types" .types
                , list "the layouts" .layouts
                , list "what the members stand for" .origins
                , list "the members" .members
                , list "the types that are another one once wrappers are erased" .erased
                ]
                |> Maybe.map (\what -> "the partial run leaves another index than the build wrote: " ++ what)


{-| Says whether the whole output of the run is another one than the bytes that the build wrote. The units of the parts were compared one by one before
(`unitsDiffer`), so what differs here is a unit of the type descriptors, the link unit, or which units there are.
-}
outputDiffers : Ended -> Maybe Bytes -> Maybe String
outputDiffers run_ built =
    case ( run_.output, built ) of
        ( Just ours, Just theirs ) ->
            if Rows.hashOf ours.bytes == Rows.hashOf theirs then
                Nothing

            else
                Just
                    ("the partial run made another output than the build: "
                        ++ String.fromInt (Bytes.width ours.bytes)
                        ++ " bytes in "
                        ++ String.fromInt (Dict.size ours.fragments)
                        ++ " units, against "
                        ++ String.fromInt (Bytes.width theirs)
                        ++ " bytes. No unit of a part that joined differs, so it is a unit of the type descriptors, the link unit, or a unit that was taken from the fragment cache"
                    )

        ( Nothing, _ ) ->
            Just "the partial run came to its end without the whole output"

        ( Just _, Nothing ) ->
            -- The build wrote text, or kept no bytes: there is nothing to compare with.
            Nothing


{-| Returns the first answer that is not `Nothing`, and asks no further then.
-}
firstOf : List (() -> Maybe a) -> Maybe a
firstOf asks =
    case asks of
        [] ->
            Nothing

        ask :: more ->
            case ask () of
                Just found ->
                    Just found

                Nothing ->
                    firstOf more


{-| Says how the parts that joined here compare with those that the prediction from the facts of the build joined: how many are in both, how many of
these joined in the same round, and how many are only in one.
-}
againstPrediction : Ended -> Dict String Int -> String
againstPrediction run_ predicted =
    let
        both : List ( Int, Int )
        both =
            Dict.foldl
                (\label round acc ->
                    case Dict.get label predicted of
                        Just other ->
                            ( round, other ) :: acc

                        Nothing ->
                            acc
                )
                []
                run_.joined

        count : (( Int, Int ) -> Bool) -> Int
        count wanted =
            List.length (List.filter wanted both)

        named : List String -> String
        named labels =
            if List.isEmpty labels then
                "none"

            else
                String.join "," (List.take 8 labels)
    in
    String.join " "
        [ "partialJoined=" ++ String.fromInt (Dict.size run_.joined)
        , "predicted=" ++ String.fromInt (Dict.size predicted)
        , "both=" ++ String.fromInt (List.length both)
        , "sameRound=" ++ String.fromInt (count (\( a, b ) -> a == b))
        , "laterHere=" ++ String.fromInt (count (\( a, b ) -> a > b))
        , "earlierHere=" ++ String.fromInt (count (\( a, b ) -> a < b))
        , "onlyHere=" ++ String.fromInt (Dict.size (Dict.diff run_.joined predicted))
        , "onlyPredicted=" ++ String.fromInt (Dict.size (Dict.diff predicted run_.joined))
        , "onlyHereParts=" ++ named (Dict.keys (Dict.diff run_.joined predicted))
        , "onlyPredictedParts=" ++ named (Dict.keys (Dict.diff predicted run_.joined))
        ]


{-| The lines `FACTS partial=` and `FACTS partialRound=` of a run, `FACTS partialOutput=` for the whole output if the run made it, and
`FACTS partialMissed=` after each round that asked for something it did not have, with the first twelve of these.
-}
summaryOf : Start -> Ended -> List String
summaryOf begun run_ =
    let
        ms : List ( String, Int ) -> String
        ms times =
            String.join "," (List.map (\( label, t ) -> String.replace " " "-" label ++ ":" ++ String.fromInt t) (List.reverse times))

        total : List ( String, Int ) -> Int
        total =
            List.foldl (Tuple.second >> (+)) 0

        roundLine : Round -> String
        roundLine round =
            String.join " "
                [ "partialRound=" ++ String.fromInt round.number
                , "parts=" ++ String.fromInt (List.length round.joined)
                , "own=" ++ String.fromInt round.owned
                , "ring=" ++ String.fromInt round.ring
                , "nodes=" ++ String.fromInt round.nodes
                , "missed=" ++ String.fromInt (List.length round.missed)
                , "made=" ++ String.fromInt (List.length round.parts)
                , "joins=" ++ String.fromInt (List.length round.joins)
                , "loads=" ++ String.fromInt (List.length round.asked)
                , "partsRead=" ++ String.fromInt round.read.parts
                , "rowsRead=" ++ String.fromInt round.read.specs
                , "ms=" ++ String.fromInt (total round.times)
                , "steps=" ++ ms round.times
                ]

        -- What ended a round that no part joined after says which step should have asked for it earlier.
        missedLine : Round -> List String
        missedLine round =
            if List.isEmpty round.missed then
                []

            else
                [ "partialMissed=" ++ String.fromInt (List.length round.missed) ++ " what=" ++ String.replace " " "-" (String.join ";" (List.take 12 round.missed)) ]

        reasons : String
        reasons =
            Dict.toList run_.reasons |> List.map (\( reason, n ) -> reason ++ ":" ++ String.fromInt n) |> String.join ","
    in
    String.join " "
        [ "partial=1"
        , "gaveUp=" ++ Maybe.withDefault "no" run_.gaveUp
        , "rounds=" ++ String.fromInt (List.length run_.rounds)
        , "parts=" ++ String.fromInt (Dict.size run_.joined)
        , "of=" ++ String.fromInt (List.length begun.prior.index.parts)
        , "specs=" ++ String.fromInt run_.specs
        , "ofSpecs=" ++ String.fromInt (Array.length begun.prior.program.names)
        , "kept=" ++ String.fromInt (begun.from - begun.given)
        , "unreadable=" ++ String.fromInt (Dict.size begun.tables.damaged)
        , "why="
            ++ (if reasons == "" then
                    "none"

                else
                    reasons
               )
        , "startMs=" ++ String.fromInt (total begun.times)
        , "start=" ++ ms begun.times
        , "roundsMs=" ++ String.fromInt (List.foldl (\round n -> n + total round.times) 0 run_.rounds)
        ]
        :: List.concatMap (\round -> roundLine round :: missedLine round) run_.rounds
        ++ (case run_.output of
                Just output ->
                    [ String.join " "
                        [ "partialOutput=1"
                        , "units=" ++ String.fromInt (Dict.size output.fragments)
                        , "replayed=" ++ String.fromInt output.replayed
                        , "generated=" ++ String.fromInt output.generated
                        , "descriptorPool=" ++ output.pool
                        , "bytes=" ++ String.fromInt (Bytes.width output.bytes)
                        , "ms=" ++ String.fromInt output.ms
                        ]
                    ]

                Nothing ->
                    []
           )


{-| Returns the parts of a round whose file is not the one that the index of the build names.
-}
differingFrom : Parts.Index -> Round -> List Made
differingFrom index last =
    let
        files : Dict String String
        files =
            Dict.fromList (List.map (\part -> ( part.label, part.file )) index.parts)
    in
    List.filter (\part -> Maybe.withDefault part.file (Dict.get part.label files) /= part.file) last.parts


{-| Compares the parts of the last round with what the build wrote. Returns what differs first, if anything does.
-}
compared : Store -> Start -> Ended -> Round -> Set String -> Parts.Index -> Task Never (Maybe String)
compared store begun run_ last predicted index =
    let
        files : Dict String String
        files =
            Dict.fromList (List.map (\part -> ( part.label, part.file )) index.parts)

        before : Dict String String
        before =
            Dict.fromList (List.map (\part -> ( part.label, part.file )) begun.prior.index.parts)

        made : Dict String Made
        made =
            Dict.fromList (List.map (\part -> ( part.label, part )) last.parts)

        joined : Set String
        joined =
            Set.fromList (Dict.keys run_.joined)

        -- A part that joined and that neither build has was only a place where something could have been.
        gone : List String
        gone =
            List.filter (\label -> Set.member label joined && not (Dict.member label made)) (Dict.keys files)

        extra : List String
        extra =
            List.filter (\label -> not (Dict.member label files)) (Dict.keys made)

        differing : List Made
        differing =
            differingFrom index last

        changedOutside : List String
        changedOutside =
            Dict.merge
                (\label _ acc -> label :: acc)
                (\label a b acc ->
                    if a == b then
                        acc

                    else
                        label :: acc
                )
                (\label _ acc -> label :: acc)
                before
                files
                []
                |> List.filter (\label -> not (Set.member label joined))
    in
    case ( ( gone, extra ), ( differing, changedOutside ) ) of
        ( ( label :: _, _ ), _ ) ->
            Task.succeed (Just ("the build has a part that joined and that the partial run did not make: " ++ label))

        ( ( _, label :: _ ), _ ) ->
            Task.succeed (Just ("the partial run made a part that the build has not: " ++ label))

        ( _, ( part :: _, _ ) ) ->
            Task.map2
                (\read reads ->
                    Just
                        (String.concat
                            [ "the partial run made other facts for "
                            , String.fromInt (List.length differing)
                            , " parts, "
                            , String.join " " (List.take 8 (List.map .label differing))
                            , ". "
                            , differenceOf part.label part.part (Result.toMaybe read |> Maybe.andThen List.head)
                            , ". "
                            , reads
                            , ". "

                            -- What each part asks for is in its segment of the index, and the answers about types, layouts and members are in its tables.
                            , Maybe.withDefault "The rows of the index and what the parts ask for are those of the build" (rowsDiffer last index)
                            , ". "
                            , Maybe.withDefault "The tables of the index are those of the build" (tablesDiffer (Maybe.map Assemble.tablesOf last.index) index)
                            ]
                        )
                )
                (Files.readParts store (List.filter (\row -> row.label == part.label) index.parts))
                (readsDiffer store index part)

        ( _, ( _, label :: _ ) ) ->
            Task.succeed
                (Just
                    ("the partial run wrongly called a part unchanged, which did not join and is not the file that it was: "
                        ++ label
                        ++ (if Set.member label predicted then
                                " (the prediction from the facts of the build joins it)"

                            else
                                ""
                           )
                    )
                )

        _ ->
            case firstOf [ \() -> rowsDiffer last index, \() -> keptRowsDiffer begun joined index, \() -> tablesDiffer (Maybe.map Assemble.tablesOf last.index) index ] of
                Just what ->
                    Task.succeed (Just what)

                Nothing ->
                    unitsDiffer store (Maybe.withDefault Dict.empty (Maybe.map .fragments run_.output)) last.parts


{-| Says which of the reads that a part of the run made of the specializations of other parts had another answer than the build has for them. The answers
of the build are the hashes in the files of the parts that it wrote.
-}
readsDiffer : Store -> Parts.Index -> Made -> Task Never String
readsDiffer store index part =
    let
        asked : Set String
        asked =
            Set.fromList (List.map .part part.part.asks)

        rows : List Parts.PartRow
        rows =
            List.filter (\row -> Set.member row.label asked) index.parts

        most : Int
        most =
            64

        kindsOf : Parts.Offers -> Parts.Offers -> String
        kindsOf ours theirs =
            List.filterMap
                (\( kind, field ) ->
                    if field ours == field theirs then
                        Nothing

                    else
                        Just kind
                )
                [ ( "what the choice of representations sees", .source )
                , ( "what the inliner sees", .inline )
                , ( "what global optimization sees", .optimize )
                , ( "what code generation sees", .emit )
                ]
                |> String.join " and "
    in
    Files.readParts store (List.take most rows)
        |> Task.map
            (\read ->
                case read of
                    Err reason ->
                        "The parts that it asks cannot be read: " ++ reason

                    Ok parts ->
                        let
                            offered : Dict Name Parts.Offers
                            offered =
                                List.foldl
                                    (\full acc -> List.foldl (\( name, spec ) -> Dict.insert name spec.offers) acc (List.map2 Tuple.pair full.names full.specs))
                                    Dict.empty
                                    parts

                            other : List String
                            other =
                                List.filterMap
                                    (\saw ->
                                        case Dict.get saw.name offered of
                                            Just offers ->
                                                if offers == saw.offers then
                                                    Nothing

                                                else
                                                    Just (saw.symbol ++ " (" ++ kindsOf saw.offers offers ++ ")")

                                            Nothing ->
                                                if List.length rows > most || List.length rows /= Set.size asked then
                                                    Nothing

                                                else
                                                    Just (saw.symbol ++ " (the build has it in none of the parts that were asked)")
                                    )
                                    part.saw
                        in
                        case other of
                            [] ->
                                "Every read of a specialization of another part had the answer that the build has (" ++ String.fromInt (List.length part.saw) ++ " reads)"

                            _ ->
                                String.fromInt (List.length other)
                                    ++ " of "
                                    ++ String.fromInt (List.length part.saw)
                                    ++ " reads of specializations of other parts had another answer than the build has: "
                                    ++ String.join ", " (List.take 8 other)
            )


{-| Says where the file of a part that the run made differs first from the one that the build wrote.
-}
differenceOf : String -> Parts.Part -> Maybe Parts.Part -> String
differenceOf label ours maybeTheirs =
    case maybeTheirs of
        Nothing ->
            label ++ ": the file of the build cannot be read"

        Just theirs ->
            let
                kinds : List ( String, Parts.SpecRows -> Maybe Parts.Stored )
                kinds =
                    [ ( "source", .source ), ( "inline", .inline ), ( "optimize", .optimize ), ( "closures", .closures ), ( "emit", .emit ), ( "adds", .adds ), ( "graph", .graph ), ( "chain", .chain ) ]

                saidIn : Parts.Part -> Dict String (List ( String, Name ))
                saidIn part =
                    let
                        source : Program.Source
                        source =
                            Program.sourceOf part

                        names : Array Name
                        names =
                            Array.fromList part.names

                        listed : List Int -> Name
                        listed positions =
                            Parts.nameOf (String.join "," (List.map (\i -> Maybe.withDefault ( 0, 0 ) (Array.get i names) |> (\( a, b ) -> String.fromInt a ++ "." ++ String.fromInt b)) positions))

                        hashes : List Name
                        hashes =
                            Program.said source (List.concatMap (\spec -> List.map (\( _, field ) -> field spec) kinds) part.specs)
                    in
                    List.foldl
                        (\spec ( acc, rest ) ->
                            ( Dict.insert spec.symbol
                                (List.map2 (\( kind, _ ) hash -> ( kind, hash )) kinds rest
                                    ++ [ ( "slice", Parts.nameOf spec.slice )
                                       , ( "what the choice of representations sees", spec.offers.source )
                                       , ( "what the inliner sees", spec.offers.inline )
                                       , ( "what global optimization sees", spec.offers.optimize )
                                       , ( "what code generation sees", spec.offers.emit )
                                       , ( "before", listed spec.before )
                                       , ( "inlined", listed spec.inlined )
                                       , ( "final", listed spec.final )
                                       , ( "stamped", listed spec.stamped )
                                       , ( "copies", listed spec.copies )
                                       , ( "called", listed spec.called )
                                       ]
                                )
                                acc
                            , List.drop (List.length kinds) rest
                            )
                        )
                        ( Dict.empty, hashes )
                        part.specs
                        |> Tuple.first

                first : List String
                first =
                    Dict.merge
                        (\symbol _ acc -> (symbol ++ " is only in the partial run") :: acc)
                        (\symbol a b acc -> List.concat (List.map2 (differs symbol) a b) ++ acc)
                        (\symbol _ acc -> (symbol ++ " is only in the build") :: acc)
                        (saidIn ours)
                        (saidIn theirs)
                        []

                differs : String -> ( String, Name ) -> ( String, Name ) -> List String
                differs symbol ( kind, x ) ( _, y ) =
                    if x == y then
                        []

                    else
                        [ kind ++ " of " ++ symbol ]

                asksOf : Parts.Part -> List ( String, Name )
                asksOf part =
                    List.map (\ask -> ( ask.part, ask.values )) part.asks

                others : List ( String, Bool )
                others =
                    [ ( "the key of the unit", ours.unit == theirs.unit )
                    , ( "which parts it asks", List.map Tuple.first (asksOf ours) == List.map Tuple.first (asksOf theirs) )
                    , ( "the answers of "
                            ++ String.join " "
                                (List.take 4
                                    (List.filterMap identity
                                        (List.map2
                                            (\a b ->
                                                if a == b then
                                                    Nothing

                                                else
                                                    Just (Tuple.first a)
                                            )
                                            (asksOf ours)
                                            (asksOf theirs)
                                        )
                                    )
                                )
                      , asksOf ours == asksOf theirs
                      )
                    , ( "its layouts", ours.layoutsHash == theirs.layoutsHash )
                    , ( "the hoisted constants", ours.hoisted == theirs.hoisted )
                    , ( "the tables", List.length ours.erasures == List.length theirs.erasures && List.length ours.tested == List.length theirs.tested && List.length ours.members == List.length theirs.members && List.length ours.through == List.length theirs.through )
                    ]
            in
            label
                ++ ": "
                ++ String.join ", "
                    (List.take 6 (List.reverse first)
                        ++ List.filterMap
                            (\( what, same ) ->
                                if same then
                                    Nothing

                                else
                                    Just what
                            )
                            others
                    )


{-| Says which row of the index the partial run made otherwise than the build, among the rows of the specializations of its parts.
-}
rowsDiffer : Round -> Parts.Index -> Maybe String
rowsDiffer last index =
    case last.index of
        Nothing ->
            Nothing

        Just ours ->
            indexRowsDiffer "the partial run made another row of the index" ours index (Set.fromList (List.map .label last.parts))


{-| Says which row of the index is not the same in two indexes, among the rows of the specializations of the parts with these labels. The rows are compared
by what they say and not by the positions that they have in the tables of their index. `what` begins the answer.
-}
indexRowsDiffer : String -> Parts.Index -> Parts.Index -> Set String -> Maybe String
indexRowsDiffer what ours theirs labels =
    let
        bytesIn : Parts.Index -> Dict String Bytes
        bytesIn from =
            List.foldl
                (\( part, rows ) acc ->
                    if Set.member part.label labels then
                        Dict.insert part.label rows acc

                    else
                        acc
                )
                Dict.empty
                (List.map2 Tuple.pair from.parts from.rows)

        -- The parts of which the two do not have the same bytes. Only their rows are read.
        other : Set String
        other =
            Dict.merge
                (\label _ -> Set.insert label)
                (\label a b acc ->
                    if Rows.hashOf a == Rows.hashOf b then
                        acc

                    else
                        Set.insert label acc
                )
                (\label _ -> Set.insert label)
                (bytesIn ours)
                (bytesIn theirs)
                Set.empty

        rowsIn : Parts.Index -> Dict Name (List ( String, Name ))
        rowsIn from =
            Dict.foldl
                (\label bytes acc ->
                    case ( Set.member label other, IndexFile.decodeSegment bytes ) of
                        ( True, Just segment ) ->
                            let
                                source : Program.Source
                                source =
                                    Program.sourceOf segment

                                hashes : { strings : Array Name, rows : Array Name }
                                hashes =
                                    Hashes.tableOf segment.strings segment.rows

                                links : Hashes.Links
                                links =
                                    { stringOf = Hashes.digestIn hashes.strings, rowOf = Hashes.digestIn hashes.rows, nameOf = \i -> Maybe.withDefault ( 0, 0 ) (source.nameAt i), closureOf = \i -> Maybe.withDefault "" (source.stringAt i) }
                            in
                            List.foldl
                                (\( name, row ) ->
                                    Dict.insert name
                                        (( label, name )
                                            :: ( "home", Parts.nameOf row.home )
                                            :: ( "name", Parts.nameOf row.name )
                                            :: ( "shows", Parts.nameOf (String.fromInt row.shows) )
                                            :: Program.saidOfRow links row
                                        )
                                )
                                acc
                                (List.map2 Tuple.pair segment.names segment.specs)

                        ( True, Nothing ) ->
                            Dict.insert ( 0, 0 ) [ ( label, ( 0, 0 ) ), ( "rows that cannot be read", Parts.nameOf (Rows.hashOf bytes) ) ] acc

                        ( False, _ ) ->
                            acc
                )
                Dict.empty
                (bytesIn from)

        differing : ( String, Name ) -> ( String, Name ) -> List String
        differing ( kind, x ) ( _, y ) =
            if x == y then
                []

            else
                [ kind ]

        problem : String -> List ( String, Name ) -> Maybe String -> Maybe String
        problem which row acc =
            case acc of
                Nothing ->
                    Just (what ++ ": " ++ which ++ " in " ++ Maybe.withDefault "" (Maybe.map Tuple.first (List.head row)))

                Just _ ->
                    acc
    in
    if Set.isEmpty other then
        Nothing

    else
        Dict.merge
            (\_ row -> problem "one that the build has not" row)
            (\_ a b acc ->
                if a == b then
                    acc

                else
                    problem (String.join " " (List.concat (List.map2 differing a b))) a acc
            )
            (\_ row -> problem "one that only the build has" row)
            (rowsIn ours)
            (rowsIn theirs)
            Nothing
            |> (\found ->
                    case found of
                        Just _ ->
                            found

                        Nothing ->
                            -- The rows say the same, and the segments are not the same bytes: what a part asks for is another thing, or the bytes are.
                            case List.filterMap (\label -> asksDiffer label (Dict.get label (bytesIn ours)) (Dict.get label (bytesIn theirs))) (Set.toList other) of
                                first :: _ ->
                                    Just (what ++ ": " ++ first)

                                [] ->
                                    Just (what ++ ": the bytes of the rows in " ++ String.join " " (List.take 4 (Set.toList other)))
               )


{-| Says what a part asks for in one segment of the index and not in the same way in another, by the kinds of ask with how many there are of each.
-}
asksDiffer : String -> Maybe Bytes -> Maybe Bytes -> Maybe String
asksDiffer label ours theirs =
    let
        counted : String -> List a -> List a -> Maybe String
        counted kind a b =
            if a == b then
                Nothing

            else
                Just (kind ++ " (" ++ String.fromInt (List.length a) ++ " here, " ++ String.fromInt (List.length b) ++ " in the build)")
    in
    case ( Maybe.andThen IndexFile.asksIn ours, Maybe.andThen IndexFile.asksIn theirs ) of
        ( Just a, Just b ) ->
            case
                List.filterMap identity
                    [ counted "types" a.types b.types
                    , counted "layouts" a.layouts b.layouts
                    , counted "members" a.members b.members
                    , counted "fits" a.fits b.fits
                    , counted "early" a.early b.early
                    , counted "late" a.late b.late
                    , counted "lost" (List.repeat a.lost ()) (List.repeat b.lost ())
                    ]
            of
                [] ->
                    Nothing

                kinds ->
                    Just ("what " ++ label ++ " asks for: " ++ String.join ", " kinds)

        _ ->
            Nothing


{-| Says what the index of the build has for the parts that did not join that the index of the last build had not: a build that makes only the parts
that joined keeps the rows of the others as they are.
-}
keptRowsDiffer : Start -> Set String -> Parts.Index -> Maybe String
keptRowsDiffer begun joined index =
    indexRowsDiffer "the build made another row of the index for a part that did not join in the partial run"
        begun.prior.index
        index
        (Set.fromList (List.filter (\label -> not (Set.member label joined)) (List.map .label index.parts)))


{-| Says which table of the whole program the build has otherwise in its index than the partial run made it, in its last round or at its start.
-}
tablesDiffer : Maybe Assemble.IndexTables -> Parts.Index -> Maybe String
tablesDiffer ours index =
    case ours of
        Nothing ->
            Just "the partial run did not make the tables of the whole program"

        Just tables ->
            Assemble.tablesDiffer tables (Assemble.tablesOf index)
                |> Maybe.map (\which -> "the partial run made another table of the index: " ++ which)


{-| Says which unit of the last round has other bytes in the store of the build. `fragments` has the hash of the bytes that the run has for each unit.
-}
unitsDiffer : Store -> Dict String String -> List Made -> Task Never (Maybe String)
unitsDiffer store fragments parts =
    List.foldl
        (\part ->
            Task.andThen
                (\acc ->
                    case ( acc, Dict.get part.label fragments ) of
                        ( Nothing, Just hash ) ->
                            Store.readEntry store Store.UnitEntry part.part.unit UnitRecord.decode
                                |> Task.map
                                    (\found ->
                                        case found of
                                            Store.Found record ->
                                                if record.fragment == hash then
                                                    Nothing

                                                else
                                                    Just ("the partial run made other bytes for the unit " ++ part.label)

                                            _ ->
                                                Just ("the build has no unit with the key that the partial run made for " ++ part.label)
                                    )

                        _ ->
                            Task.succeed acc
                )
        )
        (Task.succeed Nothing)
        parts



-- ====== THE LOG ======


{-| Returns what the run read and made, a line for each: the parts of each round with why they joined after it, what was asked for and not loaded, each part
that was made with the hash of its file, the key and the bytes of its unit, for each part that it asks the hash of the answers, and how many types, layouts
and members it asks for. The parts of the last round also have a line for each specialization of another part that they asked for, with the step that
asked and a hash of the answer, and a line for each type, layout and member that they asked for, with the answer. Then each part that joined with its round and the reason, and the same of the prediction from the facts of the build
(`predicted`).
-}
logOf : Ended -> Maybe (Dict String ( Int, String )) -> String
logOf run_ maybePredicted =
    let
        here : Dict String ( Int, String )
        here =
            Dict.map (\label round -> ( round, Maybe.withDefault "" (Dict.get label run_.why) )) run_.joined

        said : ( Int, String ) -> String
        said ( round, reason ) =
            String.fromInt round ++ " (" ++ reason ++ ")"

        fragments : Dict String String
        fragments =
            Maybe.withDefault Dict.empty (Maybe.map .fragments run_.output)

        joinedLines : List String
        joinedLines =
            Dict.merge
                (\label a acc -> ("joined " ++ label ++ " round " ++ said a ++ " predicted never") :: acc)
                (\label a b acc -> ("joined " ++ label ++ " round " ++ said a ++ " predicted " ++ said b) :: acc)
                (\label b acc -> ("joined " ++ label ++ " round never predicted " ++ said b) :: acc)
                here
                (Maybe.withDefault Dict.empty maybePredicted)
                []
                |> List.reverse

        lastNumber : Int
        lastNumber =
            Maybe.withDefault 0 (Maybe.map .number run_.last)

        wide : Name -> String
        wide ( a, b ) =
            String.fromInt a ++ "." ++ String.fromInt b

        ofRound : Round -> List String
        ofRound round =
            let
                at : String
                at =
                    "round " ++ String.fromInt round.number ++ " "

                reads : Made -> List String
                reads part =
                    if round.number == lastNumber then
                        List.map
                            (\read ->
                                at
                                    ++ "read "
                                    ++ part.label
                                    ++ " of "
                                    ++ read.symbol
                                    ++ (if read.early then
                                            " early"

                                        else
                                            ""
                                       )
                                    ++ (if read.late then
                                            " late"

                                        else
                                            ""
                                       )
                                    ++ " answer "
                                    ++ wide (answerOf read)
                            )
                            part.saw
                            ++ List.map (\( key, answer ) -> at ++ "read " ++ part.label ++ " of type " ++ wide key ++ " answer " ++ wide answer) part.answers.types
                            ++ List.map (\( key, answer ) -> at ++ "read " ++ part.label ++ " of layout " ++ wide key ++ " answer " ++ wide answer) part.answers.layouts
                            ++ List.map (\( member, origin ) -> at ++ "read " ++ part.label ++ " of member " ++ String.fromInt member ++ " answer " ++ origin) part.answers.members

                    else
                        []
            in
            List.map (\label -> at ++ "has " ++ label) round.joined
                ++ List.map (\what -> at ++ "missed " ++ what) round.missed
                ++ List.concatMap
                    (\part ->
                        (at ++ "made " ++ part.label ++ " file " ++ part.file ++ " key " ++ part.part.unit ++ " bytes " ++ Maybe.withDefault "-" (Dict.get part.label fragments))
                            :: (at
                                    ++ "read "
                                    ++ part.label
                                    ++ " types "
                                    ++ String.fromInt (List.length part.asks.types)
                                    ++ " layouts "
                                    ++ String.fromInt (List.length part.asks.layouts)
                                    ++ " members "
                                    ++ String.fromInt (List.length part.asks.members)
                                    ++ " fits "
                                    ++ String.fromInt (List.length part.asks.fits)
                                    ++ " without a place "
                                    ++ String.fromInt part.asks.lost
                               )
                            :: List.map
                                (\ask ->
                                    at ++ "read " ++ part.label ++ " asks " ++ ask.part ++ " names " ++ String.fromInt (List.length ask.names) ++ " answers " ++ wide ask.values
                                )
                                part.part.asks
                            ++ reads part
                    )
                    round.parts
                ++ List.map (\( reason, label ) -> at ++ "joins " ++ label ++ " (" ++ reason ++ ")") round.joins
                ++ List.map (\specId -> at ++ "loads " ++ String.fromInt specId) round.asked
    in
    String.join "\n" (List.concatMap ofRound run_.rounds ++ joinedLines ++ [ "ended " ++ Maybe.withDefault "done" run_.gaveUp ]) ++ "\n"


{-| Returns one hash of what a part was told of a specialization that it asked for.
-}
answerOf : Assemble.Saw -> Name
answerOf read =
    Parts.nameOf
        (String.join ","
            (List.map (\( a, b ) -> String.fromInt a ++ "." ++ String.fromInt b) [ read.offers.source, read.offers.inline, read.offers.optimize, read.offers.emit ])
        )
