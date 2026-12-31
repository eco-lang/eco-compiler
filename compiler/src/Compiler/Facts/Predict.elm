module Compiler.Facts.Predict exposing
    ( Prior, State, start, startBefore, again, Added, step, Outcome(..), GivenUp(..), givenUpText
    , Join, join, predicted, size
    )

{-| Says which parts of the program an edit can have changed, from the facts of the last build (`Compiler.Facts.Parts`) and the state of this one after the
monomorphizer (steps 6, 7 and 9 of the design in plans/per-module-work-skipping.md).

It starts with the parts that the monomorphizer made something else for. Then it goes in rounds. For the parts that joined, the caller hands in their new
facts, and `step` compares these with the old ones, solves again what depends on the whole program, and finds the parts that ask for
something that changed. These join, and there is another round, until nothing joins.

A part that never joined asks for nothing that changed, so its facts and its unit are those of the last build.

@docs Prior, State, start, startBefore, again, Added, step, Outcome, GivenUp, givenUpText
@docs Join, join, predicted, size

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Facts.Assemble exposing (Whole)
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part, Stored)
import Compiler.Facts.Program as Program exposing (Program, Source)
import Compiler.Facts.Readers exposing (Reader, Readers)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Shapes as Shapes
import Compiler.Facts.Types as Types
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.Monomorphize.Solver.StateChanges exposing (Changes)
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Set exposing (Set)


{-| What is known of the last build: its index and readers, and how the state file of this build differs from the one that goes with them.
-}
type alias Prior =
    { index : Index
    , readers : Readers
    , changes : Changes
    }


{-| Why a part joined, and its label.
-}
type alias Join =
    ( String, String )


{-| Where the prediction is. `joined` are the labels of all parts that joined with the round, `why` has the reason of each, and `reasons` counts them. `changedNames` are the
specializations that the monomorphizer made anew, changed or dropped, `touched` those whose source or whose lambdas differ, and `fresh` the new facts of
all rounds.
-}
type alias State =
    { program : Program
    , readers : Array ( String, Reader )
    , prior : Prior
    , roots : List Int
    , joined : Dict String Int
    , waiting : List String
    , round : Int
    , reasons : Dict String Int
    , why : Dict String String
    , members : Set Int
    , callsChanged : Bool
    , edgesChanged : Bool
    , buckets : Dict String Int
    , changedNames : Set Name
    , touched : Set Int
    , fresh : List Part
    }


{-| Returns the parts that joined.
-}
predicted : State -> Set String
predicted state =
    Set.fromList (Dict.keys state.joined)


{-| Why everything has to be redone.
-}
type GivenUp
    = TooMany
    | NothingNew
    | FifthRound
    | TwoForms
    | Untrusted String


{-| Returns the reason in one word, and what was found where there is something to say.
-}
givenUpText : GivenUp -> String
givenUpText reason =
    case reason of
        TooMany ->
            "too-many"

        NothingNew ->
            "nothing-new"

        FifthRound ->
            "fifth-round"

        TwoForms ->
            "two-forms"

        Untrusted what ->
            "untrusted-" ++ what


{-| What a round ends with: more parts to redo, or none.
-}
type Outcome
    = More State
    | Done State
    | GiveUp GivenUp State



-- ====== THE START ======


{-| Finds the parts that the monomorphizer made something else for. `waiting` of the result are the parts whose new facts the first `step` needs.
-}
start : Whole -> List ( String, Mono.Global ) -> Prior -> State
start whole unnamed prior =
    case startWith (Just whole) unnamed prior of
        ( joins, first ) ->
            join joins first


{-| Does what `start` does for a build that does not yet know what the whole program says now (`Whole`): the parts that join are those that the
monomorphizer made something else for. What `start` compares of the whole program is compared by the first `again`, which such a build must call
after it has made the parts that joined here, and when none has joined too.
-}
startBefore : List ( String, Mono.Global ) -> Prior -> State
startBefore unnamed prior =
    case startWith Nothing unnamed prior of
        ( joins, first ) ->
            join joins first


{-| Starts again from what the monomorphizer made, for a build that makes the facts of every part that has joined anew in each round, so that those of an
earlier round do not count any more. `whole` is what the build knows of the whole program now. The next `step` needs the new facts of all
the parts that had joined in `state`, which are `waiting` in the result. A part that joins here for something in `whole` that was not known before is not
among them: it has joined, and its facts are needed in the round after.
-}
again : Whole -> List ( String, Mono.Global ) -> State -> State
again whole unnamed state =
    case startWith (Just whole) unnamed state.prior of
        ( joins, first ) ->
            join joins
                { first
                    | joined = state.joined
                    , round = state.round
                    , reasons = state.reasons
                    , why = state.why
                    , members = state.members
                    , callsChanged = state.callsChanged
                    , edgesChanged = state.edgesChanged
                    , buckets = state.buckets
                    , touched = state.touched
                }
                |> (\next -> { next | waiting = Dict.keys state.joined })


startWith : Maybe Whole -> List ( String, Mono.Global ) -> Prior -> ( List Join, State )
startWith maybeWhole unnamed prior =
    let
        program : Program
        program =
            Program.fromIndex prior.index

        partOf : Int -> Maybe String
        partOf id =
            Maybe.map .part (Program.specAt program id)

        buckets : Dict String Int
        buckets =
            Dict.fromList prior.index.buckets

        labelFor : String -> String -> String
        labelFor =
            labelIn buckets

        ofSpec : String -> String -> List Join
        ofSpec symbol place =
            case Program.idOf program (Parts.nameOf symbol) |> Maybe.andThen partOf of
                Just part ->
                    if Program.moduleOfPart part == place then
                        [ ( "changed", part ) ]

                    else
                        [ ( "moved", part ), ( "moved", labelFor place symbol ) ]

                Nothing ->
                    [ ( "new", labelFor place symbol ) ]

        globals : Set ( String, String )
        globals =
            Set.fromList (List.map (Tuple.second >> globalKey) unnamed)

        -- One that the state file has no name of: all of its global.
        ofGlobals : List Join
        ofGlobals =
            if Set.isEmpty globals then
                []

            else
                List.filterMap
                    (\id ->
                        Program.specAt program id
                            |> Maybe.andThen
                                (\spec ->
                                    if Set.member ( textAt spec.source spec.row.home, textAt spec.source spec.row.name ) globals then
                                        Just ( "unnamed", spec.part )

                                    else
                                        Nothing
                                )
                    )
                    (List.range 0 (Array.length program.old - 1))
                    ++ List.concatMap (\( symbol, global ) -> ofSpec symbol (Tuple.first (globalKey global)) |> List.map (\( _, part ) -> ( "unnamed", part ))) unnamed

        differing : List ( comparable, a ) -> List ( comparable, a ) -> Set comparable
        differing old new =
            Dict.merge
                (\k _ -> Set.insert k)
                (\k a b acc ->
                    if a == b then
                        acc

                    else
                        Set.insert k acc
                )
                (\k _ -> Set.insert k)
                (Dict.fromList old)
                (Dict.fromList new)
                Set.empty

        homes : Set String
        homes =
            case maybeWhole of
                Just whole ->
                    differing prior.index.homeTypes (Dict.toList (homesNow whole))

                Nothing ->
                    Set.empty

        -- By the parts of the last build. One that is new makes only its own part differ.
        homesNow : Whole -> Dict String Name
        homesNow whole =
            List.foldl
                (\( symbol, ( place, hash ) ) ->
                    Dict.update (Maybe.withDefault (labelFor place symbol) (Program.idOf program (Parts.nameOf symbol) |> Maybe.andThen partOf))
                        (Maybe.withDefault ( 0, 0 ) >> Hashes.plus hash >> Just)
                )
                Dict.empty
                whole.homeTypes

        ofHomes : List Join
        ofHomes =
            if Set.isEmpty homes then
                []

            else
                List.filterMap
                    (\part ->
                        if Set.member part.label homes then
                            Just ( "homeTypes", part.label )

                        else
                            Nothing
                    )
                    prior.index.parts

        readers : Array ( String, Reader )
        readers =
            Array.fromList (List.map2 (\part reader -> ( part.label, reader )) prior.index.parts prior.readers.parts)

        texts : Array String
        texts =
            Array.fromList prior.readers.origins

        ( otherOrigins, otherBlocked ) =
            case maybeWhole of
                Just whole ->
                    let
                        blocked : Set Int
                        blocked =
                            differing (List.map (\m -> ( m, () )) prior.index.blocked) (List.map (\m -> ( m, () )) whole.blocked)
                    in
                    List.foldl
                        (\( member, origin ) ( i, a, b ) ->
                            ( i + 1
                            , if Maybe.withDefault "" (Array.get origin texts) == Maybe.withDefault "" (Dict.get member whole.origins) then
                                a

                              else
                                BitSet.insertGrowing i a
                            , if Set.member member blocked then
                                BitSet.insertGrowing i b

                              else
                                b
                            )
                        )
                        ( 0, BitSet.empty, BitSet.empty )
                        prior.readers.members
                        |> (\( _, a, b ) -> ( a, b ))

                Nothing ->
                    ( BitSet.empty, BitSet.empty )

        positions : Set Name -> List ( Name, Name ) -> BitSet
        positions names items =
            if Set.isEmpty names then
                BitSet.empty

            else
                List.foldl
                    (\( name, _ ) ( i, acc ) ->
                        ( i + 1
                        , if Set.member name names then
                            BitSet.insertGrowing i acc

                          else
                            acc
                        )
                    )
                    ( 0, BitSet.empty )
                    items
                    |> Tuple.second

        -- The types of which something else is said now, among those that a part had asked for. One that no table had (`Types.absent`) is the same
        -- as long as no table has it.
        saidOtherwise : List ( Name, Name ) -> List ( Name, Name ) -> Set Name
        saidOtherwise old new =
            let
                now : Dict Name Name
                now =
                    Dict.fromList (List.filter (\( _, said ) -> said /= Types.absent) new)
            in
            List.foldl
                (\( key, said ) acc ->
                    case Dict.get key now of
                        Just other ->
                            if said == other then
                                acc

                            else
                                Set.insert key acc

                        Nothing ->
                            if said == Types.absent then
                                acc

                            else
                                Set.insert key acc
                )
                Set.empty
                old

        types : BitSet
        types =
            case maybeWhole of
                Just whole ->
                    positions (saidOtherwise prior.readers.types whole.types) prior.readers.types

                Nothing ->
                    BitSet.empty

        layouts : BitSet
        layouts =
            case maybeWhole of
                Just whole ->
                    positions (saidOtherwise prior.readers.layouts whole.layouts) prior.readers.layouts

                Nothing ->
                    BitSet.empty

        -- Before the whole program is known, the program starts from where the last build's did.
        roots : List Int
        roots =
            case maybeWhole of
                Just whole ->
                    List.filterMap (Program.idOf program) whole.roots

                Nothing ->
                    let
                        names : Array Name
                        names =
                            Array.fromList prior.index.names
                    in
                    List.filterMap (\i -> Array.get i names |> Maybe.andThen (Program.idOf program)) prior.index.roots

        -- A part that asked for something that had no place in the lists of the readers cannot be told what changed for it.
        ofLost : List Join
        ofLost =
            List.filterMap
                (\( label, reader ) ->
                    if reader.lost > 0 then
                        Just ( "no-place", label )

                    else
                        Nothing
                )
                (Array.toList readers)

        joins : List Join
        joins =
            Dict.foldl (\symbol places acc -> List.concatMap (ofSpec symbol) (Set.toList places) ++ acc) [] prior.changes.symbols
                ++ ofGlobals
                ++ ofHomes
                ++ ofLost
                ++ asking "type" .types types readers
                ++ asking "layout" .layouts layouts readers
                ++ asking "origin" .members otherOrigins readers
                ++ asking "blocked" .members otherBlocked readers
    in
    ( joins
    , { program = program
      , readers = readers
      , prior = prior
      , roots = roots
      , joined = Dict.empty
      , waiting = []
      , round = 0
      , reasons = Dict.empty
      , why = Dict.empty
      , members = Set.empty
      , callsChanged = False
      , edgesChanged = False
      , buckets = buckets
      , changedNames = Set.fromList (List.map Parts.nameOf (Dict.keys prior.changes.symbols ++ List.map Tuple.first unnamed))
      , touched = Set.empty
      , fresh = []
      }
    )


{-| Returns the label of the part that a specialization of a module goes to, or of the pool for one that belongs to none.
-}
labelIn : Dict String Int -> String -> String -> String
labelIn buckets place symbol =
    if place == "" then
        Units.unitLabel ( 1, "synthetic", modBy Units.syntheticPoolUnits (Units.symbolHash symbol) )

    else
        Units.unitLabel ( 0, place, modBy (Maybe.withDefault 1 (Dict.get place buckets)) (Units.symbolHash symbol) )


globalKey : Mono.Global -> ( String, String )
globalKey global =
    case global of
        Mono.Global home name ->
            ( UnitsRun.homeOfUnit home, name )

        Mono.Accessor name ->
            ( "", name )


textAt : Source -> Int -> String
textAt source i =
    Maybe.withDefault "" (Array.get i source.strings)


{-| Returns the parts that ask for one of these positions.
-}
asking : String -> (Reader -> List Int) -> BitSet -> Array ( String, Reader ) -> List Join
asking reason field changed readers =
    if BitSet.count changed == 0 then
        []

    else
        Array.foldl
            (\( label, reader ) acc ->
                if List.any (\i -> BitSet.member i changed) (field reader) then
                    ( reason, label ) :: acc

                else
                    acc
            )
            []
            readers


{-| Lets parts join, each once.
-}
join : List Join -> State -> State
join joins state =
    List.foldl
        (\( reason, label ) acc ->
            if Dict.member label acc.joined then
                acc

            else
                { acc
                    | joined = Dict.insert label (acc.round + 1) acc.joined
                    , waiting = label :: acc.waiting
                    , reasons = Dict.update reason (\n -> Just (1 + Maybe.withDefault 0 n)) acc.reasons
                    , why = Dict.insert label reason acc.why
                }
        )
        state
        joins


{-| Returns how many specializations a build has to look at that redoes the parts that joined: those in the parts, and the others that these ask for.
-}
size : State -> Int
size state =
    let
        own : Int -> Bool
        own id =
            case Program.specAt state.program id of
                Just spec ->
                    Dict.member spec.part state.joined

                Nothing ->
                    False

        asked : Set Int
        asked =
            Array.foldl
                (\( label, reader ) acc ->
                    if Dict.member label state.joined then
                        List.foldl Set.insert (List.foldl Set.insert acc reader.early) reader.late

                    else
                        acc
                )
                Set.empty
                state.readers
    in
    List.foldl
        (\id n ->
            if own id then
                n + 1

            else
                n
        )
        (List.length (List.filter (\id -> not (own id)) (Set.toList asked)))
        (List.range 0 (Program.count state.program - 1))



-- ====== A ROUND ======


{-| The new facts of the parts that were waited for, and their old files. A part that is new has no old one, and one that is gone no new one.
-}
type alias Added =
    { piece : Program.Piece
    , old : List Part
    }


{-| What changed in the parts of a round, for others: specializations by what asks for them, members by hash, and globals of which a specialization came, went
or shows global optimization something else, with the shapes of these. `sources` are those whose source changed, or what it says of the lambdas in it. `chained` are those that code generation may decide something else for, and `asked` what these ask for.
-}
type alias Differences =
    { early : BitSet
    , late : BitSet
    , members : Set Int
    , globals : Dict String (List (Maybe Shapes.Shape))
    , chained : List Int
    , asked : List Int
    , sources : List ( Int, Own )
    , calls : Bool
    , edges : Bool
    , moved : List String
    , twice : Bool
    }


{-| Takes the new facts of the parts that were waited for, and finds the parts that these concern.
-}
step : Config.EcoConfig -> Whole -> Added -> State -> Outcome
step config whole added state =
    let
        program : Program
        program =
            Program.replace state.waiting added.piece state.program

        found : Differences
        found =
            differences { old = Dict.fromList state.prior.readers.erased, new = Dict.fromList whole.erased } state program added

        roots : List Int
        roots =
            List.filterMap (Program.idOf program) whole.roots

        { reached, unknown } =
            Program.live roots program

        callsChanged : Bool
        callsChanged =
            state.callsChanged || found.calls

        edgesChanged : Bool
        edgesChanged =
            state.edgesChanged || found.edges

        -- Those of the final program for which it is not as it was whether they are in a cycle once inlining is done. Whoever copied the body of one, or
        -- would now, asked for it late.
        fusedNow : BitSet
        fusedNow =
            if edgesChanged then
                let
                    now : BitSet
                    now =
                        Program.fused program

                    before : BitSet
                    before =
                        Program.fusedBefore program
                in
                List.foldl
                    (\id acc ->
                        if BitSet.member id now /= BitSet.member id before then
                            BitSet.insertGrowing id acc

                        else
                            acc
                    )
                    BitSet.empty
                    ids

            else
                BitSet.empty

        counts : Dict String Int
        counts =
            Program.bucketCounts reached program

        ids : List Int
        ids =
            List.range 0 (Program.count program - 1)

        looping : Int -> Bool -> Bool
        looping =
            if callsChanged then
                let
                    all : BitSet
                    all =
                        Program.loops program
                in
                \id _ -> BitSet.member id all

            else
                \_ stored -> stored

        -- A part is concerned itself when what the whole program says of its specializations is not what it was.
        ( ofLive, loopsNow ) =
            List.foldl
                (\id ( acc, changedLoops ) ->
                    case Program.specAt program id of
                        Just spec ->
                            let
                                loops : Bool
                                loops =
                                    looping id spec.row.loops

                                before : Bool
                                before =
                                    Maybe.withDefault False (Maybe.map (Tuple.second >> .loops) (Array.get id program.old))
                            in
                            ( if BitSet.member id reached /= spec.row.live then
                                ( "live", spec.part ) :: acc

                              else if loops /= spec.row.loops then
                                ( "loops", spec.part ) :: acc

                              else
                                acc
                            , if loops /= before then
                                BitSet.insertGrowing id changedLoops

                              else
                                changedLoops
                            )

                        Nothing ->
                            ( acc, changedLoops )
                )
                ( [], BitSet.empty )
                ids

        ofBuckets : List Join
        ofBuckets =
            Dict.merge
                (\home n acc -> labelsOf home n ++ acc)
                (\home a b acc ->
                    if a == b then
                        acc

                    else
                        labelsOf home (max a b) ++ acc
                )
                (\home n acc -> labelsOf home n ++ acc)
                (Dict.fromList state.prior.index.buckets)
                counts
                []

        labelsOf : String -> Int -> List Join
        labelsOf home n =
            List.map (\k -> ( "buckets", home ++ "#" ++ String.fromInt k )) (List.range 0 (n - 1))

        fresh : List Part
        fresh =
            added.piece.parts ++ state.fresh

        -- What is asked for and has no facts here: a part that asks for it knows where it is. That part can be of an earlier round, when
        -- nothing that is live asked for it yet.
        placeOf : Dict Name String
        placeOf =
            if List.isEmpty unknown then
                Dict.empty

            else
                List.foldl
                    (\part acc ->
                        let
                            names : Array Name
                            names =
                                Array.fromList part.names
                        in
                        List.foldl (\ask -> \d -> List.foldl (\i -> Dict.insert (Maybe.withDefault ( 0, 0 ) (Array.get i names)) ask.part) d ask.names) acc part.asks
                    )
                    Dict.empty
                    fresh

        -- One that is asked for only by parts that did not join, as a function that went to another unit of its module when the module got one more:
        -- the index that came with the new facts says where it is, if it has all parts of the build.
        placeNow : Dict Name String
        placeNow =
            if List.all (\id -> Dict.member (Program.nameOf program id) placeOf) unknown then
                Dict.empty

            else
                List.foldl
                    (\part ( acc, names ) ->
                        ( List.foldl (\name -> Dict.insert name part.label) acc (List.take part.specs names), List.drop part.specs names )
                    )
                    ( Dict.empty, added.piece.index.names )
                    added.piece.index.parts
                    |> Tuple.first

        ofUnknown : List Join
        ofUnknown =
            List.filterMap
                (\id ->
                    let
                        name : Name
                        name =
                            Program.nameOf program id
                    in
                    case Dict.get name placeOf of
                        Just label ->
                            Just ( "unknown", label )

                        Nothing ->
                            Dict.get name placeNow |> Maybe.map (Tuple.pair "unknown")
                )
                unknown

        members : Set Int
        members =
            Set.union found.members (membersOfGlobals otherArity state.prior.readers)

        -- The globals of which the specializations together show something else of their arity.
        otherArity : Set String
        otherArity =
            let
                globals : Set String
                globals =
                    Set.fromList (Dict.keys found.globals)

                was : Dict String (Set Int)
                was =
                    Program.showsOf globals state.program

                is : Dict String (Set Int)
                is =
                    Program.showsOf globals program
            in
            Set.filter (\global -> Dict.get global was /= Dict.get global is) globals

        memberPositions : BitSet
        memberPositions =
            if Set.isEmpty members then
                BitSet.empty

            else
                List.foldl
                    (\( member, _ ) ( i, acc ) ->
                        ( i + 1
                        , if Set.member member members then
                            BitSet.insertGrowing i acc

                          else
                            acc
                        )
                    )
                    ( 0, BitSet.empty )
                    state.prior.readers.members
                    |> Tuple.second

        decisions : Result String (Dict Int (Maybe Name))
        decisions =
            if List.isEmpty found.chained then
                Ok Dict.empty

            else
                Program.decided config { starts = found.chained, asked = found.asked } program

        touched : Set Int
        touched =
            List.foldl (Tuple.first >> Set.insert) state.touched found.sources

        next : List Join -> Dict Int (Maybe Name) -> State
        next ofLambdas decided =
            let
                ( ofDecided, decidedNow ) =
                    Dict.foldl
                        (\id now ( acc, changed ) ->
                            ( case Program.specAt program id of
                                Just spec ->
                                    if spec.row.decided == now then
                                        acc

                                    else
                                        ( "decided", spec.part ) :: acc

                                Nothing ->
                                    acc
                            , if Maybe.andThen (Tuple.second >> .decided) (Array.get id program.old) == now then
                                changed

                              else
                                BitSet.insertGrowing id changed
                            )
                        )
                        ( [], BitSet.empty )
                        decided
            in
            join
                (List.map (Tuple.pair "moved") found.moved
                    ++ ofUnknown
                    ++ ofLive
                    ++ ofDecided
                    ++ ofLambdas
                    ++ ofBuckets
                    ++ asking "early" .early found.early state.readers
                    ++ asking "late" .late found.late state.readers
                    ++ asking "member" .members memberPositions state.readers
                    ++ asking "fits" .fits (fitting found.globals state.prior.readers) state.readers
                    ++ asking "loops-asked" .early loopsNow state.readers
                    ++ asking "fused-asked" .late fusedNow state.readers
                    ++ asking "decided-asked" .late decidedNow state.readers
                )
                { state | program = program, roots = roots, waiting = [], round = state.round + 1, callsChanged = callsChanged, edgesChanged = edgesChanged, touched = touched, fresh = fresh, members = Set.union members state.members, buckets = counts }
    in
    case Result.map2 Tuple.pair (madeForLambdas whole program touched found.sources state) decisions of
        Err _ ->
            GiveUp (Untrusted "rows") state

        Ok ( ofLambdas, decided ) ->
            let
                state1 : State
                state1 =
                    next ofLambdas decided
            in
            if found.twice then
                GiveUp TwoForms state1

            else if List.isEmpty state1.waiting && not (List.isEmpty unknown && List.isEmpty ofLive) then
                -- Every part that is concerned has joined, so what still differs has no part that could settle it.
                GiveUp NothingNew state1

            else if config.names.factsMost > 0 && 100 * size state1 > config.names.factsMost * Array.length program.old then
                GiveUp TooMany state1

            else if List.isEmpty state1.waiting then
                Done state1

            else if state1.round >= 4 then
                GiveUp FifthRound state1

            else
                More state1


{-| Returns the parts that have a specialization made for a lambda alone (`Compiler.MonoOpt.LambdaHomeRun`) which comes, goes or can have other code.

There is one when a specialization holds the lambda in its source and all that do say so. Its code is that of the lambda in any of them. `sources`
are the specializations of this round whose source changed, and `touched` all of them. When one of the others holds the lambda too, its code is the same as before.

-}
madeForLambdas : Whole -> Program -> Set Int -> List ( Int, Own ) -> State -> Result String (List Join)
madeForLambdas whole program touched sources state =
    let
        -- The lambdas in the sources that changed, each with a global that holds it.
        held : Result String (Dict Int Own)
        held =
            List.foldl
                (\( _, own ) ->
                    Result.map2 (\lambdas acc -> List.foldl (\lambda -> Dict.insert lambda.member own) acc lambdas)
                        (if own.spec.row.made then
                            Ok []

                         else
                            Program.lambdasIn program own.spec.source own.spec.row.graph
                        )
                )
                (Ok Dict.empty)
                sources

        joinsOf : Dict Int Own -> Dict Int (List ( Int, Rows.LambdaRow )) -> List Join
        joinsOf owners holders =
            Dict.foldl
                (\member own acc ->
                    let
                        now : List ( Int, Rows.LambdaRow )
                        now =
                            Maybe.withDefault [] (Dict.get member holders)

                        home : String
                        home =
                            textAt own.spec.source own.spec.row.home

                        symbol : String
                        symbol =
                            LambdaHomeRun.standardSymbol (Program.globalOf own.spec) member

                        before : Maybe String
                        before =
                            Program.idOf program (Parts.nameOf symbol)
                                |> Maybe.andThen (\id -> Array.get id state.program.old)
                                |> Maybe.andThen (\( part, _ ) -> Array.get part program.parts)

                        isMade : Bool
                        isMade =
                            not (List.isEmpty now) && List.foldl (Tuple.second >> .verdict >> LambdaHome.moreCautious) LambdaHome.Proven now == LambdaHome.Standard

                        sameCode : Bool
                        sameCode =
                            List.any (\( id, _ ) -> not (Set.member id touched)) now
                    in
                    if isMade == (before /= Nothing) && (not isMade || sameCode) then
                        acc

                    else
                        ( "lambda", Maybe.withDefault (labelIn state.buckets (Maybe.withDefault home (Dict.get member whole.lambdaModules)) symbol) before ) :: acc
                )
                []
                owners
    in
    held
        |> Result.andThen
            (\owners ->
                if Dict.isEmpty owners then
                    Ok []

                else
                    Result.map (joinsOf owners) (Program.holdersOf (Set.fromList (Dict.keys owners)) program)
            )


{-| Returns the members of lambda sets that stand for one of these globals.
-}
membersOfGlobals : Set String -> Readers -> Set Int
membersOfGlobals globals readers =
    if Set.isEmpty globals then
        Set.empty

    else
        let
            concerned : Array Bool
            concerned =
                Array.fromList (List.map (\text -> Set.member (originKey text) globals) readers.origins)
        in
        List.foldl
            (\( member, origin ) acc ->
                if Array.get origin concerned == Just True then
                    Set.insert member acc

                else
                    acc
            )
            Set.empty
            readers.members


{-| Returns the positions of the types of values that stand for one of these globals and that a call can have which fits one of the given shapes. A shape that is not known
fits all.
-}
fitting : Dict String (List (Maybe Shapes.Shape)) -> Readers -> BitSet
fitting globals readers =
    if Dict.isEmpty globals then
        BitSet.empty

    else
        let
            keysOf : String -> Maybe (Set Name)
            keysOf text =
                Dict.get (originKey text) globals
                    |> Maybe.map (List.filterMap (Maybe.map (Shapes.keyOf (heldBy text)) >> Maybe.withDefault (Just Shapes.anyKey)) >> Set.fromList)

            keys : Array (Maybe (Set Name))
            keys =
                Array.fromList (List.map keysOf readers.origins)

            origins : Array Int
            origins =
                Array.fromList (List.map Tuple.second readers.members)
        in
        List.foldl
            (\( member, key ) ( i, acc ) ->
                ( i + 1
                , case Array.get member origins |> Maybe.andThen (\origin -> Array.get origin keys) |> Maybe.andThen identity of
                    Just wanted ->
                        if Set.member key wanted || Set.member Shapes.anyKey wanted || (key == Shapes.anyKey && not (Set.isEmpty wanted)) then
                            BitSet.insertGrowing i acc

                        else
                            acc

                    Nothing ->
                        acc
                )
            )
            ( 0, BitSet.empty )
            readers.fits
            |> Tuple.second


{-| Returns the number of arguments that a partial application has, given what its member stands for (`Compiler.Facts.Rows.originText`), or 0 for others.
-}
heldBy : String -> Int
heldBy text =
    case String.split " " text of
        [ "partial", _, _, _, _, held, _ ] ->
            Maybe.withDefault 0 (String.toInt held)

        _ ->
            0


{-| Returns the global in what a member stands for (`Compiler.Facts.Rows.originText`), as its module and its name, or an empty text where there is none.
-}
originKey : String -> String
originKey text =
    case String.split " " text of
        kind :: author :: project :: moduleName :: name :: _ ->
            if kind == "global" || kind == "constructor" || kind == "partial" then
                author ++ "/" ++ project ++ ":" ++ moduleName ++ " " ++ name

            else
                ""

        [ "accessor", name ] ->
            " " ++ name

        _ ->
            ""


{-| A specialization of a part, with where its rows are, and the program that has it. `tipe` is the row of the type of its node.
-}
type alias Own =
    { offers : Parts.Offers
    , tipe : Maybe Int
    , closures : Maybe Stored
    , source : Source
    , spec : Program.Spec
    , program : Program
    }


differences : { old : Shapes.Erased, new : Shapes.Erased } -> State -> Program -> Added -> Differences
differences erased state program added =
    let
        ownIn : Program -> List Part -> Dict Int Own
        ownIn from parts =
            List.foldl
                (\part acc ->
                    let
                        source : Source
                        source =
                            Program.sourceOf part
                    in
                    List.foldl
                        (\( name, rows ) d ->
                            case Program.idOf program name |> Maybe.andThen (\id -> Program.specAt from id |> Maybe.map (Tuple.pair id)) of
                                Just ( id, spec ) ->
                                    Dict.insert id { offers = rows.offers, tipe = Maybe.andThen (.rows >> List.head) rows.source, closures = rows.closures, source = source, spec = spec, program = from } d

                                Nothing ->
                                    d
                        )
                        acc
                        (List.map2 Tuple.pair part.names part.specs)
                )
                Dict.empty
                parts

        -- Hashes of the rows of all of a part at once, as they share most of what they are made of.
        saidOf : (Own -> ( Source, Maybe Stored )) -> Dict Int Own -> Dict Int Name
        saidOf field own =
            Dict.foldl
                (\id entry acc ->
                    Dict.update entry.spec.part (\old -> Just (( id, field entry ) :: Maybe.withDefault [] old)) acc
                )
                Dict.empty
                own
                |> Dict.values
                |> List.concatMap
                    (\group ->
                        case group of
                            ( _, ( source, _ ) ) :: _ ->
                                List.map2 (\( id, _ ) name -> ( id, name )) group (Program.said source (List.map (Tuple.second >> Tuple.second) group))

                            [] ->
                                []
                    )
                |> Dict.fromList

        olds : Dict Int Own
        olds =
            ownIn state.program added.old

        news : Dict Int Own
        news =
            ownIn program added.piece.parts

        both : (Own -> ( Source, Maybe Stored )) -> Int -> Bool
        both field =
            let
                a : Dict Int Name
                a =
                    saidOf field olds

                b : Dict Int Name
                b =
                    saidOf field news
            in
            \id -> Dict.get id a == Dict.get id b

        sameClosures : Int -> Bool
        sameClosures =
            both (\own -> ( own.source, own.closures ))

        sameGraph : Int -> Bool
        sameGraph =
            both (\own -> ( own.spec.source, own.spec.row.graph ))

        sameChain : Int -> Bool
        sameChain =
            both (\own -> ( own.spec.source, own.spec.row.chain ))

        globalText : Own -> String
        globalText own =
            textAt own.spec.source own.spec.row.home ++ " " ++ textAt own.spec.source own.spec.row.name

        seen : Shapes.Erased -> Own -> Dict String (List (Maybe Shapes.Shape)) -> Dict String (List (Maybe Shapes.Shape))
        seen by own =
            Dict.update (globalText own) (Maybe.withDefault [] >> (::) (Maybe.map (Program.shapeOf by own.source) own.tipe) >> Just)

        answering : Own -> { closures : ( Source, Maybe Stored ), graph : ( Source, Maybe Stored ) }
        answering own =
            { closures = ( own.source, own.closures ), graph = ( own.spec.source, own.spec.row.graph ) }

        one : Int -> Own -> Differences -> Differences
        one id own acc =
            { acc
                | early = BitSet.insertGrowing id acc.early
                , late = BitSet.insertGrowing id acc.late
                , members = List.foldl Set.insert acc.members (Program.answeredDifferently program (answering own) Nothing)
                , globals = acc.globals |> seen erased.old own |> seen erased.new own
                , chained = id :: acc.chained
                , asked = asksOf own ++ acc.asked
                , sources = ( id, own ) :: acc.sources
                , calls = acc.calls || own.spec.row.graph /= Nothing
                , edges = acc.edges || own.spec.row.live
            }

        -- The rows of `olds` have the numbers of the program before, which keep what they stand for.
        asksOf : Own -> List Int
        asksOf own =
            Program.asksOf own.program own.spec

        insertIf : Bool -> Int -> BitSet -> BitSet
        insertIf changed id set =
            if changed then
                BitSet.insertGrowing id set

            else
                set

        -- An ask says in which part the specialization is.
        two : Int -> Own -> Own -> Differences -> Differences
        two id a b acc =
            { acc
                | early = insertIf (a.spec.part /= b.spec.part || a.offers.source /= b.offers.source || a.offers.inline /= b.offers.inline) id acc.early
                , late = insertIf (a.spec.part /= b.spec.part || a.offers.optimize /= b.offers.optimize || a.offers.emit /= b.offers.emit) id acc.late
                , members =
                    if sameClosures id && sameGraph id then
                        acc.members

                    else
                        List.foldl Set.insert acc.members (Program.answeredDifferently program (answering a) (Just (answering b)))
                , globals =
                    if a.offers.optimize /= b.offers.optimize || a.spec.row.live /= b.spec.row.live then
                        acc.globals |> seen erased.old a |> seen erased.new b

                    else
                        acc.globals
                , chained =
                    if sameChain id && a.spec.row.arity == b.spec.row.arity then
                        acc.chained

                    else
                        id :: acc.chained
                , asked =
                    if sameChain id then
                        acc.asked

                    else
                        asksOf a ++ asksOf b ++ acc.asked
                , sources =
                    if sameGraph id && not (Set.member (Program.nameOf program id) state.changedNames) then
                        acc.sources

                    else
                        ( id, a ) :: ( id, b ) :: acc.sources
                , calls = acc.calls || List.sort (Program.callsOf state.program a.spec) /= List.sort (Program.callsOf program b.spec)
                , edges = acc.edges || a.spec.row.live /= b.spec.row.live || List.sort (Program.edgesOf state.program a.spec) /= List.sort (Program.edgesOf program b.spec)
            }

        waited : Set String
        waited =
            Set.fromList state.waiting

        -- A specialization that an old part has which did not join.
        moved : List String
        moved =
            List.filterMap
                (\id ->
                    Program.specAt state.program id
                        |> Maybe.andThen
                            (\spec ->
                                if Set.member spec.part waited then
                                    Nothing

                                else
                                    Just spec.part
                            )
                )
                (Dict.keys news)

        names : List Name
        names =
            List.concatMap (\part -> List.take (List.length part.specs) part.names) added.piece.parts
    in
    Dict.merge one
        two
        one
        olds
        news
        { early = BitSet.empty
        , late = BitSet.empty
        , members = Set.empty
        , globals = Dict.empty
        , chained = []
        , asked = []
        , sources = []
        , calls = False
        , edges = False
        , moved = moved
        , twice = Set.size (Set.fromList names) /= List.length names
        }
