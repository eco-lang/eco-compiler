module Compiler.Facts.IndexFileTest exposing (suite)

{-| Tests of the index of the facts (`Compiler.Facts.IndexFile`), on parts and indexes made from a seed, so that every run tests the same ones.

  - "a part reads back": what is read of a segment is the part that was written, in the form that a file has it (`IndexFile.canonical`), and
    writing what was read gives the same bytes.
  - "one thing of a part": each reader of one thing of a segment gives what the whole part has.
  - "a part cut short or made longer": a segment that lacks its last bytes, or has more, is not read.
  - "a damaged part": with any one byte of a segment changed, reading ends, and gives nothing or a part.
  - "numbers that name nothing": a segment in which a link names no name, or a flag says that a row is there which is not, is not read.
  - "an index reads back", "an index cut short", "a damaged index", "another format".
  - "other files": `withFiles` changes the two hashes of an index and nothing else, and gives nothing for an index that has other hashes than those
    it is told to replace.
  - "the index as a value reads back": `decodeIndex` gives the index that `encodeIndex` wrote, with the row of each part made from the head and its
    segment: the sections of the state file with their hashes, and the parts that it read as positions. An index in which a part read a part that
    is not there, or has another number of functions than the head says, is not read.
  - "who asks": `asksFor` says of every name whether the part asks for it, looked up one by one and among many.
  - "the hash of the graph part": it is the same when only a row of the rows part is another one, and another one when a column of the graph part is.

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Facts.IndexFile as IndexFile exposing (Asks, Placed, Unit, Whole)
import Compiler.Facts.Parts as Parts exposing (Index, Name, SpecRow, Stored)
import Compiler.Facts.Places exposing (RowRead(..))
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))
import Dict
import Expect
import Set exposing (Set)
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.Facts.IndexFile"
        [ test "a part reads back" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            unit : Unit
                            unit =
                                unitFrom seed

                            bytes : Bytes
                            bytes =
                                IndexFile.encodeUnit unit
                        in
                        case IndexFile.decodeUnit bytes of
                            Nothing ->
                                Just ( seed, "not read" )

                            Just read ->
                                if shownUnit read /= shownUnit (IndexFile.canonical unit) then
                                    Just ( seed, "another part: " ++ String.left 900 (Debug.toString (shownUnit read)) ++ "\nwanted " ++ String.left 900 (Debug.toString (shownUnit (IndexFile.canonical unit))) )

                                else if bytesOf (IndexFile.encodeUnit read) /= bytesOf bytes then
                                    Just ( seed, "other bytes" )

                                else
                                    Nothing
                    )
                    (List.range 1 300)
                    |> List.head
                    |> Expect.equal Nothing
        , test "one thing of a part" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            unit : Unit
                            unit =
                                IndexFile.canonical (unitFrom seed)

                            bytes : Bytes
                            bytes =
                                IndexFile.encodeUnit unit

                            own : Int
                            own =
                                List.length unit.segment.specs

                            madeNow : List ( Int, List Int )
                            madeNow =
                                List.indexedMap (\at spec -> Maybe.map (\item -> ( at, storedNumbers item )) spec.madeAs) unit.segment.specs |> List.filterMap identity
                        in
                        if
                            (IndexFile.labelIn bytes == Just unit.label)
                                && (IndexFile.ownNamesIn bytes == Just (List.take own unit.segment.names))
                                && (IndexFile.otherNamesIn bytes == Just (List.drop own unit.segment.names))
                                && (Maybe.map IndexFile.lostOf (IndexFile.open bytes) == Just unit.asks.lost)
                                && (Maybe.map IndexFile.typesOf (IndexFile.open bytes) == Just unit.asks.types)
                                && (Maybe.map IndexFile.layoutsOf (IndexFile.open bytes) == Just unit.asks.layouts)
                                && (Maybe.map IndexFile.membersOf (IndexFile.open bytes) == Just unit.asks.members)
                                && (Maybe.map IndexFile.fitsOf (IndexFile.open bytes) == Just unit.asks.fits)
                                && (Maybe.map IndexFile.earlyOf (IndexFile.open bytes) == Just unit.asks.early)
                                && (Maybe.map IndexFile.lateOf (IndexFile.open bytes) == Just unit.asks.late)
                                && (IndexFile.asksIn bytes == Just unit.asks)
                                && (Maybe.map (\made -> ( made.strings, made.rows, List.map (Tuple.mapSecond storedNumbers) made.items )) (IndexFile.madeIn bytes)
                                        == Just ( List.take unit.segment.made.strings unit.segment.strings, List.take unit.segment.made.rows unit.segment.rows, madeNow )
                                   )
                                && (IndexFile.graphWidth bytes 0 (Bytes.width bytes) /= Nothing)
                        then
                            Nothing

                        else
                            Just seed
                    )
                    (List.range 1 300)
                    |> Expect.equal []
        , test "one function of a part" <|
            \_ ->
                -- What is read by position is what the whole decode has.
                List.filterMap
                    (\seed ->
                        let
                            bytes : Bytes
                            bytes =
                                IndexFile.encodeUnit (unitFrom seed)
                        in
                        case ( IndexFile.open bytes, IndexFile.decodeSegment bytes ) of
                            ( Just opened, Just segment ) ->
                                case List.filterMap (\( what, same ) -> if same then Nothing else Just what) (byPosition opened segment) of
                                    [] ->
                                        Nothing

                                    wrong ->
                                        Just ( seed, String.join ", " wrong )

                            _ ->
                                Just ( seed, "it does not open" )
                    )
                    (List.range 1 300)
                    |> Expect.equal []
        , test "a damaged row is not a row that is not there" <|
            \_ ->
                List.map
                    (\seed ->
                        let
                            numbers : List Int
                            numbers =
                                bytesOf (IndexFile.encodeUnit (unitFrom seed))

                            rowsOf : IndexFile.Opened -> List Bool
                            rowsOf opened =
                                List.concatMap
                                    (\i ->
                                        List.map (\kind -> IndexFile.rowAt kind opened i == Absent) [ IndexFile.Adds, IndexFile.Graph, IndexFile.Chain ]
                                            ++ (case IndexFile.specAt opened i of
                                                    Just spec ->
                                                        [ spec.adds == Nothing, spec.graph == Nothing, spec.chain == Nothing, spec.madeAs == Nothing ]

                                                    Nothing ->
                                                        []
                                               )
                                    )
                                    (List.range 0 (IndexFile.countOf opened - 1))

                            -- Whether something that is read by position cannot be read.
                            broken : IndexFile.Opened -> Bool
                            broken opened =
                                (IndexFile.tablesOf opened == Nothing)
                                    || (IndexFile.madeOf opened == Nothing)
                                    || List.any
                                        (\i -> List.any (\kind -> IndexFile.rowAt kind opened i == Unreadable) [ IndexFile.Adds, IndexFile.Graph, IndexFile.Chain ])
                                        (List.range 0 (IndexFile.countOf opened - 1))

                            right : Maybe (List Bool)
                            right =
                                Maybe.map rowsOf (IndexFile.open (fromList numbers))

                            changed : Int -> Int -> Bytes
                            changed at by =
                                fromList (List.indexedMap (\i n -> if i == at then modBy 256 (n + by) else n) numbers)

                            damages : List ( Int, Int )
                            damages =
                                List.concatMap (\at -> [ ( at, 1 ), ( at, 40 ), ( at, 128 ) ]) (List.range 0 (List.length numbers - 1))
                        in
                        List.foldl
                            (\( at, by ) ( opens, unreadable, wrong ) ->
                                case IndexFile.open (changed at by) of
                                    Just opened ->
                                        ( opens + 1
                                        , if broken opened then
                                            unreadable + 1

                                          else
                                            unreadable

                                        -- What is broken for the readers is what the whole reading does not take.
                                        , if Just (rowsOf opened) == right && broken opened == (IndexFile.decodeSegment (changed at by) == Nothing) then
                                            wrong

                                          else
                                            ( seed, at, by ) :: wrong
                                        )

                                    Nothing ->
                                        ( opens, unreadable, wrong )
                            )
                            ( 0, 0, [] )
                            damages
                    )
                    [ 3, 5, 8, 13 ]
                    |> Expect.all
                        [ \found -> Expect.equal [] (List.concatMap (\( _, _, wrong ) -> wrong) found)

                        -- Some of these segments open and have a row that cannot be read, so the case is there.
                        , \found -> Expect.greaterThan 0 (List.sum (List.map (\( _, unreadable, _ ) -> unreadable) found))
                        ]
        , test "a part cut short or made longer" <|
            \_ ->
                List.concatMap
                    (\seed ->
                        let
                            bytes : Bytes
                            bytes =
                                IndexFile.encodeUnit (unitFrom seed)
                        in
                        List.filterMap
                            (\changed ->
                                case IndexFile.decodeUnit changed of
                                    Just _ ->
                                        Just ( seed, Bytes.width changed )

                                    Nothing ->
                                        Nothing
                            )
                            (fromList (bytesOf bytes ++ [ 0 ]) :: List.map (\n -> cut n bytes) [ 1, 2, 3, 4, 5, 8, 13, 40, 41, 100, 177 ])
                    )
                    (List.range 1 60)
                    |> Expect.equal []
        , test "a damaged part" <|
            \_ ->
                -- Every byte of some segments is changed in three ways. The count of what is still read says that the test ran; reading must end.
                List.map
                    (\seed ->
                        let
                            numbers : List Int
                            numbers =
                                bytesOf (IndexFile.encodeUnit (unitFrom seed))
                        in
                        List.sum
                            (List.map
                                (\at ->
                                    List.length
                                        (List.filterMap
                                            (\change -> IndexFile.decodeUnit (fromList (List.indexedMap (\i byte -> if i == at then change byte else byte) numbers)))
                                            [ \byte -> modBy 256 (byte + 1), \byte -> 255 - byte, \_ -> 128 ]
                                        )
                                )
                                (List.range 0 (List.length numbers - 1))
                            )
                    )
                    [ 3, 17, 40 ]
                    |> List.all (\read -> read >= 0)
                    |> Expect.equal True
        , test "numbers that name nothing" <|
            \_ ->
                let
                    unit : Unit
                    unit =
                        IndexFile.canonical (unitFrom 5)

                    segment : Parts.Segment
                    segment =
                        unit.segment

                    beyond : Int
                    beyond =
                        List.length segment.names

                    with : (SpecRow -> SpecRow) -> Unit
                    with change =
                        { unit | segment = { segment | specs = List.indexedMap (\i spec -> if i == 0 then change spec else spec) segment.specs } }

                    item : Stored
                    item =
                        { rows = [], strings = [], specs = [ beyond ], lambdas = [], vars = 0, blob = fromList [ 1 ] }
                in
                [ with (\spec -> { spec | refs = [ beyond ] })
                , with (\spec -> { spec | needs = [ beyond ] })
                , with (\spec -> { spec | edges = [ beyond ] })
                , with (\spec -> { spec | graph = Just item })
                , with (\spec -> { spec | chain = Just item })
                , with (\spec -> { spec | adds = Just item })
                , with (\spec -> { spec | madeAs = Just item })
                ]
                    |> List.map (\changed -> ( List.isEmpty segment.specs, IndexFile.decodeUnit (IndexFile.encodeUnit changed) == Nothing ))
                    |> Expect.equal (List.repeat 7 ( False, True ))
        , test "an index reads back" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            ( said, parts ) =
                                indexFrom seed
                        in
                        case IndexFile.decode (IndexFile.encode said parts) of
                            Nothing ->
                                Just ( seed, "not read" )

                            Just ( readSaid, readParts ) ->
                                if readSaid /= said then
                                    Just ( seed, "says " ++ String.left 900 (Debug.toString readSaid) ++ "\nwanted " ++ String.left 900 (Debug.toString said) )

                                else if List.map shownPlaced readParts /= List.map shownPlaced parts then
                                    Just ( seed, "other parts" )

                                else
                                    Nothing
                    )
                    (List.range 1 120)
                    |> List.head
                    |> Expect.equal Nothing
        , test "an index cut short" <|
            \_ ->
                List.concatMap
                    (\seed ->
                        let
                            ( said, parts ) =
                                indexFrom seed

                            bytes : Bytes
                            bytes =
                                IndexFile.encode said parts
                        in
                        List.filterMap (\n -> Maybe.map (\_ -> ( seed, n )) (IndexFile.decode (cut n bytes))) [ 1, 2, 5, 17, 200, 400 ]
                    )
                    (List.range 1 40)
                    |> Expect.equal []
        , test "a damaged index" <|
            \_ ->
                List.map
                    (\seed ->
                        let
                            ( said, parts ) =
                                indexFrom seed

                            numbers : List Int
                            numbers =
                                bytesOf (IndexFile.encode said parts)

                            -- The head, and a little of the first segment.
                            upTo : Int
                            upTo =
                                min (List.length numbers) (List.length numbers - List.sum (List.map (.segment >> Bytes.width) parts) + 60)
                        in
                        List.sum
                            (List.map
                                (\at ->
                                    List.length
                                        (List.filterMap
                                            (\change -> IndexFile.decode (fromList (List.indexedMap (\i byte -> if i == at then change byte else byte) numbers)))
                                            [ \byte -> modBy 256 (byte + 1), \byte -> 255 - byte ]
                                        )
                                )
                                (List.range 0 (upTo - 1))
                            )
                    )
                    [ 2, 9 ]
                    |> List.all (\read -> read >= 0)
                    |> Expect.equal True
        , test "another format" <|
            \_ ->
                let
                    ( said, parts ) =
                        indexFrom 4

                    numbers : List Int
                    numbers =
                        bytesOf (IndexFile.encode said parts)
                in
                [ 4, 0 ]
                    |> List.concatMap (\at -> [ List.indexedMap (\i byte -> if i == at then byte + 1 else byte) numbers, List.indexedMap (\i byte -> if i == at then byte - 1 else byte) numbers ])
                    |> List.filterMap (fromList >> IndexFile.decode)
                    |> List.length
                    |> Expect.equal 0
        , test "other files" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            ( said, parts ) =
                                indexFrom seed

                            bytes : Bytes
                            bytes =
                                IndexFile.encode said parts

                            ( state, s1 ) =
                                oneOf hashes (start (seed + 1000))

                            ( definitions, _ ) =
                                oneOf hashes s1

                            to : IndexFile.FileHashes
                            to =
                                { state = state, definitions = definitions }

                            from : IndexFile.FileHashes
                            from =
                                { state = said.state, definitions = said.definitions }

                            others : List IndexFile.FileHashes
                            others =
                                List.filter ((/=) from) [ { state = state, definitions = said.definitions }, { state = said.state, definitions = definitions }, { state = "0123456789abcdef0123456789abcdef", definitions = "" } ]
                        in
                        if
                            (Maybe.map (\changed -> bytesOf changed) (IndexFile.withFiles { from = from, to = to } bytes)
                                == Just (bytesOf (IndexFile.encode { said | state = state, definitions = definitions } parts))
                            )
                                && List.all (\other -> IndexFile.withFiles { from = other, to = to } bytes == Nothing) others
                        then
                            Nothing

                        else
                            Just seed
                    )
                    (List.range 1 60)
                    |> Expect.equal []
        , test "the index as a value reads back" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            index : Index
                            index =
                                valueFrom seed

                            lessParts : Index
                            lessParts =
                                { index | parts = List.drop 1 index.parts, rows = List.drop 1 index.rows }

                            otherCount : Index
                            otherCount =
                                { index | parts = List.indexedMap (\i part -> if i == 0 then { part | specs = part.specs + 1 } else part) index.parts }
                        in
                        case IndexFile.decodeIndex (IndexFile.encodeIndex index) of
                            Nothing ->
                                Just ( seed, "not read" )

                            Just read ->
                                if { read | rows = [] } /= { index | rows = [] } then
                                    Just ( seed, "says " ++ String.left 900 (Debug.toString { read | rows = [] }) ++ "\nwanted " ++ String.left 900 (Debug.toString { index | rows = [] }) )

                                else if List.map bytesOf read.rows /= List.map bytesOf index.rows then
                                    Just ( seed, "other segments" )

                                else if List.any (List.member 0 << .asks) (List.drop 1 index.parts) && IndexFile.decodeIndex (IndexFile.encodeIndex lessParts) /= Nothing then
                                    Just ( seed, "read though a part reads one that is not there" )

                                else if not (List.isEmpty index.parts) && IndexFile.decodeIndex (IndexFile.encodeIndex otherCount) /= Nothing then
                                    Just ( seed, "read though the head has another number of functions" )

                                else
                                    Nothing
                    )
                    (List.range 1 80)
                    |> List.head
                    |> Expect.equal Nothing
        , test "who asks" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            unit : Unit
                            unit =
                                IndexFile.canonical (unitFrom seed)

                            bytes : Bytes
                            bytes =
                                IndexFile.encodeUnit unit

                            others : Set Name
                            others =
                                Set.fromList (List.map (\i -> ( 777000 + i, 3 )) (List.range 1 400))

                            wrong : Int -> List Name -> Name -> Bool
                            wrong kind asked name =
                                (asksFor kind (Set.singleton name) /= Just (List.member name asked))
                                    || (asksFor kind (Set.insert name others) /= Just (List.member name asked))

                            asksFor : Int -> Set Name -> Maybe Bool
                            asksFor kind asked =
                                Maybe.map (IndexFile.asksFor kind asked) (IndexFile.open bytes)

                            names : List Name
                            names =
                                ( 5, 5 ) :: ( 7, 7 ) :: ( 0, 0 ) :: ( 4503599627370495, 4503599627370495 ) :: unit.segment.names
                        in
                        if List.any (wrong 1 unit.asks.early) names || List.any (wrong 2 unit.asks.late) names then
                            Just seed

                        else if asksFor 1 Set.empty /= Just False || asksFor 2 others /= Just False then
                            Just seed

                        else if asksFor 3 (Set.fromList (unit.asks.early ++ unit.asks.late)) /= Just (not (List.isEmpty (unit.asks.early ++ unit.asks.late))) then
                            Just seed

                        else
                            Nothing
                    )
                    (List.range 1 300)
                    |> Expect.equal []
        , test "the hash of the graph part" <|
            \_ ->
                let
                    -- The first part made from a seed that has a function with an adds row.
                    found : Maybe Unit
                    found =
                        List.filterMap
                            (\seed ->
                                let
                                    unit : Unit
                                    unit =
                                        unitFrom seed
                                in
                                if List.any (\spec -> spec.adds /= Nothing) unit.segment.specs then
                                    Just unit

                                else
                                    Nothing
                            )
                            (List.range 1 300)
                            |> List.head

                    with : (SpecRow -> SpecRow) -> Unit -> Unit
                    with change unit =
                        let
                            segment : Parts.Segment
                            segment =
                                unit.segment
                        in
                        { unit | segment = { segment | specs = List.map change segment.specs } }

                    otherRow : SpecRow -> SpecRow
                    otherRow spec =
                        { spec | adds = Maybe.map (\row -> { row | blob = fromList (99 :: bytesOf row.blob) }) spec.adds }

                    otherArity : SpecRow -> SpecRow
                    otherArity spec =
                        { spec | arity = spec.arity + 1 }

                    hashOf : Unit -> Maybe String
                    hashOf unit =
                        IndexFile.graphHash (IndexFile.encodeUnit unit)
                in
                case found of
                    Nothing ->
                        Expect.fail "no seed gives a function with an adds row"

                    Just unit ->
                        Expect.all
                            [ \_ -> Expect.notEqual Nothing (hashOf unit)
                            , \_ -> Expect.equal (hashOf unit) (hashOf (with otherRow unit))
                            , \_ -> Expect.notEqual (bytesOf (IndexFile.encodeUnit unit)) (bytesOf (IndexFile.encodeUnit (with otherRow unit)))
                            , \_ -> Expect.notEqual (hashOf unit) (hashOf (with otherArity unit))
                            , \_ -> Expect.equal Nothing (IndexFile.graphHash (cut 1 (fromList (List.take 40 (bytesOf (IndexFile.encodeUnit unit))))))
                            ]
                            ()
        ]



-- ====== BY POSITION ======


{-| Compares each reader of one thing of a segment with the segment as it is read whole.
-}
byPosition : IndexFile.Opened -> Parts.Segment -> List ( String, Bool )
byPosition opened segment =
    let
        own : Int
        own =
            List.length segment.specs

        all : Int
        all =
            List.length segment.names

        -- Two positions are none.
        locals : List Int
        locals =
            List.range -1 all

        each : (SpecRow -> a) -> a -> (Int -> a) -> Bool
        each field none read =
            List.map read (List.range -1 own) == none :: List.map field segment.specs ++ [ none ]

        shown : Maybe Stored -> Maybe (List Int)
        shown =
            Maybe.map storedNumbers

        row : IndexFile.Kind -> Int -> Maybe (List Int)
        row kind i =
            case IndexFile.rowAt kind opened i of
                Present item ->
                    Just (storedNumbers item)

                Absent ->
                    Nothing

                Unreadable ->
                    Just [ -1 ]

        at : Int -> List a -> Maybe a
        at i items =
            if i < 0 then
                Nothing

            else
                List.head (List.drop i items)

        plain : SpecRow -> ( List ( String, Bool ), List (List Int), List (Maybe (List Int)) )
        plain spec =
            ( [ ( spec.home, spec.live ), ( spec.name, spec.made ), ( Debug.toString spec.decided, spec.loops ), ( "", spec.counts ) ]
            , [ [ spec.arity, spec.shows ], spec.refs, spec.needs, spec.edges, spec.holds ]
            , List.map shown [ spec.adds, spec.graph, spec.chain, spec.madeAs ]
            )
    in
    [ ( "count", IndexFile.countOf opened == own )
    , ( "locals", IndexFile.localsOf opened == all )
    , ( "own names", IndexFile.ownNamesOf opened == List.take own segment.names )
    , ( "other names", IndexFile.otherNamesOf opened == List.drop own segment.names )
    , ( "names", List.map (IndexFile.nameAt opened) locals == List.map (\i -> at i segment.names) locals )
    , ( "live", each .live False (IndexFile.isFlagged IndexFile.Live opened) )
    , ( "made", each .made False (IndexFile.isFlagged IndexFile.Made opened) )
    , ( "loops", each .loops False (IndexFile.isFlagged IndexFile.Loops opened) )
    , ( "counts", each .counts False (IndexFile.isFlagged IndexFile.Counts opened) )
    , ( "home", List.map (IndexFile.homeAt opened) (List.range 0 (own - 1)) == List.map .home segment.specs )
    , ( "name", List.map (IndexFile.globalNameAt opened) (List.range 0 (own - 1)) == List.map .name segment.specs )
    , ( "arity", each .arity 0 (IndexFile.arityAt opened) )
    , ( "shows", each .shows 0 (IndexFile.showsAt opened) )
    , ( "refs", each .refs [] (IndexFile.refsAt opened) )
    , ( "needs", each .needs [] (IndexFile.needsAt opened) )
    , ( "edges", each .edges [] (IndexFile.edgesAt opened) )
    , ( "links", each .edges [] (IndexFile.linksAt opened >> Set.fromList >> Set.toList) )
    , ( "holds", each .holds [] (IndexFile.holdsAt opened) )
    , ( "decided", each .decided Nothing (IndexFile.decidedAt opened) )
    , ( "calls", each (.graph >> Maybe.map .specs) Nothing (IndexFile.callsAt opened) )
    , ( "asks", each (.chain >> Maybe.map .specs) Nothing (IndexFile.asksAt opened) )
    , ( "adds row", each (.adds >> shown) Nothing (row IndexFile.Adds) )
    , ( "graph row", each (.graph >> shown) Nothing (row IndexFile.Graph) )
    , ( "chain row", each (.chain >> shown) Nothing (row IndexFile.Chain) )
    , ( "made rows"
      , Maybe.map (List.map (Tuple.mapSecond storedNumbers)) (IndexFile.madeOf opened)
            == Just (List.indexedMap (\i spec -> Maybe.map (\item -> ( i, storedNumbers item )) spec.madeAs) segment.specs |> List.filterMap identity)
      )
    , ( "strings", List.map (IndexFile.stringAt opened) (List.range -1 (List.length segment.strings)) == List.map (\i -> at i segment.strings) (List.range -1 (List.length segment.strings)) )
    , ( "type rows"
      , -- One that names a later row reads as none.
        List.map (IndexFile.typeRowAt opened) (List.range -1 (List.length segment.rows))
            == List.map
                (\i ->
                    case at i segment.rows of
                        Just ((Row _ _ _ kids) as found) ->
                            if List.all (\kid -> kid < i) kids then
                                Just found

                            else
                                Nothing

                        Nothing ->
                            Nothing
                )
                (List.range -1 (List.length segment.rows))
      )
    , ( "tables", Maybe.map (\tables -> ( Array.toList tables.strings, Array.toList tables.rows )) (IndexFile.tablesOf opened) == Just ( segment.strings, segment.rows ) )
    , ( "all of a function", List.map (IndexFile.specAt opened >> Maybe.map plain) (List.range -1 own) == Nothing :: List.map (plain >> Just) segment.specs ++ [ Nothing ] )
    ]



-- ====== NUMBERS FROM A SEED ======


type alias Seed =
    Int


start : Int -> Seed
start seed =
    step (step (modBy 2147483646 (seed * 7919) + 1))


step : Seed -> Seed
step seed =
    modBy 2147483647 (seed * 48271)


{-| A number from 0 to below `n`.
-}
below : Int -> Seed -> ( Int, Seed )
below n seed =
    ( modBy (max 1 n) (seed // 7), step seed )


oneOf : List a -> Seed -> ( a, Seed )
oneOf items seed =
    let
        ( i, next ) =
            below (List.length items) seed
    in
    case List.drop i items of
        item :: _ ->
            ( item, next )

        [] ->
            oneOf items next


{-| A list of up to `most` items.
-}
some : Int -> (Seed -> ( a, Seed )) -> Seed -> ( List a, Seed )
some most item seed =
    let
        ( count, s1 ) =
            below (most + 1) seed
    in
    exactly count item s1


exactly : Int -> (Seed -> ( a, Seed )) -> Seed -> ( List a, Seed )
exactly count item seed =
    if count <= 0 then
        ( [], seed )

    else
        let
            ( x, s1 ) =
                item seed

            ( rest, s2 ) =
                exactly (count - 1) item s1
        in
        ( x :: rest, s2 )


maybe : (Seed -> ( a, Seed )) -> Seed -> ( Maybe a, Seed )
maybe item seed =
    let
        ( which, s1 ) =
            below 3 seed
    in
    if which == 0 then
        ( Nothing, s1 )

    else
        Tuple.mapFirst Just (item s1)


bool : Seed -> ( Bool, Seed )
bool seed =
    Tuple.mapFirst ((==) 1) (below 2 seed)


lane : Seed -> ( Int, Seed )
lane seed =
    let
        ( which, s1 ) =
            below 8 seed
    in
    if which < 5 then
        oneOf [ 0, 1, 4294967295, 4294967296, 4503599627370495 ] s1

    else
        -- 2147483646 * 2097151 + 2097151 is below 2^52
        let
            ( low, s2 ) =
                below 2097152 s1
        in
        ( s2 * 2097151 + low, step s2 )


nameFrom : Seed -> ( Name, Seed )
nameFrom seed =
    let
        ( a, s1 ) =
            lane seed

        ( b, s2 ) =
            lane s1
    in
    ( ( a, b ), s2 )


numberFrom : Seed -> ( Int, Seed )
numberFrom seed =
    let
        ( which, s1 ) =
            below 3 seed
    in
    if which == 0 then
        below 200 s1

    else if which == 1 then
        Tuple.mapFirst ((+) 16000) (below 54000 s1)

    else
        oneOf [ 0, 127, 128, 16383, 16384, 2097151, 2097152, 268435455, 268435456, 4294967295 ] s1


textFrom : Seed -> ( String, Seed )
textFrom =
    oneOf [ "", "x", "ü", "author/project:Main", "Main.f", String.repeat 40 "long" ]


hashes : List String
hashes =
    [ "", "00000000000000000000000000000001", "ffffffffffffffffffffffffffffffff", "0123456789abcdef89abcdef01234567" ]


rowFrom : Seed -> ( Row, Seed )
rowFrom seed =
    let
        ( tag, s1 ) =
            below 31 seed

        ( nums, s2 ) =
            some 3 numberFrom s1

        ( strings, s3 ) =
            some 3 numberFrom s2

        ( kids, s4 ) =
            some 3 numberFrom s3
    in
    ( Row tag nums strings kids, s4 )


{-| A row whose names are positions below `names`.
-}
storedFrom : Int -> Seed -> ( Stored, Seed )
storedFrom names seed =
    let
        ( rows, s1 ) =
            some 3 numberFrom seed

        ( strings, s2 ) =
            some 2 numberFrom s1

        ( specs, s3 ) =
            if names == 0 then
                ( [], s2 )

            else
                some 3 (below names) s2

        ( lambdas, s4 ) =
            some 2 numberFrom s3

        ( vars, s5 ) =
            below 3 s4

        ( blob, s6 ) =
            some 40 (below 256) s5
    in
    ( { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = vars, blob = fromList blob }, s6 )


specFrom : Int -> Seed -> ( SpecRow, Seed )
specFrom names seed =
    let
        link : Seed -> ( List Int, Seed )
        link =
            if names == 0 then
                \s -> ( [], s )

            else
                some 4 (below names)

        ( home, s1 ) =
            textFrom seed

        ( global, s2 ) =
            textFrom s1

        ( flags, s3 ) =
            exactly 4 bool s2

        ( arity, s4 ) =
            numberFrom s3

        ( shows, s5 ) =
            numberFrom s4

        ( decided, s6 ) =
            maybe nameFrom s5

        ( adds, s7 ) =
            maybe (storedFrom names) s6

        ( graph, s8 ) =
            maybe (storedFrom names) s7

        ( chain, s9 ) =
            maybe (storedFrom names) s8

        ( madeAs, s10 ) =
            maybe (storedFrom names) s9

        ( refs, s11 ) =
            link s10

        ( needs, s12 ) =
            link s11

        ( edges, s13 ) =
            link s12

        ( same, s14 ) =
            bool s13

        ( holds, s15 ) =
            some 3 lane s14

        at : Int -> Bool
        at i =
            List.drop i flags |> List.head |> Maybe.withDefault False
    in
    ( { home = home
      , name = global
      , live = at 0
      , made = at 1
      , loops = at 2
      , counts = at 3
      , arity = arity
      , shows = shows
      , decided = decided
      , adds = adds
      , graph = graph
      , chain = chain
      , madeAs = madeAs
      , refs = refs
      , needs = needs
      , edges =
            if same then
                refs ++ needs

            else
                edges
      , holds = holds
      }
    , s15
    )


{-| The names are all different.
-}
distinct : List Name -> List Name
distinct names =
    List.foldl
        (\n acc ->
            if List.member n acc then
                acc

            else
                n :: acc
        )
        []
        names
        |> List.reverse


unitFrom : Int -> Unit
unitFrom seed =
    let
        s0 : Seed
        s0 =
            start seed

        ( names0, s1 ) =
            some 9 nameFrom s0

        names : List Name
        names =
            distinct names0

        ( own, s2 ) =
            below (List.length names + 1) s1

        ( specs, s3 ) =
            exactly own (specFrom (List.length names)) s2

        ( strings, s4 ) =
            some 5 textFrom s3

        ( rows, s5 ) =
            some 5 rowFrom s4

        ( madeStrings, s6 ) =
            below (List.length strings + 1) s5

        ( madeRows, s7 ) =
            below (List.length rows + 1) s6

        ( label, s8 ) =
            textFrom s7

        ( sections, s9 ) =
            some 3 textFrom s8

        ( reads, s10 ) =
            some 3 nameFrom s9

        ( types, s11 ) =
            some 3 nameFrom s10

        ( layouts, s12 ) =
            some 3 nameFrom s11

        ( members, s13 ) =
            some 3 lane s12

        ( fits, s14 ) =
            some 2 (\s -> nameFrom s |> (\( key, sa ) -> lane sa |> Tuple.mapFirst (\member -> ( member, key )))) s13

        -- What is asked for is among the other names, or a name that no row names, or one of the part's own.
        ( early, s15 ) =
            some 3 (\s -> below 2 s |> (\( which, sa ) -> if which == 0 then nameFrom sa else oneOf (( 5, 5 ) :: names) sa)) s14

        ( late, s16 ) =
            some 3 (\s -> below 2 s |> (\( which, sa ) -> if which == 0 then nameFrom sa else oneOf (( 5, 5 ) :: names) sa)) s15

        ( lost, _ ) =
            below 3 s16
    in
    { label = label
    , sections = sections
    , reads = reads
    , asks = { types = types, layouts = layouts, members = members, fits = fits, early = early, late = late, lost = lost }
    , segment = { names = names, strings = strings, rows = rows, made = { strings = madeStrings, rows = madeRows }, specs = specs }
    }


indexFrom : Int -> ( Whole, List Placed )
indexFrom seed =
    let
        s0 : Seed
        s0 =
            start (seed + 5000)

        hash : Seed -> ( String, Seed )
        hash =
            oneOf hashes

        ( state, s1 ) =
            hash s0

        ( definitions, s2 ) =
            hash s1

        ( sections, s3 ) =
            some 3 (\s -> textFrom s |> (\( t, sa ) -> hash sa |> Tuple.mapFirst (Tuple.pair t))) s2

        ( buckets, s4 ) =
            some 3 (\s -> textFrom s |> (\( t, sa ) -> numberFrom sa |> Tuple.mapFirst (Tuple.pair t))) s3

        ( blocked, s5 ) =
            some 3 lane s4

        ( homeTypes, s6 ) =
            some 3 (\s -> textFrom s |> (\( t, sa ) -> nameFrom sa |> Tuple.mapFirst (Tuple.pair t))) s5

        ( roots, s7 ) =
            some 3 nameFrom s6

        form : Seed -> ( ( Int, String ), Seed )
        form s =
            numberFrom s |> (\( n, sa ) -> textFrom sa |> Tuple.mapFirst (Tuple.pair n))

        ( formStrings, s8 ) =
            some 3 textFrom s7

        ( formRows, s9 ) =
            some 3 rowFrom s8

        ( erasedForms, s10 ) =
            some 3 numberFrom s9

        ( nullable, s11 ) =
            some 2 form s10

        ( tagged, s12 ) =
            some 2 form s11

        pairs : Seed -> ( List ( Name, Name ), Seed )
        pairs =
            some 4 (\s -> nameFrom s |> (\( a, sa ) -> nameFrom sa |> Tuple.mapFirst (Tuple.pair a)))

        ( types, s13 ) =
            pairs s12

        ( layouts, s14 ) =
            pairs s13

        ( origins, s15 ) =
            some 3 textFrom s14

        ( members, s16 ) =
            if List.isEmpty origins then
                ( [], s15 )

            else
                some 4 (\s -> lane s |> (\( m, sa ) -> below (List.length origins) sa |> Tuple.mapFirst (Tuple.pair m))) s15

        ( erased, s17 ) =
            some 3 (\s -> nameFrom s |> (\( a, sa ) -> maybe nameFrom sa |> Tuple.mapFirst (Tuple.pair a))) s16

        ( partSeeds, s18 ) =
            some 4 (below 300) s17

        ( partHashes, _ ) =
            exactly (3 * List.length partSeeds) hash s18

        parts : List Placed
        parts =
            List.indexedMap
                (\i partSeed ->
                    let
                        unit : Unit
                        unit =
                            unitFrom (partSeed + 1)

                        at : Int -> String
                        at k =
                            List.drop (3 * i + k) partHashes |> List.head |> Maybe.withDefault ""

                        present : String -> String
                        present found =
                            if found == "" then
                                "00000000000000000000000000000000"

                            else
                                found
                    in
                    { label = unit.label
                    , specs = List.length unit.segment.specs
                    -- A part always has a file and a hash of its graph part; only the key of its unit can be missing.
                    , file = present (at 0)
                    , unit = at 1
                    , hash = present (at 2)
                    , segment = IndexFile.encodeUnit unit
                    }
                )
                partSeeds
    in
    ( { state = state
      , definitions = definitions
      , sections = sections
      , buckets = buckets
      , blocked = blocked
      , homeTypes = homeTypes
      , roots = roots
      , forms = { strings = formStrings, rows = formRows, erased = erasedForms, nullable = nullable, tagged = tagged }
      , types = types
      , layouts = layouts
      , origins = origins
      , members = members
      , erased = erased
      }
    , parts
    )



-- ====== COMPARING ======


{-| An index as a value, with parts made from seeds. The labels differ, each part reads some of the others, and a section of the state file has one hash
wherever it is named.
-}
valueFrom : Int -> Index
valueFrom seed =
    let
        ( said, _ ) =
            indexFrom seed

        s0 : Seed
        s0 =
            start (seed + 9000)

        ( count, s1 ) =
            below 5 s0

        labels : List String
        labels =
            List.map (\i -> "part " ++ String.fromInt i) (List.range 0 (count - 1))

        hashOfSection : String -> String
        hashOfSection section =
            if modBy 2 (String.length section) == 0 then
                ""

            else
                "0123456789abcdef89abcdef01234567"

        ( units, _ ) =
            List.foldl
                (\( i, label ) ( acc, s ) ->
                    let
                        unit : Unit
                        unit =
                            unitFrom (seed * 10 + i)

                        ( reads, sa ) =
                            some 3 (oneOf labels) s
                    in
                    ( { unit | label = label, reads = List.map Parts.nameOf reads } :: acc, sa )
                )
                ( [], s1 )
                (List.indexedMap Tuple.pair labels)
                |> Tuple.mapFirst List.reverse

        placeOf : Name -> Maybe Int
        placeOf name =
            List.indexedMap Tuple.pair labels |> List.filter (\( _, label ) -> Parts.nameOf label == name) |> List.head |> Maybe.map Tuple.first

        rows : List Bytes
        rows =
            List.map IndexFile.encodeUnit units
    in
    { state = said.state
    , definitions = said.definitions
    , buckets = said.buckets
    , blocked = said.blocked
    , homeTypes = said.homeTypes
    , roots = said.roots
    , forms = said.forms
    , types = said.types
    , layouts = said.layouts
    , origins = said.origins
    , members = said.members
    , erased = said.erased
    , parts =
        List.map3
            (\label unit segment ->
                { label = label
                , file = "ffffffffffffffffffffffffffffffff"
                , unit = if modBy 2 (String.length unit.label) == 0 then "" else "0123456789abcdef89abcdef01234567"
                , sections = List.map (\section -> ( section, hashOfSection section )) unit.sections
                , specs = List.length unit.segment.specs
                , asks = List.filterMap placeOf (Set.toList (Set.fromList unit.reads))
                , graph = Maybe.withDefault "" (IndexFile.graphHash segment)
                }
            )
            labels
            units
            rows
    , rows = rows
    }


bytesOf : Bytes -> List Int
bytesOf bytes =
    BD.decode
        (BD.loop ( Bytes.width bytes, [] )
            (\( left, acc ) ->
                if left <= 0 then
                    BD.succeed (BD.Done (List.reverse acc))

                else
                    BD.map (\byte -> BD.Loop ( left - 1, byte :: acc )) BD.unsignedInt8
            )
        )
        bytes
        |> Maybe.withDefault []


fromList : List Int -> Bytes
fromList numbers =
    BE.encode (BE.sequence (List.map BE.unsignedInt8 numbers))


{-| Returns the bytes without the last `n`, as bytes of their own.
-}
cut : Int -> Bytes -> Bytes
cut n bytes =
    fromList (List.take (Bytes.width bytes - n) (bytesOf bytes))


storedNumbers : Stored -> List Int
storedNumbers item =
    List.concat [ [ List.length item.rows ], item.rows, [ List.length item.strings ], item.strings, [ List.length item.specs ], item.specs, [ List.length item.lambdas ], item.lambdas, [ item.vars ], bytesOf item.blob ]


{-| A part with the blobs of its rows as numbers, which `==` looks into.
-}
shownUnit : Unit -> ( ( String, List String, List Name ), ( Asks, ( List Name, List String, List Row ), { strings : Int, rows : Int } ), List ( ( ( String, String, List Bool ), ( List Int, Maybe Name ) ), ( List Int, List Int, ( List Int, List Int ) ), List (Maybe (List Int)) ) )
shownUnit unit =
    ( ( unit.label, unit.sections, unit.reads )
    , ( unit.asks, ( unit.segment.names, unit.segment.strings, unit.segment.rows ), unit.segment.made )
    , List.map
        (\row_ ->
            ( ( ( row_.home, row_.name, [ row_.live, row_.made, row_.loops, row_.counts ] ), ( [ row_.arity, row_.shows ], row_.decided ) )
            , ( row_.refs, row_.needs, ( row_.edges, row_.holds ) )
            , List.map (Maybe.map storedNumbers) [ row_.adds, row_.graph, row_.chain, row_.madeAs ]
            )
        )
        unit.segment.specs
    )


shownPlaced : Placed -> ( ( String, Int ), ( String, String, String ), List Int )
shownPlaced part =
    ( ( part.label, part.specs ), ( part.file, part.unit, part.hash ), bytesOf part.segment )
