module Compiler.Facts.Sound exposing (problem, sameRows, sameForms)

{-| Checks that the files of the facts agree with each other. `names.facts` with the value `verify` does this with the files it has written and read
back.

The steps run from the rows and have to give the same output. That says little of a field that decides nothing in the program at hand, so
`sameRows` also writes each row again as it was read. The rest of this module is for what no step of such a build reads: the
hashes, the names that a part asks others for, and the lists and the rows that both the index and a part have (`adds`, `graph` and `chain` are in
both, each with the tables of its file, and must say the same). All of it is worked out again from the other things in the files, as a later build
would have to.

It cannot check `tested`, `layouts` and `layoutsHash`, or what the hash of a slice and the key of a unit are. They come
from what is not in the files. It cannot check `blocked` and the origins of the members either, which the monomorphizer finds.

@docs problem, sameRows, sameForms

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Files exposing (Facts)
import Compiler.Facts.Gather as Gather exposing (Gathered)
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Load as Load
import Compiler.Facts.IndexFile as IndexFile
import Compiler.Facts.Parts as Parts exposing (Name, Part, Stored)
import Compiler.Facts.Rows as Rows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Dict exposing (Dict)
import Set exposing (Set)


{-| A specialization, with names in place of positions. `part` is the label of its part.
-}
type alias Spec =
    { part : String
    , symbol : String
    , offers : Parts.Offers
    , before : List Name
    , inlined : List Name
    , final : List Name
    , stamped : List Name
    , copies : List Name
    , called : List Name
    }


{-| Returns what does not agree, or `Nothing`.
-}
problem : Facts -> Maybe String
problem { index, parts } =
    let
        specs : Dict Name Spec
        specs =
            List.foldl addSpecs Dict.empty parts

        -- The rows that the index has of each part, or nothing for one whose rows cannot be read.
        segments : List (Maybe Parts.Segment)
        segments =
            List.map IndexFile.decodeSegment index.rows

        read : List Parts.Segment
        read =
            List.filterMap identity segments

        owned : List Name
        owned =
            List.concatMap (\segment -> List.take (List.length segment.specs) segment.names) read

        rowsOf : Dict Name Parts.SpecRow
        rowsOf =
            List.foldl (\segment acc -> List.foldl (\( name, row ) -> Dict.insert name row) acc (List.map2 Tuple.pair segment.names segment.specs)) Dict.empty read
    in
    firstOf
        [ \() -> check (List.length read == List.length segments && List.length segments == List.length index.parts) "the rows of a part in the index cannot be read"
        , \() -> check (owned == List.concatMap ownNames parts) "the index has other specializations than the parts"
        , \() -> check (List.length index.parts == List.length parts) "the index has another number of parts"
        , \() -> check (List.map .unit index.parts == List.map .unit parts) "the index has another key of a unit than the part"
        , \() -> check (List.all (inBuckets index) parts) "the index has another number of units for a module"
        , \() ->
            firstOf
                (List.map3
                    (\row segment part () -> partProblem index (linksOf segment) rowsOf specs row part |> Maybe.map (\what -> what ++ " in part " ++ part.label))
                    index.parts
                    read
                    parts
                )
        ]


{-| Writes the rows that were read once more, and returns a specialization for which that does not give what is in the files. `gathered` are the facts
that the files were made from.
-}
sameRows : Gathered -> Load.Tables -> Facts -> Maybe String
sameRows gathered rows { index, parts } =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context gathered.hashes gathered.registry

        -- Every row was made from these tables, so none has to be added to them.
        here : { strings : Array Name, rows : Array Name }
        here =
            Hashes.tableOf (List.reverse gathered.tables.strings) (List.reverse gathered.tables.rows)

        nameHere : Mono.SpecId -> Name
        nameHere specId =
            Parts.nameOf (StableNames.symbolOf gathered.registry specId)

        specOf : Name -> Maybe Mono.SpecId
        specOf =
            (Load.numbersOf gathered).specOf

        same : { a | strings : List String, rows : List Row, names : List Name } -> Mono.SpecId -> Dict Mono.SpecId row -> (row -> Codec.Acc -> Codec.Acc) -> Maybe Stored -> Bool
        same file =
            let
                stored : { names : Array Name, links : Hashes.Links }
                stored =
                    linksOf file
            in
            \specId table encoder maybeStored ->
                case ( Dict.get specId table, maybeStored ) of
                    ( Just row, Just old ) ->
                        let
                            item : Codec.Item
                            item =
                                Tuple.first (Codec.encodeWith (encoder row) gathered.tables)
                        in
                        (Rows.hashOf item.blob == Rows.hashOf old.blob)
                            && (item.vars == old.vars)
                            && (List.map (digestIn here.rows) item.rows == List.map stored.links.rowOf old.rows)
                            && (List.map (digestIn here.strings) item.strings == List.map stored.links.stringOf old.strings)
                            && (List.map nameHere item.specs == List.map (digestIn stored.names) old.specs)
                            && (List.map (\uid -> Maybe.withDefault "" (Dict.get uid gathered.closureSymbols)) item.uids == List.map stored.links.closureOf old.lambdas)

                    ( Nothing, Nothing ) ->
                        True

                    _ ->
                        False

        partRows : Part -> () -> Maybe String
        partRows part () =
            let
                sameHere : Mono.SpecId -> Dict Mono.SpecId row -> (row -> Codec.Acc -> Codec.Acc) -> Maybe Stored -> Bool
                sameHere =
                    same part

                specRows : ( Name, Parts.SpecRows ) -> () -> Maybe String
                specRows ( name, spec ) () =
                    specOf name
                        |> Maybe.andThen
                            (\specId ->
                                firstOf
                                    [ \() -> check (sameHere specId rows.source (Rows.sourceE ctx) spec.source) "source"
                                    , \() -> check (sameHere specId rows.inline (Rows.inlineE ctx) spec.inline) "inliner's"
                                    , \() -> check (sameHere specId rows.optimize (Rows.optimizeE ctx) spec.optimize) "optimizer's"
                                    , \() -> check (sameHere specId rows.closures (Rows.closuresE ctx) spec.closures) "closures'"
                                    , \() -> check (sameHere specId rows.emit (Rows.emitE ctx) spec.emit) "code generation's"

                                    -- The rows that the index has too. Those that were read are the index's, and the file of the part must have the same.
                                    , \() -> check (sameHere specId rows.adds (Rows.sourceE ctx) spec.adds) "adds"
                                    , \() -> check (sameHere specId rows.graph (Rows.graphE ctx) spec.graph) "graph"
                                    , \() -> check (sameHere specId rows.chain (Rows.chainE ctx) spec.chain) "chain"
                                    ]
                            )
                        |> Maybe.map (\what -> "the " ++ what ++ " row is read as another one, of " ++ spec.symbol)
            in
            firstOf (List.map2 (\name spec -> specRows ( name, spec )) part.names part.specs)

        -- The rows that the index has of a part, which have tables of their own.
        indexRows : Parts.Segment -> List (() -> Maybe String)
        indexRows segment =
            let
                sameInIndex : Mono.SpecId -> Dict Mono.SpecId row -> (row -> Codec.Acc -> Codec.Acc) -> Maybe Stored -> Bool
                sameInIndex =
                    same segment
            in
            List.map2
                (\name spec () ->
                    specOf name
                        |> Maybe.andThen
                            (\specId ->
                                firstOf
                                    [ \() -> check (sameInIndex specId rows.adds (Rows.sourceE ctx) spec.adds) "adds"
                                    , \() -> check (sameInIndex specId rows.graph (Rows.graphE ctx) spec.graph) "graph"
                                    , \() -> check (sameInIndex specId rows.chain (Rows.chainE ctx) spec.chain) "chain"
                                    ]
                                    |> Maybe.map (\what -> "the " ++ what ++ " row is read as another one, of " ++ StableNames.symbolOf gathered.registry specId)
                            )
                )
                segment.names
                segment.specs

        -- The index says which members of lambda sets a specialization holds, and the row of its closures has them.
        holders : () -> Maybe String
        holders () =
            Dict.merge
                (\specId row acc -> ( specId, Rows.membersOfClosures row, [] ) :: acc)
                (\specId row holds acc -> ( specId, Rows.membersOfClosures row, holds ) :: acc)
                (\specId holds acc -> ( specId, [], holds ) :: acc)
                rows.closures
                rows.holds
                []
                |> List.filter (\( _, inRow, inIndex ) -> Set.fromList inRow /= Set.fromList inIndex)
                |> List.head
                |> Maybe.map (\( specId, _, _ ) -> "the index has other members of lambda sets than the row of the closures, of " ++ StableNames.symbolOf gathered.registry specId)
    in
    firstOf (List.map partRows parts ++ List.concatMap indexRows (List.filterMap IndexFile.decodeSegment index.rows) ++ [ holders ])


{-| Tells whether these are the representations that the index has. They are what was chosen from the rows.
-}
sameForms : Gathered -> Mono.ReprInfo -> Parts.Index -> Bool
sameForms gathered chosen index =
    let
        ( forms, tables ) =
            Gather.formsOf (Rows.context gathered.hashes gathered.registry) chosen (Codec.emptyTables Engine.disabledMonoKeys)

        named : { strings : Array Name, rows : Array Name } -> List ( Int, String ) -> List ( Name, String )
        named table =
            List.map (Tuple.mapFirst (digestIn table.rows)) >> List.sort

        here : List ( Int, String ) -> List ( Name, String )
        here =
            named (Hashes.tableOf (List.reverse tables.strings) (List.reverse tables.rows))

        stored : List ( Int, String ) -> List ( Name, String )
        stored =
            named (Hashes.tableOf index.forms.strings index.forms.rows)
    in
    (here forms.erased == stored (List.map (\row -> ( row, "" )) index.forms.erased))
        && (here forms.nullable == stored index.forms.nullable)
        && (here forms.tagged == stored index.forms.tagged)


{-| Tells whether the bucket in the label of a part is one that its module has. A module of which the program has nothing is not in the
list, and what was dropped of it is in the bucket 0. The synthetic units belong to no module.
-}
inBuckets : Parts.Index -> Part -> Bool
inBuckets index part =
    case List.reverse (String.split "#" part.label) of
        bucket :: ((_ :: _) as rest) ->
            let
                home : String
                home =
                    String.join "#" (List.reverse rest)
            in
            case ( String.toInt bucket, List.filter (\( name, _ ) -> name == home) index.buckets ) of
                ( Just k, ( _, n ) :: _ ) ->
                    k < n

                ( Just k, [] ) ->
                    home == "synthetic" || (k == 0 && part.unit == "")

                ( Nothing, _ ) ->
                    False

        _ ->
            True


firstOf : List (() -> Maybe a) -> Maybe a
firstOf checks =
    case checks of
        [] ->
            Nothing

        first :: rest ->
            case first () of
                Nothing ->
                    firstOf rest

                found ->
                    found


check : Bool -> String -> Maybe String
check right what =
    if right then
        Nothing

    else
        Just what


ownNames : Part -> List Name
ownNames part =
    List.take (List.length part.specs) part.names


digestIn : Array Name -> Int -> Name
digestIn digests i =
    Maybe.withDefault ( 0, 0 ) (Array.get i digests)


linksOf : { a | strings : List String, rows : List Row, names : List Name } -> { names : Array Name, links : Hashes.Links }
linksOf file =
    let
        table : { strings : Array Name, rows : Array Name }
        table =
            Hashes.tableOf file.strings file.rows

        names : Array Name
        names =
            Array.fromList file.names

        texts : Array String
        texts =
            Array.fromList file.strings
    in
    { names = names
    , links =
        { stringOf = digestIn table.strings
        , rowOf = digestIn table.rows
        , nameOf = digestIn names
        , closureOf = \i -> Maybe.withDefault "" (Array.get i texts)
        }
    }


addSpecs : Part -> Dict Name Spec -> Dict Name Spec
addSpecs part acc =
    let
        names : Array Name
        names =
            Array.fromList part.names

        add : ( Name, Parts.SpecRows ) -> Dict Name Spec -> Dict Name Spec
        add ( name, spec ) =
            Dict.insert name
                { part = part.label
                , symbol = spec.symbol
                , offers = spec.offers
                , before = List.map (digestIn names) spec.before
                , inlined = List.map (digestIn names) spec.inlined
                , final = List.map (digestIn names) spec.final
                , stamped = List.map (digestIn names) spec.stamped
                , copies = List.map (digestIn names) spec.copies
                , called = List.map (digestIn names) spec.called
                }
    in
    List.foldl add acc (List.map2 Tuple.pair part.names part.specs)


partProblem : Parts.Index -> { names : Array Name, links : Hashes.Links } -> Dict Name Parts.SpecRow -> Dict Name Spec -> Parts.PartRow -> Part -> Maybe String
partProblem index inIndex rowsOf specs row part =
    let
        file : { names : Array Name, links : Hashes.Links }
        file =
            linksOf part

        labelAt : Dict Int String
        labelAt =
            Dict.fromList (List.indexedMap (\i other -> ( i, other.label )) index.parts)

        homes : Set String
        homes =
            Set.fromList (List.map Tuple.first row.sections)

        plain : String -> Bool
        plain =
            String.all Char.isAlphaNum

        specProblem : ( Name, Parts.SpecRows ) -> () -> Maybe String
        specProblem ( name, spec ) () =
            case Dict.get name rowsOf of
                Nothing ->
                    Just ("the index has no row of " ++ spec.symbol)

                Just inIndexRow ->
                    let
                        nodeType : StableHash.Wide -> StableHash.Wide
                        nodeType h =
                            case Maybe.map .rows spec.source of
                                Just (first :: _) ->
                                    StableHash.pairW (file.links.rowOf first) h

                                _ ->
                                    h

                        hash : (StableHash.Wide -> StableHash.Wide) -> Name
                        hash add =
                            StableHash.finishW (add StableHash.initW)

                        -- What a row says does not depend on the tables of its file: the hash is of what its numbers stand for.
                        shape : Maybe Stored -> Maybe ( List Int, Int )
                        shape =
                            Maybe.map (\item -> ( [ List.length item.rows, List.length item.strings, List.length item.specs, List.length item.lambdas ], item.vars ))

                        asInIndex : Maybe Stored -> Maybe Stored -> Bool
                        asInIndex here there =
                            (shape here == shape there) && (hash (Hashes.maybeHash .lambdas file.links here) == hash (Hashes.maybeHash .lambdas inIndex.links there))
                    in
                    firstOf
                        [ \() -> check (Parts.nameOf spec.symbol == name) "the name is not that of the symbol"
                        , \() -> check (inIndexRow.home == "" || Set.member inIndexRow.home homes) "the index has a module that is none of the sections of the part"
                        , \() -> check (not (plain inIndexRow.name) || String.contains inIndexRow.name spec.symbol) "the index has another name"
                        , \() -> check (inIndexRow.live == (spec.emit /= Nothing)) "the index is wrong about whether the program has it"
                        , \() -> check ((spec.slice /= "") == inIndexRow.live) "it has a slice and is not in the program, or the other way round"
                        , \() -> check (List.map (digestIn inIndex.names) inIndexRow.refs == List.map (digestIn file.names) spec.final) "the index has other references"
                        , \() ->
                            check
                                (Set.fromList (List.map (digestIn inIndex.names) inIndexRow.edges)
                                    == (if inIndexRow.live then
                                            Set.fromList (List.map (digestIn file.names) (spec.inlined ++ spec.called))

                                        else
                                            Set.empty
                                       )
                                )
                                "the index has other references once inlining is done"
                        , \() -> check (hash (nodeType >> Hashes.maybeHash .lambdas inIndex.links (Hashes.saysMore inIndexRow.adds)) == spec.offers.source) "the hash of the source row is wrong"
                        , \() -> check (hash (Hashes.maybeHash .lambdas file.links spec.inline) == spec.offers.inline) "the hash of the inliner's row is wrong"
                        , \() -> check (hash (Hashes.maybeHash .lambdas file.links spec.optimize) == spec.offers.optimize) "the hash of the optimizer's row is wrong"
                        , \() -> check (hash (Hashes.maybeHash .lambdas file.links spec.emit) == spec.offers.emit) "the hash of code generation's row is wrong"
                        , \() -> check (asInIndex spec.adds inIndexRow.adds) "the adds row is not the one that the index has"
                        , \() -> check (asInIndex spec.graph inIndexRow.graph) "the graph row is not the one that the index has"
                        , \() -> check (asInIndex spec.chain inIndexRow.chain) "the chain row is not the one that the index has"
                        ]
                        |> Maybe.map (\what -> what ++ " of " ++ spec.symbol)

        asked : List ( String, List Name, Name )
        asked =
            List.map (\ask -> ( ask.part, List.map (digestIn file.names) ask.names, ask.values )) part.asks

        isHoisted : Name -> Bool
        isHoisted name =
            case Dict.get name rowsOf of
                Just inIndexRow ->
                    inIndexRow.live && inIndexRow.name == CafHoistRun.hoistPrefix

                Nothing ->
                    False

        inTypes : List Name
        inTypes =
            membersIn part (part.erasures ++ part.tested)
    in
    firstOf
        ([ \() -> check (row.label == part.label) "the index has another label"
         , \() -> check (row.specs == List.length part.specs) "the index has another number of specializations"
         , \() -> check (part.unit /= "" || List.all (\spec -> spec.slice == "") part.specs) "it has slices and no unit"
         , \() -> check (part.hoisted == List.length (List.filter isHoisted (List.take (List.length part.specs) part.names))) "the number of hoisted constants is wrong"
         , -- The index has them in the order of the names of their labels (`Compiler.Facts.IndexFile`), the file of the part in the order of the labels.
           \() -> check (List.sort (List.filterMap (\i -> Dict.get i labelAt) row.asks) == List.sort (List.map .part part.asks) && List.length row.asks == List.length part.asks) "the index has other parts that it reads"
         , \() -> check (List.sort (List.map (\( member, _ ) -> file.links.rowOf member) part.members) == inTypes) "the members are not those in its types"
         ]
            ++ List.map specProblem (List.map2 Tuple.pair part.names part.specs)
            ++ [ \() -> check (List.sortBy (\( label, _, _ ) -> label) (asksOf specs part) == List.sortBy (\( label, _, _ ) -> label) asked) "what it asks others for is not what its references say" ]
        )


{-| Works out what a part asks others for from the references of its specializations and from the hashes of the others.
-}
asksOf : Dict Name Spec -> Part -> List ( String, List Name, Name )
asksOf specs part =
    let
        own : List Name
        own =
            ownNames part

        get : (Spec -> List Name) -> Name -> List Name
        get field name =
            Maybe.withDefault [] (Maybe.map field (Dict.get name specs))

        withCopies : List Name -> Set Name -> Set Name
        withCopies names seen =
            List.foldl
                (\name acc ->
                    if Set.member name acc then
                        acc

                    else
                        withCopies (get .copies name) (Set.insert name acc)
                )
                seen
                names

        copied : Set Name
        copied =
            withCopies (List.concatMap (get .copies) own) Set.empty

        early : Set Name
        early =
            List.foldl (\name acc -> List.foldl Set.insert acc (get .before name)) copied (own ++ Set.toList copied)

        late : Set Name
        late =
            List.foldl (\name acc -> List.foldl Set.insert acc (get .inlined name ++ get .final name ++ get .stamped name)) (Set.fromList (List.map (digestIn (Array.fromList part.names)) part.through)) own

        add : Name -> Dict String (List Name) -> Dict String (List Name)
        add name acc =
            case Dict.get name specs of
                Just spec ->
                    if spec.part == part.label then
                        acc

                    else
                        Dict.update spec.part (\old -> Just (name :: Maybe.withDefault [] old)) acc

                Nothing ->
                    acc

        value : Name -> StableHash.Wide -> StableHash.Wide
        value name =
            case Dict.get name specs of
                Just spec ->
                    Hashes.askValue { early = Set.member name early, late = Set.member name late } spec.offers

                Nothing ->
                    identity
    in
    Set.foldl add Dict.empty (Set.union early late)
        |> Dict.toList
        |> List.map
            (\( label, names ) ->
                let
                    sorted : List Name
                    sorted =
                        List.sortBy (\name -> Maybe.withDefault "" (Maybe.map .symbol (Dict.get name specs))) names
                in
                ( label, sorted, StableHash.finishW (List.foldl value StableHash.initW sorted) )
            )


{-| Returns the hashes of the members of lambda sets in these types, at any depth, sorted.
-}
membersIn : Part -> List Int -> List Name
membersIn part start =
    let
        rows : Array Row
        rows =
            Array.fromList part.rows

        go : Int -> Set Int -> Set Int
        go i seen =
            if Set.member i seen then
                seen

            else
                case Array.get i rows of
                    Just (Row _ _ _ kids) ->
                        List.foldl go (Set.insert i seen) kids

                    Nothing ->
                        seen

        digests : Array Name
        digests =
            (Hashes.tableOf part.strings part.rows).rows
    in
    List.foldl go Set.empty start
        |> Set.toList
        |> List.filter (\i -> Maybe.withDefault False (Maybe.map Codec.isMember (Array.get i rows)))
        |> List.map (digestIn digests)
        |> List.sort
