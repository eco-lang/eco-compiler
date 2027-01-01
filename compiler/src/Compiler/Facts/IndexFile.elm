module Compiler.Facts.IndexFile exposing
    ( format
    , Unit, Asks, canonical, encodeUnit, decodeUnit, decodeSegment, graphWidth, graphHash
    , labelIn, sectionsIn, readsIn, ownNamesIn, otherNamesIn, madeIn, asksIn, askedMembersIn
    , Opened, open, lostOf, typesOf, layoutsOf, membersOf, fitsOf, earlyOf, lateOf, asksFor
    , countOf, localsOf, ownNamesOf, otherNamesOf, nameAt, Flag(..), isFlagged, homeAt, globalNameAt, arityAt, showsAt, refsAt, needsAt, edgesAt, linksAt, holdsAt, callsAt, asksAt, decidedAt
    , Kind(..), rowAt, madeOf, tablesOf, typeRowAt, stringAt, specAt
    , encodeIndex, decodeIndex
    , Whole, Placed, encode, decode, FileHashes, withFiles
    )

{-| The index of the facts that a build leaves for the next one: one file for each entry point, which says what the build knew of the whole
program, names the file of each part (`Compiler.Facts.UnitFile`), and has for each part a _segment_ with what the whole program needs of its
functions: their names, flags and links, and what the part asks of the rest of the program.

All numbers are little end first. A _column_ is a run of numbers of one width: `u8`, `u16`, `u32`, or a _lane_, which is half of a name
(`Parts.Name`) written as a float of 64 bits. A name is two lanes in two columns, A and B. _Compact_ bytes are numbers of 7 bits a byte (`v`), texts
after their width, and names of 13 bytes, as `Compiler.Facts.Places` reads them. A _hash_ is 16 bytes.

    file
       0  magic       0x39494345
       4  format      10
       8  directory   29 numbers of 32 bits: where each section of the head ends, from the start of the file
     124  the sections of the head
          the segments of the parts, in the order of the head's columns

    head
       0  counts          u32 x 7: parts, functions, types, layouts, members, origins, erased types
       1  files           34 bytes at 152: the state file and the definitions file, each a byte (1: there is one) and a hash
       2  labelA          lane x parts: the name of the label of each part
       3  labelB
       4  segEnd          u32 x parts: where the segment of each ends, from the start of the segments
       5  specCount       u32 x parts: how many functions each has
       6  unitFlags       u8 x parts: 1 when the unit of the part has a key
       7  fileHash        hash x parts: what names the file of the part
       8  unitKey         hash x parts: the key of the unit in the fragment cache, zeros when it has none
       9  segHash         hash x parts: the hash of the graph part of the segment
      10  globals         compact: the sections of the state file (text, a byte and then a hash if the byte is 1), the units of each module (text, v),
                          the blocked members (two v each), the open declared types of each part (text, name), the roots (names); each a list after
                          its count
      11  typeKeyA        lane x types: every custom type before the representations were chosen, by the hash of its layout key, in the order of the
      12  typeKeyB        keys, and a hash of what was chosen for it
      13  typeSaidA
      14  typeSaidB
      15  layoutKeyA      lane x layouts: the same after they were chosen, with a hash of what decides the layout
      16  layoutKeyB
      17  layoutSaidA
      18  layoutSaidB
      19  memberHash      lane x members: every member of a lambda set that a part asks for, in order
      20  memberOrigin    u32 x members: what it stands for, a position in the origins
      21  originEnd       u32 x origins: where the text of each ends in the next section
      22  originBytes     UTF-8
      23  erasedKeyA      lane x erased: the types that are another one once wrappers are erased
      24  erasedKeyB
      25  erasedSaidA     the other type, 0 when there is none
      26  erasedSaidB
      27  erasedHas       u8 x erased: 1 when there is another type
      28  forms           compact: the types that did not get the ordinary representation, with tables of their own: strings (texts), type rows,
                          erased (list), nullable (v, text), tagged (v, text)

A segment has two parts, one after the other. The **graph part** is what questions about the whole program read; it says nothing of another part but
names and nothing of the file of its part, so it is the same bytes in every index of a program in which the part is the same, and the head has its hash.
The **rows part** has the three rows of each function that every build still reads of the whole program (`adds`, `graph`, `chain`). The file of the
part has these rows as well; the rows part goes when the last of its readers asks by function.

    graph part: a directory of 44 numbers of 32 bits (where each section ends, from the start of the segment), then the sections
       0  counts          u32 x 10: own functions, foreign names, parts read, texts, decided, made, strings and type rows of the made rows, lost, fits
       1  meta            compact: the label (text), the names of the part's sections of the state file (list of texts)
       2  readA           lane x reads: the names of the labels of the parts whose files the part read, in order
       3  readB
       4  nameA           lane x (own + foreign): the names. A local number is a position here: the part's own functions in their order, then every
       5  nameB           other function that the segment names or the part asks for, in the order of the names
       6  sortedA         lane x own: lane A of the own names in the order of the names
       7  sortedAt        u32 x own: the local number of each of these
       8  foreignAsk      u8 x foreign: 1 a step before the end of inlining asked for it, 2 a later one did
       9  flags           u16 x own: 1 live, 2 made, 4 loops, 8 counts, 16 edges are written, 32 decided, 64 has an adds row, 128 a graph row,
                          256 a chain row, 512 a madeAs row
      10  arity           u32 x own (`Parts.SpecRow`)
      11  shows           u32 x own
      12  home            u32 x own: a text
      13  name            u32 x own: a text
      14  textEnd         u32 x texts: where each ends in the next section
      15  textBytes       UTF-8: the homes and names of the part's functions, each once, in the order in which they are first needed
      16  refsEnd         u32 x own: where the references of each function end in the next section, counted in numbers
      17  refs            u32: local numbers
      18  needsEnd
      19  needs
      20  edgesEnd        the edges of a function without flag 16 are its references and needs together, and none are written
      21  edges
      22  holdsEnd        u32 x own
      23  holds           lanes: hashes of members
      24  callsEnd        u32 x own
      25  calls           u32: the names that the graph row of the function names, as local numbers
      26  chainEnd        u32 x own
      27  chainNames      u32: the names that its chain row names
      28  decidedA        lane x decided: the hash of what was decided, for the functions with flag 32, in their order
      29  decidedB
      30  askTypesA       lanes: the custom types that the part asks for before the representations were chosen, by key
      31  askTypesB
      32  askLayoutsA     lanes: the custom types whose layout it asks for
      33  askLayoutsB
      34  askMembers      lanes: the members of lambda sets that it asks for
      35  fitMember       lane x fits: the fits that it asks for: a member and the key of a type
      36  fitA
      37  fitB
      38  madeEnd         u32 x made: where the madeAs row of each function with flag 512 ends in the next section, in their order
      39  madeBytes       rows (`Places.stored`): names are local numbers, strings and type rows positions in the two tables that follow
      40  madeStringEnd   u32 x strings of the made rows
      41  madeStringBytes UTF-8
      42  madeRowEnd      u32 x type rows of the made rows
      43  madeRowBytes    type rows (`Places.typeRow`)

    rows part: a directory of 10 numbers of 32 bits (from the start of the rows part), then the sections
       0  stringEnd       u32 x strings: the strings of the three rows. Their numbers go on from those of the made rows
       1  stringBytes
       2  rowEnd          u32 x type rows, numbered likewise
       3  rowBytes
       4  addsEnd         u32 x own: where the adds row of each function ends; a function without one has no bytes
       5  addsBytes
       6  graphEnd
       7  graphBytes
       8  chainEnd
       9  chainBytes

**Damaged bytes.** The store checks the hash of the file before any of it is read here. `decode` checks the head before it uses a count: the
directory rises and ends inside the file, every column has the width that its count asks for, and the segments end with the file. `decodeUnit` checks a
segment likewise, and then that every local number, text and position names something. What does not fit is `Nothing`.

@docs format
@docs Unit, Asks, canonical, encodeUnit, decodeUnit, decodeSegment, graphWidth, graphHash
@docs labelIn, sectionsIn, readsIn, ownNamesIn, otherNamesIn, madeIn, asksIn, askedMembersIn
@docs Opened, open, lostOf, typesOf, layoutsOf, membersOf, fitsOf, earlyOf, lateOf, asksFor


# One function of an opened segment

The functions of a part are asked for by their position among its own functions. A position that is none gives what nothing says: `False`, 0, an empty list.

@docs countOf, localsOf, ownNamesOf, otherNamesOf, nameAt, Flag, isFlagged, homeAt, globalNameAt, arityAt, showsAt, refsAt, needsAt, edgesAt, linksAt, holdsAt, callsAt, asksAt, decidedAt
@docs Kind, rowAt, madeOf, tablesOf, typeRowAt, stringAt, specAt


# The file

@docs encodeIndex, decodeIndex
@docs Whole, Placed, encode, decode, FileHashes, withFiles

-}

import Array exposing (Array)
import Bitwise
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as BE
import Compiler.Facts.Parts as Parts exposing (Forms, Index, Name, PartRow, Segment, SpecRow, Stored)
import Compiler.Facts.Places as P exposing (RowRead(..))
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row)
import Dict exposing (Dict)
import Eco.Hash
import Fast
import Set exposing (Set)
import Utils.Bytes.Encode as UE


{-| The version of this file. It has to change with the layout and with that of a row (`Compiler.Facts.Rows`).
-}
format : Int
format =
    10


magic : Int
magic =
    0x39494345


headSections : Int
headSections =
    29


{-| Where the first section of the head starts.
-}
headAt : Int
headAt =
    8 + 4 * headSections


{-| Where the hashes of the state file and the definitions file are, and how wide.
-}
filesAt : Int
filesAt =
    headAt + 28


filesWidth : Int
filesWidth =
    34


graphSections : Int
graphSections =
    44


rowSections : Int
rowSections =
    10



-- ====== A PART ======


{-| What a part asks of the rest of the program, in terms that are the same in every build: custom types by the hashes of their layout keys, members of
lambda sets by their hashes, the fits with the hash of the member and the key of the type (`Compiler.Facts.Shapes`), and functions of other parts by
their names: `early` those that a step before the end of inlining asks for, and `late` those that a later one does. `lost` counts what had no such
form. A part with any is concerned by every change.
-}
type alias Asks =
    { types : List Name
    , layouts : List Name
    , members : List Int
    , fits : List ( Int, Name )
    , early : List Name
    , late : List Name
    , lost : Int
    }


{-| What the index says of a part beside what the head has of it: its label, the names of its sections of the state file, the names of the labels of
the parts whose files it read, what it asks for, and the rows of its functions with their tables (`Parts.Segment`).
-}
type alias Unit =
    { label : String
    , sections : List String
    , reads : List Name
    , asks : Asks
    , segment : Segment
    }


{-| Returns a part as a file has it: after its own names come all other names that its rows name or that it asks for, in order; the edges of a function
are in the order of their numbers; and the parts that it read are in order. `decodeUnit` gives this form, and `encodeUnit` writes it whatever it is
given. So two parts that say the same have the same bytes.

A function that the part asks for and that is its own is not asked of another part. It counts in `lost`.

-}
canonical : Unit -> Unit
canonical unit =
    let
        segment : Segment
        segment =
            unit.segment

        own : Int
        own =
            List.length segment.specs

        ownNames : List Name
        ownNames =
            List.take own segment.names

        ownSet : Set Name
        ownSet =
            Set.fromList ownNames

        ( early, ownEarly ) =
            List.partition (\name -> not (Set.member name ownSet)) unit.asks.early

        ( late, ownLate ) =
            List.partition (\name -> not (Set.member name ownSet)) unit.asks.late

        foreign : List Name
        foreign =
            List.foldl Set.insert (List.foldl Set.insert (Set.fromList (List.drop own segment.names)) early) late
                |> (\all -> Set.diff all ownSet)
                |> Set.toList

        names : List Name
        names =
            ownNames ++ foreign

        -- The first place of each name.
        localOf : Dict Name Int
        localOf =
            List.foldr (\name ( i, acc ) -> ( i - 1, Dict.insert name i acc )) ( List.length names - 1, Dict.empty ) names |> Tuple.second

        before : Array Name
        before =
            Array.fromList segment.names

        -- A position that names nothing gets a number that names nothing either.
        renumber : Int -> Int
        renumber old =
            case Array.get old before |> Maybe.andThen (\name -> Dict.get name localOf) of
                Just local ->
                    local

                Nothing ->
                    List.length names

        item : Maybe Stored -> Maybe Stored
        item =
            Maybe.map (\row -> { row | specs = List.map renumber row.specs })

        spec : SpecRow -> SpecRow
        spec row =
            { row
                | refs = List.map renumber row.refs
                , needs = List.map renumber row.needs
                , edges = Set.toList (Set.fromList (List.map renumber row.edges))
                , adds = item row.adds
                , graph = item row.graph
                , chain = item row.chain
                , madeAs = item row.madeAs
            }

        asks : Asks
        asks =
            unit.asks
    in
    { label = unit.label
    , sections = unit.sections
    , reads = Set.toList (Set.fromList unit.reads)
    , asks = { asks | early = Set.toList (Set.fromList early), late = Set.toList (Set.fromList late), lost = asks.lost + List.length ownEarly + List.length ownLate }
    , segment = { names = names, strings = segment.strings, rows = segment.rows, made = segment.made, specs = List.map spec segment.specs }
    }


{-| Writes the segment of a part (`canonical`): its two parts one after the other.
-}
encodeUnit : Unit -> Bytes
encodeUnit given =
    let
        unit : Unit
        unit =
            canonical given

        segment : Segment
        segment =
            unit.segment

        specs : List SpecRow
        specs =
            segment.specs

        own : Int
        own =
            List.length specs

        ownNames : List Name
        ownNames =
            List.take own segment.names

        foreign : List Name
        foreign =
            List.drop own segment.names

        sorted : List ( Name, Int )
        sorted =
            List.sortBy Tuple.first (List.indexedMap (\i name -> ( name, i )) ownNames)

        early : Set Name
        early =
            Set.fromList unit.asks.early

        late : Set Name
        late =
            Set.fromList unit.asks.late

        ( placeByText, texts ) =
            List.foldl
                (\text ( at, acc ) ->
                    if Dict.member text at then
                        ( at, acc )

                    else
                        ( Dict.insert text (Dict.size at) at, text :: acc )
                )
                ( Dict.empty, [] )
                (List.concatMap (\spec -> [ spec.home, spec.name ]) specs)
                |> Tuple.mapSecond List.reverse

        placeOf : String -> Int
        placeOf text =
            Maybe.withDefault 0 (Dict.get text placeByText)

        both : SpecRow -> List Int
        both spec =
            Set.toList (Set.fromList (spec.refs ++ spec.needs))

        flagsOf : SpecRow -> Int
        flagsOf spec =
            flag 1 spec.live
                + flag 2 spec.made
                + flag 4 spec.loops
                + flag 8 spec.counts
                + flag 16 (spec.edges /= both spec)
                + flag 32 (spec.decided /= Nothing)
                + flag 64 (spec.adds /= Nothing)
                + flag 128 (spec.graph /= Nothing)
                + flag 256 (spec.chain /= Nothing)
                + flag 512 (spec.madeAs /= Nothing)

        edgesOf : SpecRow -> List Int
        edgesOf spec =
            if spec.edges /= both spec then
                spec.edges

            else
                []

        namesIn : Maybe Stored -> List Int
        namesIn row =
            Maybe.withDefault [] (Maybe.map .specs row)

        decided : List Name
        decided =
            List.filterMap .decided specs

        made : List Bytes
        made =
            List.filterMap (.madeAs >> Maybe.map (\row -> BE.encode (P.storedE row))) specs

        madeStrings : List String
        madeStrings =
            List.take segment.made.strings segment.strings

        madeRows : List Row
        madeRows =
            List.take segment.made.rows segment.rows

        rowsOf : (SpecRow -> Maybe Stored) -> List Bytes
        rowsOf field =
            List.map (\spec -> Maybe.withDefault noBytes (Maybe.map (\row -> BE.encode (P.storedE row)) (field spec))) specs

        ( refsEnd, refs ) =
            ends (List.map .refs specs)

        ( needsEnd, needs ) =
            ends (List.map .needs specs)

        ( edgesEnd, edges ) =
            ends (List.map edgesOf specs)

        ( holdsEnd, holds ) =
            ends (List.map .holds specs)

        ( callsEnd, calls ) =
            ends (List.map (.graph >> namesIn) specs)

        ( chainEnd, chainNames ) =
            ends (List.map (.chain >> namesIn) specs)

        graph : List Bytes
        graph =
            [ u32s
                [ own
                , List.length foreign
                , List.length unit.reads
                , List.length texts
                , List.length decided
                , List.length made
                , List.length madeStrings
                , List.length madeRows
                , unit.asks.lost
                , List.length unit.asks.fits
                ]
            , BE.encode (BE.sequence [ Codec.stringE unit.label, Codec.listE Codec.stringE unit.sections ])
            , lanes (List.map Tuple.first unit.reads)
            , lanes (List.map Tuple.second unit.reads)
            , lanes (List.map Tuple.first segment.names)
            , lanes (List.map Tuple.second segment.names)
            , lanes (List.map (Tuple.first >> Tuple.first) sorted)
            , u32s (List.map Tuple.second sorted)
            , u8s (List.map (\name -> flag 1 (Set.member name early) + flag 2 (Set.member name late)) foreign)
            , u16s (List.map flagsOf specs)
            , u32s (List.map .arity specs)
            , u32s (List.map .shows specs)
            , u32s (List.map (.home >> placeOf) specs)
            , u32s (List.map (.name >> placeOf) specs)
            , u32s (textEnds texts)
            , BE.encode (BE.sequence (List.map BE.string texts))
            , u32s refsEnd
            , u32s refs
            , u32s needsEnd
            , u32s needs
            , u32s edgesEnd
            , u32s edges
            , u32s holdsEnd
            , lanes holds
            , u32s callsEnd
            , u32s calls
            , u32s chainEnd
            , u32s chainNames
            , lanes (List.map Tuple.first decided)
            , lanes (List.map Tuple.second decided)
            , lanes (List.map Tuple.first unit.asks.types)
            , lanes (List.map Tuple.second unit.asks.types)
            , lanes (List.map Tuple.first unit.asks.layouts)
            , lanes (List.map Tuple.second unit.asks.layouts)
            , lanes unit.asks.members
            , lanes (List.map Tuple.first unit.asks.fits)
            , lanes (List.map (Tuple.second >> Tuple.first) unit.asks.fits)
            , lanes (List.map (Tuple.second >> Tuple.second) unit.asks.fits)
            , u32s (widthEnds made)
            , joined made
            , u32s (textEnds madeStrings)
            , BE.encode (BE.sequence (List.map BE.string madeStrings))
            , u32s (List.foldl (\row ( end, acc ) -> ( end + P.rowWidth row, (end + P.rowWidth row) :: acc )) ( 0, [] ) madeRows |> Tuple.second |> List.reverse)
            , BE.encode (BE.sequence (List.map Codec.rowEncoder madeRows))
            ]

        strings : List String
        strings =
            List.drop segment.made.strings segment.strings

        typeRows : List Row
        typeRows =
            List.drop segment.made.rows segment.rows

        adds : List Bytes
        adds =
            rowsOf .adds

        graphRows : List Bytes
        graphRows =
            rowsOf .graph

        chain : List Bytes
        chain =
            rowsOf .chain

        rows : List Bytes
        rows =
            [ u32s (textEnds strings)
            , BE.encode (BE.sequence (List.map BE.string strings))
            , u32s (List.foldl (\row ( end, acc ) -> ( end + P.rowWidth row, (end + P.rowWidth row) :: acc )) ( 0, [] ) typeRows |> Tuple.second |> List.reverse)
            , BE.encode (BE.sequence (List.map Codec.rowEncoder typeRows))
            , u32s (widthEnds adds)
            , joined adds
            , u32s (widthEnds graphRows)
            , joined graphRows
            , u32s (widthEnds chain)
            , joined chain
            ]
    in
    BE.encode (BE.sequence [ framed graph, framed rows ])


noBytes : Bytes
noBytes =
    BE.encode (BE.sequence [])


flag : Int -> Bool -> Int
flag bit there =
    if there then
        bit

    else
        0


u8s : List Int -> Bytes
u8s xs =
    BE.encode (BE.sequence (List.map BE.unsignedInt8 xs))


u16s : List Int -> Bytes
u16s xs =
    BE.encode (BE.sequence (List.map (BE.unsignedInt16 LE) xs))


u32s : List Int -> Bytes
u32s xs =
    BE.encode (BE.sequence (List.map (BE.unsignedInt32 LE) xs))


lanes : List Int -> Bytes
lanes xs =
    BE.encode (BE.sequence (List.map (\x -> BE.float64 LE (toFloat x)) xs))


joined : List Bytes -> Bytes
joined pieces =
    BE.encode (BE.sequence (List.map BE.bytes pieces))


{-| The end of each list in all of them one after the other, counted in items, and all of them one after the other.
-}
ends : List (List a) -> ( List Int, List a )
ends lists =
    ( List.foldl (\list ( at, acc ) -> ( at + List.length list, (at + List.length list) :: acc )) ( 0, [] ) lists |> Tuple.second |> List.reverse
    , List.concat lists
    )


{-| The end of each text in all of them one after the other, in bytes.
-}
textEnds : List String -> List Int
textEnds texts =
    List.foldl (\text ( at, acc ) -> ( at + BE.getStringWidth text, (at + BE.getStringWidth text) :: acc )) ( 0, [] ) texts |> Tuple.second |> List.reverse


widthEnds : List Bytes -> List Int
widthEnds pieces =
    List.foldl (\piece ( at, acc ) -> ( at + Bytes.width piece, (at + Bytes.width piece) :: acc )) ( 0, [] ) pieces |> Tuple.second |> List.reverse


{-| A directory of where each section ends, from the start of the directory, and then the sections.
-}
framed : List Bytes -> BE.Encoder
framed sections =
    BE.sequence
        (BE.sequence
            (List.foldl (\section ( at, acc ) -> ( at + Bytes.width section, BE.unsignedInt32 LE (at + Bytes.width section) :: acc )) ( 4 * List.length sections, [] ) sections
                |> Tuple.second
                |> List.reverse
            )
            :: List.map BE.bytes sections
        )



-- ====== READING A SEGMENT ======


{-| A segment whose two directories and counts were checked: where it starts in the bytes, where its rows part starts, and its counts.
-}
type alias Seg =
    { bytes : Bytes
    , at : Int
    , rowsAt : Int
    , end : Int
    , own : Int
    , foreign : Int
    , reads : Int
    , texts : Int
    , decided : Int
    , made : Int
    , madeStrings : Int
    , madeRows : Int
    , lost : Int
    , fits : Int
    }


{-| Where a section of the graph part starts.
-}
gAt : Seg -> Int -> Int
gAt seg section =
    if section == 0 then
        seg.at + 4 * graphSections

    else
        seg.at + P.wordAt seg.bytes (seg.at + 4 * (section - 1))


gEnd : Seg -> Int -> Int
gEnd seg section =
    seg.at + P.wordAt seg.bytes (seg.at + 4 * section)


gWidth : Seg -> Int -> Int
gWidth seg section =
    gEnd seg section - gAt seg section


rAt : Seg -> Int -> Int
rAt seg section =
    if section == 0 then
        seg.rowsAt + 4 * rowSections

    else
        seg.rowsAt + P.wordAt seg.bytes (seg.rowsAt + 4 * (section - 1))


rEnd : Seg -> Int -> Int
rEnd seg section =
    seg.rowsAt + P.wordAt seg.bytes (seg.rowsAt + 4 * section)


rWidth : Seg -> Int -> Int
rWidth seg section =
    rEnd seg section - rAt seg section


{-| Returns how wide the graph part of the segment that starts at a position is, or `Nothing` when its directory does not rise or ends beyond `end`.
-}
graphWidth : Bytes -> Int -> Int -> Maybe Int
graphWidth bytes at end =
    if at + 4 * graphSections > end then
        Nothing

    else
        let
            width : Int
            width =
                P.wordAt bytes (at + 4 * (graphSections - 1))
        in
        if at + width <= end && P.rising bytes at graphSections (4 * graphSections) width then
            Just width

        else
            Nothing


{-| Returns the hash of the graph part of a segment, which is all of the bytes, or `Nothing` when its directory does not fit. It is what the index has
of the part in its head (`Parts.PartRow`).
-}
graphHash : Bytes -> Maybe String
graphHash segment =
    graphWidth segment 0 (Bytes.width segment)
        |> Maybe.map (\width -> Eco.Hash.bytes128 (Tuple.second (Fast.bytes width segment 0)))


{-| Checks the segment between two positions: both directories rise and end where they must, and every column has the width that its count asks for.
After it, a count of the segment is at most a quarter of its width, and a section read by its count lies inside the segment.
-}
segAt : Bytes -> Int -> Int -> Maybe Seg
segAt bytes at end =
    case graphWidth bytes at end of
        Nothing ->
            Nothing

        Just width ->
            let
                rowsAt : Int
                rowsAt =
                    at + width

                count : Int -> Int
                count i =
                    P.wordAt bytes (at + 4 * graphSections + 4 * i)

                seg : Seg
                seg =
                    { bytes = bytes
                    , at = at
                    , rowsAt = rowsAt
                    , end = end
                    , own = count 0
                    , foreign = count 1
                    , reads = count 2
                    , texts = count 3
                    , decided = count 4
                    , made = count 5
                    , madeStrings = count 6
                    , madeRows = count 7
                    , lost = count 8
                    , fits = count 9
                    }

                g : Int -> Int -> Bool
                g section wide =
                    gWidth seg section == wide

                r : Int -> Int -> Bool
                r section wide =
                    rWidth seg section == wide

                -- A section of items of a width, whose count is what the column of ends before it ends with.
                cut : Int -> Int -> Int -> Bool
                cut section each count_ =
                    gWidth seg section == 4 * count_ && modBy each (gWidth seg (section + 1)) == 0 && P.rising bytes (gAt seg section) count_ 0 (gWidth seg (section + 1) // each)

                cutRows : Int -> Int -> Int -> Bool
                cutRows section each count_ =
                    rWidth seg section == 4 * count_ && modBy each (rWidth seg (section + 1)) == 0 && P.rising bytes (rAt seg section) count_ 0 (rWidth seg (section + 1) // each)
            in
            if
                (rowsAt + 4 * rowSections <= end)
                    && P.rising bytes rowsAt rowSections (4 * rowSections) (end - rowsAt)
                    -- The counts are read only now that their section is known to be there.
                    && (gWidth seg 0 == 40)
                    && g 2 (8 * seg.reads)
                    && g 3 (8 * seg.reads)
                    && g 4 (8 * (seg.own + seg.foreign))
                    && g 5 (8 * (seg.own + seg.foreign))
                    && g 6 (8 * seg.own)
                    && g 7 (4 * seg.own)
                    && g 8 seg.foreign
                    && g 9 (2 * seg.own)
                    && g 10 (4 * seg.own)
                    && g 11 (4 * seg.own)
                    && g 12 (4 * seg.own)
                    && g 13 (4 * seg.own)
                    && cut 14 1 seg.texts
                    && cut 16 4 seg.own
                    && cut 18 4 seg.own
                    && cut 20 4 seg.own
                    && cut 22 8 seg.own
                    && cut 24 4 seg.own
                    && cut 26 4 seg.own
                    && g 28 (8 * seg.decided)
                    && g 29 (8 * seg.decided)
                    && (modBy 8 (gWidth seg 30) == 0)
                    && g 31 (gWidth seg 30)
                    && (modBy 8 (gWidth seg 32) == 0)
                    && g 33 (gWidth seg 32)
                    && (modBy 8 (gWidth seg 34) == 0)
                    && g 35 (8 * seg.fits)
                    && g 36 (8 * seg.fits)
                    && g 37 (8 * seg.fits)
                    && cut 38 1 seg.made
                    && cut 40 1 seg.madeStrings
                    && cut 42 1 seg.madeRows
                    && (modBy 4 (rWidth seg 0) == 0)
                    && cutRows 0 1 (rWidth seg 0 // 4)
                    && (modBy 4 (rWidth seg 2) == 0)
                    && cutRows 2 1 (rWidth seg 2 // 4)
                    && cutRows 4 1 seg.own
                    && cutRows 6 1 seg.own
                    && cutRows 8 1 seg.own
            then
                Just seg

            else
                Nothing


{-| The numbers of 32 bits of item `i` of a section that the column of ends before it cuts.
-}
between : Seg -> Int -> Int -> List Int
between seg section i =
    let
        endsAt : Int
        endsAt =
            gAt seg section

        from : Int
        from =
            if i == 0 then
                0

            else
                P.wordAt seg.bytes (endsAt + 4 * i - 4)
    in
    P.words seg.bytes (gAt seg (section + 1) + 4 * from) (P.wordAt seg.bytes (endsAt + 4 * i) - from)


{-| Where item `i` starts and ends, of the bytes that a column of ends at `endsAt` cuts and that start at `dataAt`.
-}
span : Bytes -> Int -> Int -> Int -> ( Int, Int )
span bytes endsAt dataAt i =
    ( dataAt
        + (if i == 0 then
            0

           else
            P.wordAt bytes (endsAt + 4 * i - 4)
          )
    , dataAt + P.wordAt bytes (endsAt + 4 * i)
    )


{-| The `count` texts that a column of ends cuts, or `Nothing` when one is not UTF-8.
-}
textsIn : Bytes -> Int -> Int -> Int -> Maybe (List String)
textsIn bytes endsAt dataAt count =
    textsGo bytes endsAt dataAt count []


textsGo : Bytes -> Int -> Int -> Int -> List String -> Maybe (List String)
textsGo bytes endsAt dataAt left acc =
    if left <= 0 then
        Just acc

    else
        let
            ( from, to ) =
                span bytes endsAt dataAt (left - 1)

            ( after, text ) =
                Fast.string (to - from) bytes from
        in
        if after >= Fast.bad then
            Nothing

        else
            textsGo bytes endsAt dataAt (left - 1) (text :: acc)


{-| The `count` type rows that a column of ends cuts, or `Nothing` when one does not end where the column says.
-}
typeRowsIn : Bytes -> Int -> Int -> Int -> Maybe (List Row)
typeRowsIn bytes endsAt dataAt count =
    typeRowsGo bytes endsAt dataAt count []


typeRowsGo : Bytes -> Int -> Int -> Int -> List Row -> Maybe (List Row)
typeRowsGo bytes endsAt dataAt left acc =
    if left <= 0 then
        Just acc

    else
        let
            ( from, to ) =
                span bytes endsAt dataAt (left - 1)

            ( after, row ) =
                P.typeRow bytes from
        in
        if after /= to then
            Nothing

        else
            typeRowsGo bytes endsAt dataAt (left - 1) (row :: acc)


{-| The row that item `i` of a column of ends cuts, where a function without the row has no bytes.
-}
rowIn : Bytes -> Int -> Int -> Int -> RowRead
rowIn bytes endsAt dataAt i =
    let
        ( from, to ) =
            span bytes endsAt dataAt i
    in
    if from == to then
        Absent

    else
        P.stored bytes from to


{-| Tells whether the `count` numbers of 32 bits from a position are all below a limit.
-}
allBelow : Bytes -> Int -> Int -> Int -> Bool
allBelow bytes at count limit =
    if count <= 0 then
        True

    else if P.wordAt bytes (at + 4 * (count - 1)) < limit then
        allBelow bytes at (count - 1) limit

    else
        False


{-| Tells whether the `count` names in two columns of lanes rise, each above the one before.
-}
namesRise : Bytes -> Int -> Int -> Int -> Bool
namesRise bytes a b count =
    count <= 0 || namesRiseFrom bytes a b (count - 1) (P.laneAt bytes a) (P.laneAt bytes b)


namesRiseFrom : Bytes -> Int -> Int -> Int -> Int -> Int -> Bool
namesRiseFrom bytes a b left lastA lastB =
    if left <= 0 then
        lastA >= 0 && lastB >= 0

    else
        let
            nextA : Int
            nextA =
                P.laneAt bytes (a + 8)

            nextB : Int
            nextB =
                P.laneAt bytes (b + 8)
        in
        if lastA >= 0 && lastB >= 0 && (nextA > lastA || (nextA == lastA && nextB > lastB)) then
            namesRiseFrom bytes (a + 8) (b + 8) (left - 1) nextA nextB

        else
            False


names2 : Bytes -> Int -> Int -> Int -> List Name
names2 bytes a b count =
    List.map2 Tuple.pair (P.lanes bytes a count) (P.lanes bytes b count)


whole : List Int -> Bool
whole =
    List.all (\x -> x >= 0)


wholeNames : List Name -> Bool
wholeNames =
    List.all (\( a, b ) -> a >= 0 && b >= 0)


{-| The label and the names of the sections of the state file, from the meta section, or `Nothing` when it does not end where the directory says.
-}
metaOf : Seg -> Maybe ( String, List String )
metaOf seg =
    let
        ( o1, label ) =
            P.text seg.bytes (gAt seg 1)

        ( o2, count ) =
            P.v seg.bytes o1
    in
    metaGo seg.bytes count o2 []
        |> Maybe.andThen
            (\( after, sections ) ->
                if after == gEnd seg 1 then
                    Just ( label, sections )

                else
                    Nothing
            )


metaGo : Bytes -> Int -> Int -> List String -> Maybe ( Int, List String )
metaGo bytes left at acc =
    if at >= Fast.bad then
        Nothing

    else if left <= 0 then
        Just ( at, List.reverse acc )

    else
        let
            ( after, section ) =
                P.text bytes at
        in
        metaGo bytes (left - 1) after (section :: acc)


{-| Reads a segment (`encodeUnit`), which is all of the bytes, or gives `Nothing` for bytes that `encodeUnit` did not write.
-}
decodeUnit : Bytes -> Maybe Unit
decodeUnit bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.andThen unitOf


{-| Reads the rows of the functions of a part with their tables out of its segment, which is all of the bytes (`decodeUnit`).
-}
decodeSegment : Bytes -> Maybe Segment
decodeSegment bytes =
    Maybe.map .segment (decodeUnit bytes)


unitOf : Seg -> Maybe Unit
unitOf seg =
    let
        bytes : Bytes
        bytes =
            seg.bytes

        own : Int
        own =
            seg.own

        all : Int
        all =
            own + seg.foreign

        names : List Name
        names =
            names2 bytes (gAt seg 4) (gAt seg 5) all

        reads : List Name
        reads =
            names2 bytes (gAt seg 2) (gAt seg 3) seg.reads

        asks : Asks
        asks =
            asksOf seg

        count4 : Int -> Int
        count4 section =
            gWidth seg section // 4

        -- Every number that names a name, a text or a function names one, the own names are found in the order of their names, and the other names
        -- are in order.
        sound : Bool
        sound =
            allBelow bytes (gAt seg 7) own own
                && allBelow bytes (gAt seg 12) own seg.texts
                && allBelow bytes (gAt seg 13) own seg.texts
                && allBelow bytes (gAt seg 17) (count4 17) all
                && allBelow bytes (gAt seg 19) (count4 19) all
                && allBelow bytes (gAt seg 21) (count4 21) all
                && allBelow bytes (gAt seg 25) (count4 25) all
                && allBelow bytes (gAt seg 27) (count4 27) all
                && wholeNames names
                && wholeNames reads
                && sortedRight seg
                && namesRise bytes (gAt seg 4 + 8 * own) (gAt seg 5 + 8 * own) seg.foreign
                && whole (P.lanes bytes (gAt seg 23) (gWidth seg 23 // 8))
                && whole (P.lanes bytes (gAt seg 28) seg.decided)
                && whole (P.lanes bytes (gAt seg 29) seg.decided)
                && List.all (\asked -> asked <= 3) (P.bytesFrom bytes (gAt seg 8) seg.foreign)
                && wholeNames asks.types
                && wholeNames asks.layouts
                && whole asks.members
                && List.all (\( member, key ) -> member >= 0 && wholeNames [ key ]) asks.fits
    in
    if not sound then
        Nothing

    else
        Maybe.map4
            (\( label, sections ) texts ( madeStrings, madeRows ) ( strings, typeRows ) ->
                specsBack seg (Array.fromList texts) (own - 1) seg.decided seg.made []
                    |> Maybe.map
                        (\specs ->
                            { label = label
                            , sections = sections
                            , reads = reads
                            , asks = asks
                            , segment =
                                { names = names
                                , strings = madeStrings ++ strings
                                , rows = madeRows ++ typeRows
                                , made = { strings = seg.madeStrings, rows = seg.madeRows }
                                , specs = specs
                                }
                            }
                        )
            )
            (metaOf seg)
            (textsIn bytes (gAt seg 14) (gAt seg 15) seg.texts)
            (Maybe.map2 Tuple.pair
                (textsIn bytes (gAt seg 40) (gAt seg 41) seg.madeStrings)
                (typeRowsIn bytes (gAt seg 42) (gAt seg 43) seg.madeRows)
            )
            (Maybe.map2 Tuple.pair
                (textsIn bytes (rAt seg 0) (rAt seg 1) (rWidth seg 0 // 4))
                (typeRowsIn bytes (rAt seg 2) (rAt seg 3) (rWidth seg 2 // 4))
            )
            |> Maybe.andThen identity


{-| Tells whether the column of the own names in order is right: each is lane A of the own name that it names, and these names rise.
-}
sortedRight : Seg -> Bool
sortedRight seg =
    sortedGo seg 0 -1 -1


sortedGo : Seg -> Int -> Int -> Int -> Bool
sortedGo seg i lastA lastB =
    if i >= seg.own then
        True

    else
        let
            local : Int
            local =
                P.wordAt seg.bytes (gAt seg 7 + 4 * i)

            a : Int
            a =
                P.laneAt seg.bytes (gAt seg 6 + 8 * i)

            b : Int
            b =
                P.laneAt seg.bytes (gAt seg 5 + 8 * local)
        in
        if local < seg.own && a == P.laneAt seg.bytes (gAt seg 4 + 8 * local) && (a > lastA || (a == lastA && b > lastB)) then
            sortedGo seg (i + 1) a b

        else
            False


{-| The functions from number `i` down to the first, put before `acc`. `decided` and `made` count the functions up to `i` that have a decided hash
and a madeAs row, so they are the places after those of function `i`.
-}
specsBack : Seg -> Array String -> Int -> Int -> Int -> List SpecRow -> Maybe (List SpecRow)
specsBack seg texts i decided made acc =
    if i < 0 then
        if decided == 0 && made == 0 then
            Just acc

        else
            Nothing

    else
        let
            bytes : Bytes
            bytes =
                seg.bytes

            flags : Int
            flags =
                P.shortAt bytes (gAt seg 9 + 2 * i)

            has : Int -> Bool
            has bit =
                Bitwise.and bit flags /= 0

            decidedHere : Int
            decidedHere =
                if has 32 then
                    decided - 1

                else
                    decided

            madeAt : Int
            madeAt =
                if has 512 then
                    made - 1

                else
                    made

            madeAs : RowRead
            madeAs =
                if has 512 && madeAt >= 0 then
                    rowIn bytes (gAt seg 38) (gAt seg 39) madeAt

                else
                    Absent

            adds : RowRead
            adds =
                rowIn bytes (rAt seg 4) (rAt seg 5) i

            graph : RowRead
            graph =
                rowIn bytes (rAt seg 6) (rAt seg 7) i

            chain : RowRead
            chain =
                rowIn bytes (rAt seg 8) (rAt seg 9) i

            refs : List Int
            refs =
                between seg 16 i

            needs : List Int
            needs =
                between seg 18 i

            limit : Int
            limit =
                seg.own + seg.foreign

            -- A row is there when its flag says so, and names what the columns say that it names.
            fits : Int -> RowRead -> List Int -> Bool
            fits bit row named =
                case row of
                    Present stored ->
                        has bit && stored.specs == named && List.all (\n -> n < limit) stored.specs

                    Absent ->
                        not (has bit) && List.isEmpty named

                    Unreadable ->
                        False
        in
        if flags >= 1024 || decidedHere < 0 || madeAt < 0 || not (fits 64 adds (namesOf adds)) || not (fits 128 graph (between seg 24 i)) || not (fits 256 chain (between seg 26 i)) || not (fits 512 madeAs (namesOf madeAs)) then
            Nothing

        else
            specsBack seg
                texts
                (i - 1)
                decidedHere
                madeAt
                ({ home = Maybe.withDefault "" (Array.get (P.wordAt bytes (gAt seg 12 + 4 * i)) texts)
                 , name = Maybe.withDefault "" (Array.get (P.wordAt bytes (gAt seg 13 + 4 * i)) texts)
                 , live = has 1
                 , made = has 2
                 , loops = has 4
                 , counts = has 8
                 , arity = P.wordAt bytes (gAt seg 10 + 4 * i)
                 , shows = P.wordAt bytes (gAt seg 11 + 4 * i)
                 , decided =
                    if has 32 then
                        Just ( P.laneAt bytes (gAt seg 28 + 8 * decidedHere), P.laneAt bytes (gAt seg 29 + 8 * decidedHere) )

                    else
                        Nothing
                 , adds = rowOf adds
                 , graph = rowOf graph
                 , chain = rowOf chain
                 , madeAs = rowOf madeAs
                 , refs = refs
                 , needs = needs
                 , edges =
                    if has 16 then
                        between seg 20 i

                    else
                        Set.toList (Set.fromList (refs ++ needs))
                 , holds = holdsOf seg i
                 }
                    :: acc
                )


rowOf : RowRead -> Maybe Stored
rowOf row =
    case row of
        Present stored ->
            Just stored

        _ ->
            Nothing


namesOf : RowRead -> List Int
namesOf row =
    case row of
        Present stored ->
            stored.specs

        _ ->
            []


holdsOf : Seg -> Int -> List Int
holdsOf seg i =
    let
        endsAt : Int
        endsAt =
            gAt seg 22

        from : Int
        from =
            if i == 0 then
                0

            else
                P.wordAt seg.bytes (endsAt + 4 * i - 4)
    in
    P.lanes seg.bytes (gAt seg 23 + 8 * from) (P.wordAt seg.bytes (endsAt + 4 * i) - from)


asksOf : Seg -> Asks
asksOf seg =
    let
        bytes : Bytes
        bytes =
            seg.bytes
    in
    { types = names2 bytes (gAt seg 30) (gAt seg 31) (gWidth seg 30 // 8)
    , layouts = names2 bytes (gAt seg 32) (gAt seg 33) (gWidth seg 32 // 8)
    , members = P.lanes bytes (gAt seg 34) (gWidth seg 34 // 8)
    , fits = List.map2 Tuple.pair (P.lanes bytes (gAt seg 35) seg.fits) (names2 bytes (gAt seg 36) (gAt seg 37) seg.fits)
    , early = askedOf 1 seg
    , late = askedOf 2 seg
    , lost = seg.lost
    }


{-| The other names that have this bit in what is asked of them: 1 by a step before the end of inlining, 2 by a later one.
-}
askedOf : Int -> Seg -> List Name
askedOf bit seg =
    askedBack bit seg.bytes (gAt seg 4 + 8 * seg.own) (gAt seg 5 + 8 * seg.own) (gAt seg 8) (seg.foreign - 1) []


askedBack : Int -> Bytes -> Int -> Int -> Int -> Int -> List Name -> List Name
askedBack bit bytes a b asked i acc =
    if i < 0 then
        acc

    else if Bitwise.and bit (P.byteAt bytes (asked + i)) /= 0 then
        askedBack bit bytes a b asked (i - 1) (( P.laneAt bytes (a + 8 * i), P.laneAt bytes (b + 8 * i) ) :: acc)

    else
        askedBack bit bytes a b asked (i - 1) acc



-- ====== ONE THING OF A SEGMENT ======
--
-- Each of these reads what it names of a segment that is all of the bytes, and nothing else of it. They give `Nothing` for bytes whose directories
-- and counts do not fit.


{-| The label of the part.
-}
labelIn : Bytes -> Maybe String
labelIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.andThen metaOf |> Maybe.map Tuple.first


{-| The names of the part's sections of the state file.
-}
sectionsIn : Bytes -> Maybe (List String)
sectionsIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.andThen metaOf |> Maybe.map Tuple.second


{-| The names of the labels of the parts whose files the part read, in order.
-}
readsIn : Bytes -> Maybe (List Name)
readsIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.map readsOf


readsOf : Seg -> List Name
readsOf seg =
    names2 seg.bytes (gAt seg 2) (gAt seg 3) seg.reads


{-| The names of the part's own functions, in their order.
-}
ownNamesIn : Bytes -> Maybe (List Name)
ownNamesIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.map (\seg -> names2 bytes (gAt seg 4) (gAt seg 5) seg.own)


{-| The other names: every function of another part that the segment names or that the part asks for.
-}
otherNamesIn : Bytes -> Maybe (List Name)
otherNamesIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.map (\seg -> names2 bytes (gAt seg 4 + 8 * seg.own) (gAt seg 5 + 8 * seg.own) seg.foreign)


{-| The madeAs rows of the part, each with the position of its function, and the strings and type rows that they refer to. The names in the rows are
positions in the names of the segment.
-}
madeIn : Bytes -> Maybe { strings : List String, rows : List Row, items : List ( Int, Stored ) }
madeIn bytes =
    segAt bytes 0 (Bytes.width bytes)
        |> Maybe.andThen
            (\seg ->
                Maybe.map3 (\strings rows items -> { strings = strings, rows = rows, items = items })
                    (textsIn bytes (gAt seg 40) (gAt seg 41) seg.madeStrings)
                    (typeRowsIn bytes (gAt seg 42) (gAt seg 43) seg.madeRows)
                    (madeBack seg (seg.own - 1) seg.made [])
            )


madeBack : Seg -> Int -> Int -> List ( Int, Stored ) -> Maybe (List ( Int, Stored ))
madeBack seg i made acc =
    if i < 0 then
        if made == 0 then
            Just acc

        else
            Nothing

    else if Bitwise.and 512 (P.shortAt seg.bytes (gAt seg 9 + 2 * i)) == 0 then
        madeBack seg (i - 1) made acc

    else if made <= 0 then
        Nothing

    else
        case rowIn seg.bytes (gAt seg 38) (gAt seg 39) (made - 1) of
            Present stored ->
                if List.all (\n -> n < seg.own + seg.foreign) stored.specs then
                    madeBack seg (i - 1) (made - 1) (( i, stored ) :: acc)

                else
                    Nothing

            _ ->
                Nothing


{-| Everything that the part asks of the rest of the program.
-}
asksIn : Bytes -> Maybe Asks
asksIn bytes =
    segAt bytes 0 (Bytes.width bytes) |> Maybe.map asksOf


{-| The members of lambda sets that the part asks for, alone or with a fit: those that the table of the members of an index has (`Parts.Index`).
-}
askedMembersIn : Bytes -> Maybe (List Int)
askedMembersIn bytes =
    segAt bytes 0 (Bytes.width bytes)
        |> Maybe.map (\seg -> P.lanes bytes (gAt seg 34) (gWidth seg 34 // 8) ++ P.lanes bytes (gAt seg 35) seg.fits)



-- ====== A SEGMENT THAT IS ASKED MORE THAN ONCE ======


{-| A segment whose directories, counts and columns were checked (`open`). Whoever asks a part many questions opens its segment once.
-}
type Opened
    = Opened Seg


{-| Checks a segment that is all of the bytes, or gives `Nothing` when it does not fit: its directories and counts, and that every number in its columns
names what it should (`columnsFit`). The rows are not read. One that cannot be read is found when it is asked for (`rowAt`).
-}
open : Bytes -> Maybe Opened
open bytes =
    segAt bytes 0 (Bytes.width bytes)
        |> Maybe.andThen
            (\seg ->
                if columnsFit seg then
                    Just (Opened seg)

                else
                    Nothing
            )


{-| Tells whether every number of the columns that names a function, a name or a text names one, the names are names and in their order, the flags of
each function say which of its rows are there, and the label, the sections and the texts can be read.
-}
columnsFit : Seg -> Bool
columnsFit seg =
    let
        bytes : Bytes
        bytes =
            seg.bytes

        all : Int
        all =
            seg.own + seg.foreign

        below : Int -> Int -> Bool
        below section limit =
            allBelow bytes (gAt seg section) (gWidth seg section // 4) limit

        lanesFit : Int -> Bool
        lanesFit section =
            lanesWhole bytes (gAt seg section) (gWidth seg section // 8)
    in
    below 7 seg.own
        && below 12 seg.texts
        && below 13 seg.texts
        && below 17 all
        && below 19 all
        && below 21 all
        && below 25 all
        && below 27 all
        && lanesFit 2
        && lanesFit 3
        && lanesFit 4
        && lanesFit 5
        && lanesFit 23
        && lanesFit 28
        && lanesFit 29
        && lanesFit 30
        && lanesFit 31
        && lanesFit 32
        && lanesFit 33
        && lanesFit 34
        && lanesFit 35
        && lanesFit 36
        && lanesFit 37
        && sortedRight seg
        && namesRise bytes (gAt seg 4 + 8 * seg.own) (gAt seg 5 + 8 * seg.own) seg.foreign
        && asksBelow bytes (gAt seg 8) seg.foreign
        && flagsFit seg (seg.own - 1) seg.decided seg.made
        && textsFit seg (seg.texts - 1)
        && (metaOf seg /= Nothing)


{-| Tells whether the homes and names of globals up to number `i` can be read.
-}
textsFit : Seg -> Int -> Bool
textsFit seg i =
    if i < 0 then
        True

    else if textIn seg.bytes (gAt seg 14) (gAt seg 15) i == Nothing then
        False

    else
        textsFit seg (i - 1)


{-| Tells whether the `count` lanes from a position are halves of names: whole numbers that are not negative.
-}
lanesWhole : Bytes -> Int -> Int -> Bool
lanesWhole bytes at count =
    if count <= 0 then
        True

    else if P.laneAt bytes (at + 8 * (count - 1)) >= 0 then
        lanesWhole bytes at (count - 1)

    else
        False


{-| Tells whether the `count` bytes from a position say who asks for a name: 1, 2 or both.
-}
asksBelow : Bytes -> Int -> Int -> Bool
asksBelow bytes at count =
    if count <= 0 then
        True

    else if P.byteAt bytes (at + count - 1) <= 3 then
        asksBelow bytes at (count - 1)

    else
        False


{-| Tells whether the flags of the functions up to number `i` say which rows they have. `decided` and `made` are how many of these have a hash of what was
decided and a madeAs row.
-}
flagsFit : Seg -> Int -> Int -> Int -> Bool
flagsFit seg i decided made =
    if i < 0 then
        decided == 0 && made == 0

    else
        let
            flags : Int
            flags =
                P.shortAt seg.bytes (gAt seg 9 + 2 * i)

            agrees : Int -> Int -> Bool
            agrees bit section =
                let
                    ( from, to ) =
                        span seg.bytes (rAt seg section) 0 i
                in
                (Bitwise.and bit flags /= 0) == (from /= to)

            -- What names a row has, if the column has any, only a function with the row can have.
            namesFit : Int -> Int -> Bool
            namesFit bit section =
                Bitwise.and bit flags /= 0
                    || (let
                            ( from, to ) =
                                span seg.bytes (gAt seg section) 0 i
                        in
                        from == to
                       )
        in
        if flags < 1024 && agrees 64 4 && agrees 128 6 && agrees 256 8 && namesFit 128 24 && namesFit 256 26 && namesFit 16 20 then
            flagsFit seg
                (i - 1)
                (if Bitwise.and 32 flags /= 0 then
                    decided - 1

                 else
                    decided
                )
                (if Bitwise.and 512 flags /= 0 then
                    made - 1

                 else
                    made
                )

        else
            False


{-| How much of what the part asks for has no form that a later build can compare.
-}
lostOf : Opened -> Int
lostOf (Opened seg) =
    seg.lost


{-| The custom types that the part asks for before the representations were chosen.
-}
typesOf : Opened -> List Name
typesOf (Opened seg) =
    names2 seg.bytes (gAt seg 30) (gAt seg 31) (gWidth seg 30 // 8)


{-| The custom types whose layout the part asks for.
-}
layoutsOf : Opened -> List Name
layoutsOf (Opened seg) =
    names2 seg.bytes (gAt seg 32) (gAt seg 33) (gWidth seg 32 // 8)


{-| The members of lambda sets that the part asks for.
-}
membersOf : Opened -> List Int
membersOf (Opened seg) =
    P.lanes seg.bytes (gAt seg 34) (gWidth seg 34 // 8)


{-| The fits that the part asks for.
-}
fitsOf : Opened -> List ( Int, Name )
fitsOf (Opened seg) =
    List.map2 Tuple.pair (P.lanes seg.bytes (gAt seg 35) seg.fits) (names2 seg.bytes (gAt seg 36) (gAt seg 37) seg.fits)


{-| The functions of other parts that a step before the end of inlining asks for.
-}
earlyOf : Opened -> List Name
earlyOf (Opened seg) =
    askedOf 1 seg


{-| The functions of other parts that a step after inlining asks for.
-}
lateOf : Opened -> List Name
lateOf (Opened seg) =
    askedOf 2 seg


{-| Tells whether the part asks for one of these functions: with `kind` 1 a step before the end of inlining, with 2 a later one.

The other names of a segment are in order, so each of a few names is looked up among them. When they are many, every name that the part asks for is
looked up among them instead.

-}
asksFor : Int -> Set Name -> Opened -> Bool
asksFor kind names (Opened seg) =
    let
        a : Int
        a =
            gAt seg 4 + 8 * seg.own

        b : Int
        b =
            gAt seg 5 + 8 * seg.own

        asked : Int
        asked =
            gAt seg 8
    in
    if seg.foreign == 0 || Set.isEmpty names then
        False

    else if 16 * Set.size names < seg.foreign then
        asksOneOf kind seg.bytes a b asked seg.foreign (Set.toList names)

    else
        asksAny kind names seg.bytes a b asked 0 seg.foreign


asksOneOf : Int -> Bytes -> Int -> Int -> Int -> Int -> List Name -> Bool
asksOneOf kind bytes a b asked count names =
    case names of
        [] ->
            False

        ( x, y ) :: rest ->
            let
                at : Int
                at =
                    firstNotBelow bytes a b x y 0 count
            in
            if at < count && P.laneAt bytes (a + 8 * at) == x && P.laneAt bytes (b + 8 * at) == y && Bitwise.and kind (P.byteAt bytes (asked + at)) /= 0 then
                True

            else
                asksOneOf kind bytes a b asked count rest


{-| The first position from `low` and below `high` whose name is not below the name `( x, y )`, or `high`.
-}
firstNotBelow : Bytes -> Int -> Int -> Int -> Int -> Int -> Int -> Int
firstNotBelow bytes a b x y low high =
    if low >= high then
        low

    else
        let
            mid : Int
            mid =
                low + (high - low) // 2

            there : Int
            there =
                P.laneAt bytes (a + 8 * mid)
        in
        if there < x || (there == x && P.laneAt bytes (b + 8 * mid) < y) then
            firstNotBelow bytes a b x y (mid + 1) high

        else
            firstNotBelow bytes a b x y low mid


asksAny : Int -> Set Name -> Bytes -> Int -> Int -> Int -> Int -> Int -> Bool
asksAny kind names bytes a b asked i count =
    if i >= count then
        False

    else if Bitwise.and kind (P.byteAt bytes (asked + i)) /= 0 && Set.member ( P.laneAt bytes (a + 8 * i), P.laneAt bytes (b + 8 * i) ) names then
        True

    else
        asksAny kind names bytes a b asked (i + 1) count



-- ====== ONE FUNCTION OF A SEGMENT ======


{-| How many functions the part has.
-}
countOf : Opened -> Int
countOf (Opened seg) =
    seg.own


{-| How many local numbers the segment has: a name for each of its own functions, and then one for each other function that it names.
-}
localsOf : Opened -> Int
localsOf (Opened seg) =
    seg.own + seg.foreign


{-| The names of the part's own functions, in their order.
-}
ownNamesOf : Opened -> List Name
ownNamesOf (Opened seg) =
    names2 seg.bytes (gAt seg 4) (gAt seg 5) seg.own


{-| The other names, whose local numbers begin with `countOf`.
-}
otherNamesOf : Opened -> List Name
otherNamesOf (Opened seg) =
    names2 seg.bytes (gAt seg 4 + 8 * seg.own) (gAt seg 5 + 8 * seg.own) seg.foreign


{-| The name with a local number.
-}
nameAt : Opened -> Int -> Maybe Name
nameAt (Opened seg) local =
    if local < 0 || local >= seg.own + seg.foreign then
        Nothing

    else
        Just ( P.laneAt seg.bytes (gAt seg 4 + 8 * local), P.laneAt seg.bytes (gAt seg 5 + 8 * local) )


{-| What is said of a function in one bit (`Parts.SpecRow`).
-}
type Flag
    = Live
    | Made
    | Loops
    | Counts


{-| Tells whether this is said of a function.
-}
isFlagged : Flag -> Opened -> Int -> Bool
isFlagged flagged (Opened seg) i =
    hasBit seg
        i
        (case flagged of
            Live ->
                1

            Made ->
                2

            Loops ->
                4

            Counts ->
                8
        )


hasBit : Seg -> Int -> Int -> Bool
hasBit seg i bit =
    i >= 0 && i < seg.own && Bitwise.and bit (P.shortAt seg.bytes (gAt seg 9 + 2 * i)) /= 0


{-| The number of 32 bits that a column has for a function.
-}
columnAt : Int -> Seg -> Int -> Int
columnAt section seg i =
    if i < 0 || i >= seg.own then
        0

    else
        P.wordAt seg.bytes (gAt seg section + 4 * i)


{-| The home of the global of a function.
-}
homeAt : Opened -> Int -> String
homeAt (Opened seg) i =
    textAt seg (columnAt 12 seg i)


{-| The name of the global of a function.
-}
globalNameAt : Opened -> Int -> String
globalNameAt (Opened seg) i =
    textAt seg (columnAt 13 seg i)


textAt : Seg -> Int -> String
textAt seg i =
    if i >= seg.texts then
        ""

    else
        Maybe.withDefault "" (textIn seg.bytes (gAt seg 14) (gAt seg 15) i)


{-| The text that item `i` of a column of ends cuts, or `Nothing` when it is not UTF-8.
-}
textIn : Bytes -> Int -> Int -> Int -> Maybe String
textIn bytes endsAt dataAt i =
    let
        ( from, to ) =
            span bytes endsAt dataAt i

        ( after, text ) =
            Fast.string (to - from) bytes from
    in
    if after >= Fast.bad then
        Nothing

    else
        Just text


{-| One more than the number of the parameters of a function in the final program, or 0.
-}
arityAt : Opened -> Int -> Int
arityAt (Opened seg) i =
    columnAt 10 seg i


{-| What global optimization sees of the arity of a function (`Parts.SpecRow.shows`).
-}
showsAt : Opened -> Int -> Int
showsAt (Opened seg) i =
    columnAt 11 seg i


localsAt : Int -> Seg -> Int -> List Int
localsAt section seg i =
    if i < 0 || i >= seg.own then
        []

    else
        between seg section i


{-| What the final code of a function refers to, as local numbers.
-}
refsAt : Opened -> Int -> List Int
refsAt (Opened seg) i =
    localsAt 16 seg i


{-| What a function keeps in the program beside these.
-}
needsAt : Opened -> Int -> List Int
needsAt (Opened seg) i =
    localsAt 18 seg i


{-| What a function refers to once inlining is done, each once.
-}
edgesAt : Opened -> Int -> List Int
edgesAt (Opened seg) i =
    if hasBit seg i 16 then
        between seg 20 i

    else
        Set.toList (Set.fromList (localsAt 16 seg i ++ localsAt 18 seg i))


{-| The same, but in no order, and one can be there more than once.
-}
linksAt : Opened -> Int -> List Int
linksAt (Opened seg) i =
    if hasBit seg i 16 then
        between seg 20 i

    else
        case localsAt 18 seg i of
            [] ->
                localsAt 16 seg i

            needs ->
                needs ++ localsAt 16 seg i


{-| The members of lambda sets that the row of closures of a function says something of, by their hashes.
-}
holdsAt : Opened -> Int -> List Int
holdsAt (Opened seg) i =
    if i < 0 || i >= seg.own then
        []

    else
        holdsOf seg i


{-| The names in the `graph` row of a function: what it calls when the inliner runs. `Nothing` for a function without the row.
-}
callsAt : Opened -> Int -> Maybe (List Int)
callsAt (Opened seg) i =
    if hasBit seg i 128 then
        Just (between seg 24 i)

    else
        Nothing


{-| The names in the `chain` row of a function: what code generation asks for when it decides for it. `Nothing` for a function without the row.
-}
asksAt : Opened -> Int -> Maybe (List Int)
asksAt (Opened seg) i =
    if hasBit seg i 256 then
        Just (between seg 26 i)

    else
        Nothing


{-| The rows that the segment has of a function (`Parts.SpecRow`).
-}
type Kind
    = Adds
    | Graph
    | Chain


{-| A row of a function. Its names are local numbers, and its strings and type rows are read with `stringAt` and `typeRowAt`. A row that names a function
that the segment does not name, or other functions than its column says, cannot be read.
-}
rowAt : Kind -> Opened -> Int -> RowRead
rowAt kind (Opened seg) i =
    let
        read : Int -> RowRead
        read section =
            if i < 0 || i >= seg.own then
                Absent

            else
                rowIn seg.bytes (rAt seg section) (rAt seg (section + 1)) i

        named : List Int -> RowRead -> RowRead
        named column row =
            case row of
                Present stored ->
                    if stored.specs == column then
                        row

                    else
                        Unreadable

                _ ->
                    row
    in
    case kind of
        Adds ->
            case read 4 of
                Present stored ->
                    if List.all (\n -> n < seg.own + seg.foreign) stored.specs then
                        Present stored

                    else
                        Unreadable

                other ->
                    other

        Graph ->
            named (localsAt 24 seg i) (read 6)

        Chain ->
            named (localsAt 26 seg i) (read 8)


{-| The madeAs rows of the part, each with the position of its function, or `Nothing` when one cannot be read.
-}
madeOf : Opened -> Maybe (List ( Int, Stored ))
madeOf (Opened seg) =
    if seg.made == 0 then
        Just []

    else
        madeBack seg (seg.own - 1) seg.made []


{-| All strings and type rows of the segment by their positions, or `Nothing` when one of them cannot be read. For whoever reads most of the rows; one
alone is read with `stringAt` and `typeRowAt`.
-}
tablesOf : Opened -> Maybe { strings : Array String, rows : Array Row }
tablesOf (Opened seg) =
    Maybe.map4 (\madeStrings strings madeRows rows -> { strings = Array.fromList (madeStrings ++ strings), rows = Array.fromList (madeRows ++ rows) })
        (textsIn seg.bytes (gAt seg 40) (gAt seg 41) seg.madeStrings)
        (textsIn seg.bytes (rAt seg 0) (rAt seg 1) (rWidth seg 0 // 4))
        (typeRowsIn seg.bytes (gAt seg 42) (gAt seg 43) seg.madeRows)
        (typeRowsIn seg.bytes (rAt seg 2) (rAt seg 3) (rWidth seg 2 // 4))


{-| A type row of the segment. Those of the madeAs rows come first.
-}
typeRowAt : Opened -> Int -> Maybe Row
typeRowAt (Opened seg) i =
    let
        read : Int -> Int -> Int -> Maybe Row
        read endsAt dataAt k =
            let
                ( from, to ) =
                    span seg.bytes endsAt dataAt k

                ( after, (Codec.Row _ _ _ kids) as row ) =
                    P.typeRow seg.bytes from
            in
            -- A row is made of rows before it.
            if after == to && List.all (\kid -> kid < i) kids then
                Just row

            else
                Nothing
    in
    if i < 0 then
        Nothing

    else if i < seg.madeRows then
        read (gAt seg 42) (gAt seg 43) i

    else if i - seg.madeRows < rWidth seg 2 // 4 then
        read (rAt seg 2) (rAt seg 3) (i - seg.madeRows)

    else
        Nothing


{-| A string of the segment. Those of the madeAs rows come first.
-}
stringAt : Opened -> Int -> Maybe String
stringAt (Opened seg) i =
    if i < 0 then
        Nothing

    else if i < seg.madeStrings then
        textIn seg.bytes (gAt seg 40) (gAt seg 41) i

    else if i - seg.madeStrings < rWidth seg 0 // 4 then
        textIn seg.bytes (rAt seg 0) (rAt seg 1) (i - seg.madeStrings)

    else
        Nothing


{-| All that the segment says of a function, as `decodeSegment` has it, or `Nothing` when there is no such function. A row that cannot be read is there as
one that no decoder reads (`noRow`): whoever asks for it finds that out, and it is not taken for a row that the function has not.
-}
specAt : Opened -> Int -> Maybe SpecRow
specAt ((Opened seg) as opened) i =
    if i < 0 || i >= seg.own then
        Nothing

    else
        let
            row : RowRead -> Maybe Stored
            row read =
                case read of
                    Unreadable ->
                        Just noRow

                    _ ->
                        rowOf read

            madeAs : RowRead
            madeAs =
                if hasBit seg i 512 then
                    case rowIn seg.bytes (gAt seg 38) (gAt seg 39) (rankGo seg 512 (i - 1) 0) of
                        Absent ->
                            Unreadable

                        read ->
                            read

                else
                    Absent
        in
        Just
            { home = homeAt opened i
            , name = globalNameAt opened i
            , live = hasBit seg i 1
            , made = hasBit seg i 2
            , loops = hasBit seg i 4
            , counts = hasBit seg i 8
            , arity = arityAt opened i
            , shows = showsAt opened i
            , decided = decidedAt opened i
            , adds = row (rowAt Adds opened i)
            , graph = row (rowAt Graph opened i)
            , chain = row (rowAt Chain opened i)
            , madeAs = row madeAs
            , refs = refsAt opened i
            , needs = needsAt opened i
            , edges = edgesAt opened i
            , holds = holdsAt opened i
            }


{-| An item that no decoder reads: it has no bytes, and names a type row that no table has.
-}
noRow : Stored
noRow =
    { rows = [ -1 ], strings = [], specs = [], lambdas = [], vars = 0, blob = noBytes }


{-| The hash of what code generation decided for a function with the help of others, if that is anything.
-}
decidedAt : Opened -> Int -> Maybe Name
decidedAt (Opened seg) i =
    if hasBit seg i 32 then
        let
            at : Int
            at =
                rankGo seg 32 (i - 1) 0
        in
        Just ( P.laneAt seg.bytes (gAt seg 28 + 8 * at), P.laneAt seg.bytes (gAt seg 29 + 8 * at) )

    else
        Nothing


{-| How many of the functions up to number `i` have a flag, with `n` counted before.
-}
rankGo : Seg -> Int -> Int -> Int -> Int
rankGo seg bit i n =
    if i < 0 then
        n

    else if hasBit seg i bit then
        rankGo seg bit (i - 1) (n + 1)

    else
        rankGo seg bit (i - 1) n



-- ====== THE FILE ======


{-| What an index says of the whole program and not of one part.

  - `state` and `definitions` are the hashes of the state file and the definitions file of the build, or empty.
  - `sections` are the sections of the state file, each with a hash of its records.
  - `buckets` has the number of units of each module, `blocked` the hashes of the blocked members, `homeTypes` a hash of the open declared types of each
    part by its label, and `roots` the names of the functions that the program starts from.
  - `forms` are the types that did not get the ordinary representation, and what they got (`Parts.Forms`).
  - `types` are the custom types before the representations were chosen, each by the hash of its layout key (`Compiler.Facts.Types.keysOf`), with a hash
    of what was chosen for it, in the order of the keys. `layouts` are the custom types after that, with a hash of what decides their layout.
  - `members` are the members of lambda sets that a part asks for, alone or with a fit, by hash and in order, each with what it stands for as a
    position in `origins`. A lambda has the empty text there.
  - `erased` are the types that are another one once wrappers are erased (`Compiler.Facts.Shapes.Erased`).

The tables of the types say what the build knew of the whole program, and do not depend on what the parts ask for. That of the members has what the
parts ask for: the monomorphizer of a build that reuses its state does not know the same members as that of a clean build.

-}
type alias Whole =
    { state : String
    , definitions : String
    , sections : List ( String, String )
    , buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    , forms : Forms
    , types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , origins : List String
    , members : List ( Int, Int )
    , erased : List ( Name, Maybe Name )
    }


{-| A part in the index: its label, how many functions it has, the hash that names its file, the key of its unit (or an empty text for a part without
one), the hash of the graph part of its segment, and its segment (`encodeUnit`).
-}
type alias Placed =
    { label : String
    , specs : Int
    , file : String
    , unit : String
    , hash : String
    , segment : Bytes
    }


{-| The hashes of the state file and of the definitions file.
-}
type alias FileHashes =
    { state : String
    , definitions : String
    }


filesE : FileHashes -> BE.Encoder
filesE files =
    let
        one : String -> BE.Encoder
        one hash =
            BE.sequence [ BE.unsignedInt8 (flag 1 (hash /= "")), P.hashE hash ]
    in
    BE.sequence [ one files.state, one files.definitions ]


optionalE : String -> BE.Encoder
optionalE hash =
    if hash == "" then
        BE.unsignedInt8 0

    else
        BE.sequence [ BE.unsignedInt8 1, P.hashE hash ]


{-| Writes the index: the head, and then the segments of the parts one after the other.
-}
encode : Whole -> List Placed -> Bytes
encode said parts =
    let
        labels : List Name
        labels =
            List.map (.label >> Parts.nameOf) parts

        pair : (a -> Name) -> List a -> List Bytes
        pair field items =
            [ lanes (List.map (field >> Tuple.first) items), lanes (List.map (field >> Tuple.second) items) ]

        head : List Bytes
        head =
            [ u32s
                [ List.length parts
                , List.sum (List.map .specs parts)
                , List.length said.types
                , List.length said.layouts
                , List.length said.members
                , List.length said.origins
                , List.length said.erased
                ]
            , BE.encode (filesE { state = said.state, definitions = said.definitions })
            , lanes (List.map Tuple.first labels)
            , lanes (List.map Tuple.second labels)
            , u32s (widthEnds (List.map .segment parts))
            , u32s (List.map .specs parts)
            , u8s (List.map (\part -> flag 1 (part.unit /= "")) parts)
            , BE.encode (BE.sequence (List.map (.file >> P.hashE) parts))
            , BE.encode (BE.sequence (List.map (.unit >> P.hashE) parts))
            , BE.encode (BE.sequence (List.map (.hash >> P.hashE) parts))
            , BE.encode
                (BE.sequence
                    [ Codec.listE (\( section, hash ) -> BE.sequence [ Codec.stringE section, optionalE hash ]) said.sections
                    , Codec.listE (\( home, n ) -> BE.sequence [ Codec.stringE home, UE.uintV n ]) said.buckets
                    , Codec.listE Parts.memberHashE said.blocked
                    , Codec.listE (\( label, hash ) -> BE.sequence [ Codec.stringE label, Parts.nameE hash ]) said.homeTypes
                    , Codec.listE Parts.nameE said.roots
                    ]
                )
            ]
                ++ pair Tuple.first said.types
                ++ pair Tuple.second said.types
                ++ pair Tuple.first said.layouts
                ++ pair Tuple.second said.layouts
                ++ [ lanes (List.map Tuple.first said.members)
                   , u32s (List.map Tuple.second said.members)
                   , u32s (textEnds said.origins)
                   , BE.encode (BE.sequence (List.map BE.string said.origins))
                   ]
                ++ pair Tuple.first said.erased
                ++ pair (Tuple.second >> Maybe.withDefault ( 0, 0 )) said.erased
                ++ [ u8s (List.map (\( _, other ) -> flag 1 (other /= Nothing)) said.erased)
                   , BE.encode
                        (BE.sequence
                            [ Codec.listE Codec.stringE said.forms.strings
                            , Codec.listE Codec.rowEncoder said.forms.rows
                            , P.numbersE said.forms.erased
                            , Codec.listE (\( row, form ) -> BE.sequence [ UE.uintV row, Codec.stringE form ]) said.forms.nullable
                            , Codec.listE (\( row, form ) -> BE.sequence [ UE.uintV row, Codec.stringE form ]) said.forms.tagged
                            ]
                        )
                   ]
    in
    BE.encode
        (BE.sequence
            (BE.unsignedInt32 LE magic
                :: BE.unsignedInt32 LE format
                :: BE.sequence
                    (List.foldl (\section ( at, acc ) -> ( at + Bytes.width section, BE.unsignedInt32 LE (at + Bytes.width section) :: acc )) ( headAt, [] ) head
                        |> Tuple.second
                        |> List.reverse
                    )
                :: List.map BE.bytes head
                ++ List.map (.segment >> BE.bytes) parts
            )
        )


{-| Writes an index. The sections of the state file with their hashes are those that the rows of the parts name; the parts that a part read are in its
segment by the names of their labels, and are not taken from its row.
-}
encodeIndex : Index -> Bytes
encodeIndex index =
    encode
        { state = index.state
        , definitions = index.definitions
        , sections = Dict.toList (List.foldl (\part acc -> List.foldl (\( section, hash ) -> Dict.insert section hash) acc part.sections) Dict.empty index.parts)
        , buckets = index.buckets
        , blocked = index.blocked
        , homeTypes = index.homeTypes
        , roots = index.roots
        , forms = index.forms
        , types = index.types
        , layouts = index.layouts
        , origins = index.origins
        , members = index.members
        , erased = index.erased
        }
        (List.map2 (\part segment -> { label = part.label, specs = part.specs, file = part.file, unit = part.unit, hash = part.graph, segment = segment }) index.parts index.rows)


{-| Reads an index (`encodeIndex`). The row of each part is made from the head and from the start of its segment: its sections of the state file with the
hashes that the head has of them, and the parts that it read as positions in the parts of the index. It is `Nothing` for bytes that `encodeIndex` did not
write: also when a segment names a section that the head does not have or a part that the index does not have, or has another number of functions than
the head says.
-}
decodeIndex : Bytes -> Maybe Index
decodeIndex bytes =
    decode bytes
        |> Maybe.andThen
            (\( said, parts ) ->
                let
                    hashes : Dict String String
                    hashes =
                        Dict.fromList said.sections

                    places : Dict Name Int
                    places =
                        Dict.fromList (List.indexedMap (\i part -> ( Parts.nameOf part.label, i )) parts)

                    all : (a -> Maybe b) -> List a -> Maybe (List b)
                    all found =
                        List.foldr (\item acc -> Maybe.map2 (::) (found item) acc) (Just [])

                    row : Placed -> Maybe PartRow
                    row part =
                        segAt part.segment 0 (Bytes.width part.segment)
                            |> Maybe.andThen
                                (\seg ->
                                    if seg.own /= part.specs then
                                        Nothing

                                    else
                                        Maybe.map2
                                            (\sections asks ->
                                                { label = part.label
                                                , file = part.file
                                                , unit = part.unit
                                                , sections = sections
                                                , specs = part.specs
                                                , asks = asks
                                                , graph = part.hash
                                                }
                                            )
                                            (metaOf seg |> Maybe.andThen (\( _, sections ) -> all (\section -> Maybe.map (Tuple.pair section) (Dict.get section hashes)) sections))
                                            (all (\name -> Dict.get name places) (readsOf seg))
                                )
                in
                all row parts
                    |> Maybe.map
                        (\rows ->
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
                            , parts = rows
                            , rows = List.map .segment parts
                            }
                        )
            )


{-| Returns the bytes of an index with the hashes `to` of the state file and the definitions file. It is `Nothing` for bytes that are no index of this
format, and for an index that has other hashes than `from`. The rest is copied without a look at it.
-}
withFiles : { from : FileHashes, to : FileHashes } -> Bytes -> Maybe Bytes
withFiles { from, to } bytes =
    let
        width : Int
        width =
            Bytes.width bytes
    in
    if width < filesAt + filesWidth || P.wordAt bytes 0 /= magic || P.wordAt bytes 4 /= format then
        Nothing

    else
        case filesOf bytes of
            Just files ->
                if files == from then
                    let
                        ( o1, before ) =
                            Fast.bytes filesAt bytes 0

                        ( o2, after ) =
                            Fast.bytes (width - filesAt - filesWidth) bytes (filesAt + filesWidth)
                    in
                    if o1 >= Fast.bad || o2 >= Fast.bad then
                        Nothing

                    else
                        Just (BE.encode (BE.sequence [ BE.bytes before, filesE to, BE.bytes after ]))

                else
                    Nothing

            Nothing ->
                Nothing


{-| The hashes of the two files, from their place in the head, or `Nothing` when a byte that says whether there is a hash is neither 0 nor 1, or says
0 before bytes that are not zeros.
-}
filesOf : Bytes -> Maybe FileHashes
filesOf bytes =
    let
        one : Int -> Maybe String
        one at =
            case P.byteAt bytes at of
                1 ->
                    Just (P.hashAt bytes (at + 1))

                0 ->
                    if P.noHashAt bytes (at + 1) then
                        Just ""

                    else
                        Nothing

                _ ->
                    Nothing
    in
    Maybe.map2 FileHashes (one filesAt) (one (filesAt + 17))


{-| Where a section of the head starts and ends.
-}
hAt : Bytes -> Int -> Int
hAt bytes section =
    if section == 0 then
        headAt

    else
        P.wordAt bytes (8 + 4 * (section - 1))


hEnd : Bytes -> Int -> Int
hEnd bytes section =
    P.wordAt bytes (8 + 4 * section)


hWidth : Bytes -> Int -> Int
hWidth bytes section =
    hEnd bytes section - hAt bytes section


{-| Reads an index: what it says of the whole program, and its parts in their order, each with its segment as bytes of its own. It is `Nothing` for
bytes that `encode` did not write. A segment is looked at only as far as its label; the rest of it is found damaged when it is read (`decodeUnit`).
-}
decode : Bytes -> Maybe ( Whole, List Placed )
decode bytes =
    let
        width : Int
        width =
            Bytes.width bytes
    in
    if width < headAt || P.wordAt bytes 0 /= magic || P.wordAt bytes 4 /= format || not (P.rising bytes 8 headSections headAt (P.wordAt bytes (8 + 4 * (headSections - 1)))) || hEnd bytes (headSections - 1) > width then
        Nothing

    else if hWidth bytes 0 /= 28 then
        Nothing

    else
        let
            count : Int -> Int
            count i =
                P.wordAt bytes (headAt + 4 * i)

            units : Int
            units =
                count 0

            functions : Int
            functions =
                count 1

            types : Int
            types =
                count 2

            layouts : Int
            layouts =
                count 3

            members : Int
            members =
                count 4

            origins : Int
            origins =
                count 5

            erased : Int
            erased =
                count 6

            segmentsAt : Int
            segmentsAt =
                hEnd bytes (headSections - 1)

            h : Int -> Int -> Bool
            h section wide =
                hWidth bytes section == wide

            at : Int -> Int
            at =
                hAt bytes
        in
        if
            h 1 filesWidth
                && h 2 (8 * units)
                && h 3 (8 * units)
                && h 4 (4 * units)
                && h 5 (4 * units)
                && h 6 units
                && h 7 (16 * units)
                && h 8 (16 * units)
                && h 9 (16 * units)
                && h 11 (8 * types)
                && h 12 (8 * types)
                && h 13 (8 * types)
                && h 14 (8 * types)
                && h 15 (8 * layouts)
                && h 16 (8 * layouts)
                && h 17 (8 * layouts)
                && h 18 (8 * layouts)
                && h 19 (8 * members)
                && h 20 (4 * members)
                && h 21 (4 * origins)
                && h 23 (8 * erased)
                && h 24 (8 * erased)
                && h 25 (8 * erased)
                && h 26 (8 * erased)
                && h 27 erased
                && P.rising bytes (at 4) units 0 (width - segmentsAt)
                && P.rising bytes (at 21) origins 0 (hWidth bytes 22)
                && allBelow bytes (at 20) members origins
                && (List.sum (P.words bytes (at 5) units) == functions)
        then
            let
                typePairs : Int -> Int -> List ( Name, Name )
                typePairs section n =
                    List.map2 Tuple.pair (names2 bytes (at section) (at (section + 1)) n) (names2 bytes (at (section + 2)) (at (section + 3)) n)

                typeTable : List ( Name, Name )
                typeTable =
                    typePairs 11 types

                layoutTable : List ( Name, Name )
                layoutTable =
                    typePairs 15 layouts

                memberTable : List ( Int, Int )
                memberTable =
                    List.map2 Tuple.pair (P.lanes bytes (at 19) members) (P.words bytes (at 20) members)

                erasedTable : List ( Name, Maybe Name )
                erasedTable =
                    List.map3
                        (\key other has ->
                            ( key
                            , if has == 1 then
                                Just other

                              else
                                Nothing
                            )
                        )
                        (names2 bytes (at 23) (at 24) erased)
                        (names2 bytes (at 25) (at 26) erased)
                        (P.bytesFrom bytes (at 27) erased)

                tablesWhole : Bool
                tablesWhole =
                    List.all (\( key, said ) -> wholeNames [ key, said ]) typeTable
                        && List.all (\( key, said ) -> wholeNames [ key, said ]) layoutTable
                        && whole (List.map Tuple.first memberTable)
                        && List.all (\( key, other ) -> wholeNames [ key, Maybe.withDefault ( 0, 0 ) other ]) erasedTable
                        && List.all (\has -> has <= 1) (P.bytesFrom bytes (at 27) erased)
            in
            if not tablesWhole then
                Nothing

            else
                Maybe.map5
                    (\files globals originTexts forms parts ->
                        ( { state = files.state
                          , definitions = files.definitions
                          , sections = globals.sections
                          , buckets = globals.buckets
                          , blocked = globals.blocked
                          , homeTypes = globals.homeTypes
                          , roots = globals.roots
                          , forms = forms
                          , types = typeTable
                          , layouts = layoutTable
                          , origins = originTexts
                          , members = memberTable
                          , erased = erasedTable
                          }
                        , parts
                        )
                    )
                    (filesOf bytes)
                    (globalsOf bytes (at 10) (hEnd bytes 10))
                    (textsIn bytes (at 21) (at 22) origins)
                    (formsOf bytes (at 28) (hEnd bytes 28))
                    (partsBack bytes segmentsAt (units - 1) [])

        else
            Nothing


{-| The parts from number `i` down to the first, put before `acc`.
-}
partsBack : Bytes -> Int -> Int -> List Placed -> Maybe (List Placed)
partsBack bytes segmentsAt i acc =
    if i < 0 then
        Just acc

    else
        let
            at : Int -> Int
            at =
                hAt bytes

            from : Int
            from =
                segmentsAt
                    + (if i == 0 then
                        0

                       else
                        P.wordAt bytes (at 4 + 4 * i - 4)
                      )

            to : Int
            to =
                segmentsAt + P.wordAt bytes (at 4 + 4 * i)

            unitFlags : Int
            unitFlags =
                P.byteAt bytes (at 6 + i)

            ( after, segment ) =
                Fast.bytes (to - from) bytes from

            label : Maybe String
            label =
                -- The label is the first thing of the first section after the counts.
                graphWidth bytes from to
                    |> Maybe.andThen
                        (\_ ->
                            let
                                ( o1, text ) =
                                    P.text bytes (from + P.wordAt bytes from)
                            in
                            if o1 <= to then
                                Just text

                            else
                                Nothing
                        )
        in
        case label of
            Just text ->
                if
                    (after >= Fast.bad)
                        || (unitFlags > 1)
                        || (unitFlags == 0 && not (P.noHashAt bytes (at 8 + 16 * i)))
                        || (Parts.nameOf text /= ( P.laneAt bytes (at 2 + 8 * i), P.laneAt bytes (at 3 + 8 * i) ))
                then
                    Nothing

                else
                    partsBack bytes
                        segmentsAt
                        (i - 1)
                        ({ label = text
                         , specs = P.wordAt bytes (at 5 + 4 * i)
                         , file = P.hashAt bytes (at 7 + 16 * i)
                         , unit =
                            if unitFlags == 1 then
                                P.hashAt bytes (at 8 + 16 * i)

                            else
                                ""
                         , hash = P.hashAt bytes (at 9 + 16 * i)
                         , segment = segment
                         }
                            :: acc
                        )

            Nothing ->
                Nothing


{-| A list after its count, each item read by `item` from where the one before it ended. It ends at the first read that fails.
-}
listOf : (Bytes -> Int -> ( Int, a )) -> Bytes -> Int -> ( Int, List a )
listOf item bytes at =
    let
        ( after, count ) =
            P.v bytes at
    in
    listGo item bytes count after []


listGo : (Bytes -> Int -> ( Int, a )) -> Bytes -> Int -> Int -> List a -> ( Int, List a )
listGo item bytes left at acc =
    if at >= Fast.bad then
        ( Fast.bad, [] )

    else if left <= 0 then
        ( at, List.reverse acc )

    else
        let
            ( after, x ) =
                item bytes at
        in
        listGo item bytes (left - 1) after (x :: acc)


optionalHash : Bytes -> Int -> ( Int, String )
optionalHash bytes at =
    case P.byteAt bytes at of
        0 ->
            ( at + 1, "" )

        1 ->
            if at + 17 <= Bytes.width bytes then
                ( at + 17, P.hashAt bytes (at + 1) )

            else
                ( Fast.bad, "" )

        _ ->
            ( Fast.bad, "" )


textAnd : (Bytes -> Int -> ( Int, a )) -> Bytes -> Int -> ( Int, ( String, a ) )
textAnd second bytes at =
    let
        ( o1, text ) =
            P.text bytes at

        ( o2, x ) =
            second bytes o1
    in
    ( o2, ( text, x ) )


numberAnd : (Bytes -> Int -> ( Int, a )) -> Bytes -> Int -> ( Int, ( Int, a ) )
numberAnd second bytes at =
    let
        ( o1, n ) =
            P.v bytes at

        ( o2, x ) =
            second bytes o1
    in
    ( o2, ( n, x ) )


type alias Globals =
    { sections : List ( String, String )
    , buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    }


{-| What the section of the globals says, which must end at `end`.
-}
globalsOf : Bytes -> Int -> Int -> Maybe Globals
globalsOf bytes at end =
    let
        ( o1, sections ) =
            listOf (textAnd optionalHash) bytes at

        ( o2, buckets ) =
            listOf (textAnd P.v) bytes o1

        ( o3, blocked ) =
            listOf P.memberHash bytes o2

        ( o4, homeTypes ) =
            listOf (textAnd P.name) bytes o3

        ( o5, roots ) =
            listOf P.name bytes o4
    in
    if o5 == end then
        Just { sections = sections, buckets = buckets, blocked = blocked, homeTypes = homeTypes, roots = roots }

    else
        Nothing


{-| What the section of the forms says, which must end at `end`.
-}
formsOf : Bytes -> Int -> Int -> Maybe Forms
formsOf bytes at end =
    let
        ( o1, strings ) =
            listOf P.text bytes at

        ( o2, rows ) =
            listOf P.typeRow bytes o1

        ( o3, erased ) =
            P.numbers bytes o2

        ( o4, nullable ) =
            listOf (numberAnd P.text) bytes o3

        ( o5, tagged ) =
            listOf (numberAnd P.text) bytes o4
    in
    if o5 == end then
        Just { strings = strings, rows = rows, erased = erased, nullable = nullable, tagged = tagged }

    else
        Nothing
