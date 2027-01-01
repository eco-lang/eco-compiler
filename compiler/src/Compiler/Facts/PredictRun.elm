module Compiler.Facts.PredictRun exposing (Before, before, Report, run)

{-| Runs the prediction of what an edit changes (`Compiler.Facts.Predict`) in a build that makes everything all the same, and checks it against
what the build made. This is what `names.facts` does with the values `predict` and `verify`. It is for tests: it costs the time of the prediction and
of reading both indexes and the files that differ.

The new facts of a part come from one place, `freshFrom`. Here that is the files that this build has written. A build that leaves work out gets them from
running the passes on these parts, and nothing else here has to change for that.

@docs Before, before, Report, run

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Compiler.Config as Config
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.Files as Files
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part, Stored)
import Compiler.Facts.Predict as Predict exposing (Prior, State)
import Compiler.Facts.Program as Program exposing (Program)
import Compiler.Facts.IndexFile as IndexFile
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Store exposing (Store)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Solver.StateChanges as StateChanges
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Set exposing (Set)
import Task exposing (Task)
import Time


{-| What was there before the build, or why it is of no use. `unnamed` are the specializations of this build whose global had one that the state file has no name
of. The times are in milliseconds.
-}
type alias Before =
    { prior : Result String Prior
    , unnamed : List ( String, Mono.Global )
    , readMs : Int
    , compareMs : Int
    }


timed : (() -> Task Never a) -> Task Never ( a, Int )
timed f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed ()
                    |> Task.andThen f
                    |> Task.andThen (\a -> Time.now |> Task.map (\t1 -> ( a, Time.posixToMillis t1 - Time.posixToMillis t0 )))
            )


{-| Reads the index of the last build, before this one writes its own, and compares the state files. `state` and `definitions` are the files that
the build has read, and `now` the state file that it leaves. `left` are the nodes that the monomorphizer left in the state file, which the graph does not have.
-}
before : Store -> String -> { state : Maybe Bytes, definitions : Maybe Bytes, now : Maybe Bytes, left : SpecState.Left } -> Mono.MonoGraph -> Task Never Before
before store key files (Mono.MonoGraph g) =
    let
        isOf : String -> Maybe Bytes -> Bool
        isOf hash bytes =
            Maybe.map Slices.hashBytes bytes == Just hash

        read : Task Never (Result String ( Index, Program.Program ))
        read =
            Files.readIndex store key
                |> Task.andThen
                    (\found ->
                        case found of
                            Err reason ->
                                Task.succeed (Err reason)

                            Ok index ->
                                if not (isOf index.state files.state) then
                                    Task.succeed (Err "other-state-file")

                                else if not (isOf index.definitions files.definitions) then
                                    Task.succeed (Err "other-definitions-file")

                                else
                                    Task.succeed (Result.fromMaybe "damaged-index" (Maybe.map (Tuple.pair index) (Program.fromIndex index)))
                    )

        changesNow : () -> Result String StateChanges.Changes
        changesNow () =
            case ( files.state, files.now ) of
                ( Just old, Just new ) ->
                    Result.fromMaybe "damaged-state-file" (StateChanges.between old new)

                _ ->
                    Err "no-state-file"

        unnamedOf : List Mono.Global -> List ( String, Mono.Global )
        unnamedOf globals =
            if List.isEmpty globals then
                []

            else
                Array.foldl
                    (\entry ( specId, acc ) ->
                        ( specId + 1
                        , case entry of
                            Just global ->
                                if List.member global globals && ((Array.get specId g.nodes |> Maybe.andThen identity) /= Nothing || SpecState.isLeft files.left specId) then
                                    ( StableNames.symbolOf g.registry specId, global ) :: acc

                                else
                                    acc

                            Nothing ->
                                acc
                        )
                    )
                    ( 0, [] )
                    (Registry.globals g.registry)
                    |> Tuple.second
    in
    timed (\() -> read)
        |> Task.andThen
            (\( found, readMs ) ->
                timed
                    (\() ->
                        Task.succeed
                            (Result.andThen
                                (\( index, program ) ->
                                    Result.map
                                        (\changes -> { index = index, program = program, changes = changes })
                                        (changesNow ())
                                )
                                found
                            )
                    )
                    |> Task.map
                        (\( prior, compareMs ) ->
                            { prior = prior
                            , unnamed = Result.withDefault [] (Result.map (.changes >> .globals >> unnamedOf) prior)
                            , readMs = readMs
                            , compareMs = compareMs
                            }
                        )
            )


{-| What came of it: a line for `--stats`, what was wrong with the prediction, if anything was, and the parts that it joined, each with its round and the
reason, if there was one.
-}
type alias Report =
    { line : String
    , wrong : Maybe String
    , joined : Maybe (Dict String ( Int, String ))
    }


{-| Returns the parts that joined, each with its round and the reason.
-}
joinedIn : Predict.State -> Dict String ( Int, String )
joinedIn state =
    Dict.map (\label round -> ( round, Maybe.withDefault "" (Dict.get label state.why) )) state.joined


{-| Predicts, given what this build knows of the whole program, and compares the prediction with the facts that the build has written. `written` are
the bytes of the index that it wrote. When the index of another build is in its place by now, nothing is compared, and the line says so
(`Files.readIndexOf`).
-}
run : Config.EcoConfig -> Store -> String -> Bytes -> Assemble.Whole -> Before -> Task Never Report
run config store key written whole earlier =
    case earlier.prior of
        Err reason ->
            Task.succeed { line = "predicted=0 reason=" ++ reason, wrong = Nothing, joined = Nothing }

        Ok prior ->
            Files.readIndexOf store key written
                |> Task.andThen
                    (\found ->
                        case found of
                            Err "another-index" ->
                                Task.succeed { line = "predicted=0 reason=another-index", wrong = Nothing, joined = Nothing }

                            Err reason ->
                                Task.succeed { line = "predicted=0 reason=" ++ reason, wrong = Just ("the facts that were written cannot be read: " ++ reason), joined = Nothing }

                            Ok index ->
                                timed (\() -> Task.succeed (Predict.start whole earlier.unnamed prior))
                                    |> Task.andThen (\( state, startMs ) -> rounds config store whole prior index startMs state)
                                    |> Task.andThen (\ended -> check config store earlier prior index ended)
                    )


{-| How the prediction ended. After `too-many` and `fifth-round` it goes on, although a build that leaves work out would redo everything.
-}
type alias Ended =
    { state : State
    , gaveUp : Maybe String
    , startMs : Int
    , oldMs : Int
    , roundsMs : Int
    }


rounds : Config.EcoConfig -> Store -> Assemble.Whole -> Prior -> Index -> Int -> State -> Task Never Ended
rounds config store whole prior index startMs first =
    let
        go : Maybe String -> State -> Int -> Int -> Task Never Ended
        go gaveUp state oldMs roundsMs =
            if List.isEmpty state.waiting then
                Task.succeed { state = state, gaveUp = gaveUp, startMs = startMs, oldMs = oldMs, roundsMs = roundsMs }

            else
                timed (\() -> Files.readParts store (rowsOf state.waiting prior.index))
                    |> Task.andThen
                        (\( old, ms ) ->
                            freshFrom store index state.waiting
                                |> Task.andThen
                                    (\new ->
                                        case Result.map2 (\a b -> { old = a, piece = b }) old new of
                                            Err reason ->
                                                stopped (Predict.givenUpText (Predict.Untrusted reason)) state

                                            Ok added ->
                                                timed
                                                    (\() ->
                                                        let
                                                            compared : Predict.Compared
                                                            compared =
                                                                Predict.compare whole added state
                                                        in
                                                        -- The files of parts that did not join, by which the step settles what is said anew of a member of a lambda
                                                        -- set. One that cannot be read settles nothing.
                                                        Files.readParts store (rowsOf (Predict.wants compared) prior.index)
                                                            |> Task.map (\files -> Predict.stepWith config whole added compared (Result.withDefault [] files) state)
                                                    )
                                                    |> Task.andThen
                                                        (\( outcome, stepMs ) ->
                                                            case outcome of
                                                                Predict.More next ->
                                                                    go gaveUp next (oldMs + ms) (roundsMs + stepMs)

                                                                Predict.Done last ->
                                                                    go gaveUp last (oldMs + ms) (roundsMs + stepMs)

                                                                Predict.GiveUp reason last ->
                                                                    if reason == Predict.TooMany || reason == Predict.FifthRound then
                                                                        -- Only not worth it. The check can still say whether it was right.
                                                                        go (Just (Maybe.withDefault (Predict.givenUpText reason) gaveUp)) last (oldMs + ms) (roundsMs + stepMs)

                                                                    else
                                                                        stopped (Predict.givenUpText reason) last
                                                        )
                                    )
                        )

        stopped : String -> State -> Task Never Ended
        stopped reason state =
            Task.succeed { state = state, gaveUp = Just reason, startMs = startMs, oldMs = 0, roundsMs = 0 }
    in
    go Nothing first 0 0


{-| Gives the new facts of these parts. A part that is not in the index is gone.
-}
freshFrom : Store -> Index -> List String -> Task Never (Result String Program.Piece)
freshFrom store index labels =
    let
        wanted : Set String
        wanted =
            Set.fromList labels

        segments : Maybe (Dict String Parts.Segment)
        segments =
            List.foldl
                (\( part, rows ) acc ->
                    if Set.member part.label wanted then
                        Maybe.map2 (Dict.insert part.label) (IndexFile.decodeSegment rows) acc

                    else
                        acc
                )
                (Just Dict.empty)
                (List.map2 Tuple.pair index.parts index.rows)
    in
    case segments of
        Just read ->
            Files.readParts store (rowsOf labels index)
                |> Task.map (Result.map (\parts -> { index = index, segments = read, parts = parts }))

        Nothing ->
            Task.succeed (Err "damaged-index")


{-| Reads the rows that an index has of each of its parts, or gives `Nothing` when those of a part cannot be read.
-}
segmentsOf : Index -> Maybe (List Parts.Segment)
segmentsOf index =
    List.foldr (\rows acc -> Maybe.map2 (::) (IndexFile.decodeSegment rows) acc) (Just []) index.rows


rowsOf : List String -> Index -> List Parts.PartRow
rowsOf labels index =
    let
        wanted : Set String
        wanted =
            Set.fromList labels
    in
    List.filter (\part -> Set.member part.label wanted) index.parts



-- ====== THE CHECK ======


{-| Compares. Every part that was not predicted must have the file that it had, which has all facts of its specializations and the key of its unit, and the
rows in the index must say the same of them. What was solved for the whole program must be what the build found.
-}
check : Config.EcoConfig -> Store -> Before -> Prior -> Index -> Ended -> Task Never Report
check config store earlier prior index ended =
    let
        filesOf : Index -> Dict String String
        filesOf of_ =
            Dict.fromList (List.map (\part -> ( part.label, part.file )) of_.parts)

        old : Dict String String
        old =
            filesOf prior.index

        new : Dict String String
        new =
            filesOf index

        changed : Set String
        changed =
            Dict.merge
                (\label _ -> Set.insert label)
                (\label a b acc ->
                    if a == b then
                        acc

                    else
                        Set.insert label acc
                )
                (\label _ -> Set.insert label)
                old
                new
                Set.empty

        predicted : Set String
        predicted =
            Set.filter (\label -> Dict.member label old || Dict.member label new) (Predict.predicted ended.state)

        missed : List String
        missed =
            Set.toList (Set.diff changed predicted)

        reasons : String
        reasons =
            Dict.toList ended.state.reasons |> List.map (\( reason, n ) -> reason ++ ":" ++ String.fromInt n) |> String.join ","

        -- For which reasons the parts joined that came out as they were: this is what the prediction names too much.
        same : String
        same =
            Set.foldl
                (\label acc ->
                    if Set.member label changed then
                        acc

                    else
                        Dict.update (Maybe.withDefault "none" (Dict.get label ended.state.why)) (\n -> Just (Maybe.withDefault 0 n + 1)) acc
                )
                Dict.empty
                predicted
                |> Dict.toList
                |> List.map (\( reason, n ) -> reason ++ ":" ++ String.fromInt n)
                |> String.join ","

        line : String
        line =
            String.join " "
                [ "predicted=1"
                , "gaveUp=" ++ Maybe.withDefault "no" ended.gaveUp
                , "parts=" ++ String.fromInt (Set.size predicted)
                , "changed=" ++ String.fromInt (Set.size changed)
                , "unchangedWhy="
                    ++ (if same == "" then
                            "none"

                        else
                            same
                       )
                , "of=" ++ String.fromInt (Dict.size new)
                , "specs=" ++ String.fromInt (Predict.size ended.state)
                , "ofSpecs=" ++ String.fromInt (List.sum (List.map .specs prior.index.parts))
                , "rounds=" ++ String.fromInt ended.state.round
                , "why="
                    ++ (if reasons == "" then
                            "none"

                        else
                            reasons
                       )
                , "readMs=" ++ String.fromInt earlier.readMs
                , "compareMs=" ++ String.fromInt earlier.compareMs
                , "startMs=" ++ String.fromInt ended.startMs
                , "oldPartsMs=" ++ String.fromInt ended.oldMs
                , "roundsMs=" ++ String.fromInt ended.roundsMs
                ]
    in
    if not (List.isEmpty ended.state.waiting) || not (List.member ended.gaveUp [ Nothing, Just "too-many", Just "fifth-round" ]) then
        Task.succeed { line = line, wrong = Nothing, joined = Nothing }

    else
        case missed of
            [] ->
                Task.succeed { line = line, wrong = wrongRows config predicted prior.index index ended.state, joined = Just (joinedIn ended.state) }

            label :: _ ->
                Task.map2
                    (\a b ->
                        { line = line
                        , wrong =
                            Just
                                (String.concat
                                    [ "wrongly called unchanged: "
                                    , String.fromInt (List.length missed)
                                    , " parts, "
                                    , String.join " " (List.take 8 missed)
                                    , ". "
                                    , differenceOf label (Result.toMaybe a |> Maybe.andThen List.head) (Result.toMaybe b |> Maybe.andThen List.head)
                                    ]
                                )
                        , joined = Just (joinedIn ended.state)
                        }
                    )
                    (Files.readParts store (rowsOf [ label ] prior.index))
                    (Files.readParts store (rowsOf [ label ] index))


{-| Says where two files of a part differ first.
-}
differenceOf : String -> Maybe Part -> Maybe Part -> String
differenceOf label maybeOld maybeNew =
    case ( maybeOld, maybeNew ) of
        ( Just old, Just new ) ->
            let
                kinds : List ( String, Parts.SpecRows -> Maybe Stored )
                kinds =
                    [ ( "source", .source ), ( "inline", .inline ), ( "optimize", .optimize ), ( "closures", .closures ), ( "emit", .emit ), ( "adds", .adds ), ( "graph", .graph ), ( "chain", .chain ) ]

                saidIn : Part -> Dict String (List ( String, Name ))
                saidIn part =
                    let
                        source : Program.Source
                        source =
                            Program.sourceOf part

                        hashes : List Name
                        hashes =
                            Program.said source (List.concatMap (\spec -> List.map (\( _, field ) -> field spec) kinds) part.specs)
                    in
                    List.foldl
                        (\spec ( acc, rest ) ->
                            ( Dict.insert spec.symbol (( "slice", Parts.nameOf spec.slice ) :: List.map2 (\( kind, _ ) hash -> ( kind, hash )) kinds rest) acc
                            , List.drop (List.length kinds) rest
                            )
                        )
                        ( Dict.empty, hashes )
                        part.specs
                        |> Tuple.first

                first : List String
                first =
                    Dict.merge
                        (\symbol _ acc -> (symbol ++ " is gone") :: acc)
                        (\symbol a b acc -> List.concat (List.map2 (differs symbol) a b) ++ acc)
                        (\symbol _ acc -> (symbol ++ " is new") :: acc)
                        (saidIn old)
                        (saidIn new)
                        []

                differs : String -> ( String, Name ) -> ( String, Name ) -> List String
                differs symbol ( kind, x ) ( _, y ) =
                    if x == y then
                        []

                    else
                        [ kind ++ " of " ++ symbol ]

                others : List ( String, Bool )
                others =
                    [ ( "the key of the unit", old.unit == new.unit )
                    , ( "what it asks for", old.asks == new.asks )
                    , ( "its layouts", old.layoutsHash == new.layoutsHash )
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

        ( Nothing, Just _ ) ->
            label ++ " is new"

        ( Just _, Nothing ) ->
            label ++ " is gone"

        ( Nothing, Nothing ) ->
            label ++ " cannot be read"


{-| Says which specialization of a part that was not predicted has another row in the index, or what was solved from the rows and is not what the build found.
-}
wrongRows : Config.EcoConfig -> Set String -> Index -> Index -> State -> Maybe String
wrongRows config predicted old new state =
    let
        rowsIn : Index -> Dict Name (List ( String, Name ))
        rowsIn index =
            List.foldl
                (\( part, segment ) acc ->
                    if Set.member part.label predicted then
                        acc

                    else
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
                        List.foldl (\( name, row ) -> Dict.insert name (( part.label, name ) :: Program.saidOfRow links row)) acc (List.map2 Tuple.pair segment.names segment.specs)
                )
                Dict.empty
                (List.map2 Tuple.pair index.parts (Maybe.withDefault [] (segmentsOf index)))

        problem : String -> List ( String, Name ) -> Maybe String -> Maybe String
        problem what row acc =
            case acc of
                Nothing ->
                    Just ("the index has other rows of a part called unchanged: " ++ what ++ " in " ++ Maybe.withDefault "" (Maybe.map Tuple.first (List.head row)))

                Just _ ->
                    acc

        rows : Maybe String
        rows =
            Dict.merge
                (\_ row -> problem "one that is gone" row)
                (\_ a b acc ->
                    if a == b then
                        acc

                    else
                        problem (String.join " " (List.concat (List.map2 differing a b))) a acc
                )
                (\_ row -> problem "a new one" row)
                (rowsIn old)
                (rowsIn new)
                Nothing

        differing : ( String, Name ) -> ( String, Name ) -> List String
        differing ( kind, x ) ( _, y ) =
            if x == y then
                []

            else
                [ kind ]
    in
    case rows of
        Just _ ->
            rows

        Nothing ->
            wrongTables config new state


{-| Says which of the tables that were solved from the rows is not that of the build.
-}
wrongTables : Config.EcoConfig -> Index -> State -> Maybe String
wrongTables config new state =
    let
        program : Program
        program =
            state.program

        reached : BitSet.BitSet
        reached =
            (Program.live (List.filterMap (Program.idOf program) new.roots) program).reached

        looping : BitSet.BitSet
        looping =
            Program.loops program

        rows : List ( Maybe Int, Parts.SpecRow )
        rows =
            List.concatMap (\segment -> List.map2 (\name row -> ( Program.idOf program name, row )) segment.names segment.specs) (Maybe.withDefault [] (segmentsOf new))

        firstOf : String -> (Int -> Parts.SpecRow -> Bool) -> Maybe String
        firstOf what same =
            List.filter
                (\( maybeId, row ) ->
                    case maybeId of
                        Just id ->
                            not (same id row)

                        Nothing ->
                            True
                )
                rows
                |> List.head
                |> Maybe.map (\( _, row ) -> what ++ " solved from the rows is not that of the build, for " ++ row.home ++ " " ++ row.name)

        decisions : Maybe String
        decisions =
            case Program.decided config { starts = List.filterMap Tuple.first rows, asked = [] } program of
                Err reason ->
                    Just ("a decision cannot be made from the rows: " ++ reason)

                Ok found ->
                    firstOf "what code generation decides," (\id row -> Maybe.andThen identity (Dict.get id found) == row.decided)

        buckets : Maybe String
        buckets =
            if Program.bucketCounts reached program == Dict.fromList new.buckets then
                Nothing

            else
                Just "the number of units of a module solved from the rows is not that of the build"
    in
    [ firstOf "whether it is in the program," (\id row -> BitSet.member id reached == row.live)
    , firstOf "whether it is in a cycle of calls," (\id row -> BitSet.member id looping == row.loops)
    , buckets
    , decisions
    ]
        |> List.filterMap identity
        |> List.head
