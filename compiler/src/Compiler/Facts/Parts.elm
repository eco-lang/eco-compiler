module Compiler.Facts.Parts exposing
    ( Name, nameOf, Stored
    , Part, SpecRows, Offers, Ask, encodePart, decodePart
    , Index, Forms, PartRow, encodeIndex, decodeIndex, FileHashes, withFiles
    , Segment, SpecRow, encodeSegment, decodeSegment
    , Sections, Cols, Links, sectionsOf, namesIn, ownNamesIn, otherNamesIn, nameAt, colsIn, globalsIn, linksIn, holdsIn, tablesIn, madeIn, itemAt
    , formatVersion, nameE, nameD, memberHashE, memberHashD, versioned
    )

{-| The files in which a build leaves facts about its specializations and lambdas for the next one
(`Compiler.Facts.Assemble` makes them, `Compiler.GenerateMlir.Store` holds them).

The program is cut in _parts_: the specializations of an output unit are a part, with those of its module that were
inlined everywhere and dropped. There is one file for each part, named by a hash of its bytes, and one _index_, which names
the files of all parts.

No file has a number of the build. A specialization is named by a hash of its symbol (`Name`), and a member of a lambda set
by its hash (`Compiler.Monomorphize.Solver.MemberNames`). Each file has tables of the strings, types and names in it, and all
else in the file refers to these by position. The tables are in the order in which the file first needs an entry. So a file's bytes
follow from what it says.

@docs Name, nameOf, Stored


# Parts

@docs Part, SpecRows, Offers, Ask, encodePart, decodePart


# The index

@docs Index, Forms, PartRow, encodeIndex, decodeIndex, FileHashes, withFiles


# The rows of a part in the index

@docs Segment, SpecRow, encodeSegment, decodeSegment
@docs Sections, Cols, Links, sectionsOf, namesIn, ownNamesIn, otherNamesIn, nameAt, colsIn, globalsIn, linksIn, holdsIn, tablesIn, madeIn, itemAt


# Format

@docs formatVersion, nameE, nameD, memberHashE, memberHashD, versioned

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.StableHash as StableHash
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Dict exposing (Dict)
import Set


{-| The version of both files. It has to change with their layout and with that of a row (`Compiler.Facts.Rows`).
-}
formatVersion : Int
formatVersion =
    8


{-| The name of a specialization in every build: both lanes of the hash of its symbol.
-}
type alias Name =
    ( Int, Int )


{-| Returns the name that goes with a symbol.
-}
nameOf : String -> Name
nameOf symbol =
    StableHash.finishW (StableHash.stringW symbol StableHash.initW)


{-| A row of `Compiler.Facts.Rows` as it is in a file. The numbers in `blob` are positions in the lists, and these have
positions in the tables of the file. `lambdas` has the symbols of closures as strings, with an empty one for a closure that the
final program does not have, and `vars` is the number of type variables.
-}
type alias Stored =
    { rows : List Int
    , strings : List Int
    , specs : List Int
    , lambdas : List Int
    , vars : Int
    , blob : Bytes
    }



-- ====== PARTS ======


{-| The facts of a part.

  - `label` is the label of its output unit (`Compiler.GenerateMlir.Units.unitLabel`), and `unit` the key of the unit in the
    cache, or empty when it has no unit since all of its specializations were dropped.
  - `hoisted` is the number of constants in it that were moved out of functions.
  - `specs` are its specializations, by symbol. They are the first in `names`, in the same order.
  - `asks` has, for each other part that it reads, the names it reads there and a hash of their values.
  - `through` are those of other parts that code generation reads for it although it does not refer to them: they are in bodies of others that it
    copies.
  - `layouts` are the types whose layout the slices of the unit have in them, and `layoutsHash` is one hash of
    these layouts. `erasures` are all types that its nodes had before the representations were chosen, and those of nodes copied into them.
    `tested` are the types on the paths of its `case`s then. A type is a position in `rows`.
  - `members` are the members of lambda sets in those types, also as positions in `rows`, each with what it stands for if it
    is no lambda, as text (`Compiler.Facts.Rows.originText`), or an empty text.

-}
type alias Part =
    { label : String
    , unit : String
    , hoisted : Int
    , strings : List String
    , rows : List Codec.Row
    , names : List Name
    , specs : List SpecRows
    , asks : List Ask
    , through : List Int
    , layouts : List Int
    , layoutsHash : Name
    , erasures : List Int
    , tested : List Int
    , members : List ( Int, Int )
    }


{-| The facts of a specialization: its rows, a hash of what each step sees of it, the hash of its slice (or an empty string),
and the specializations it refers to: as the monomorphizer made it, once inlining is done, and in the final program. `stamped` are
those that its calls through a function value name in the final program, `copies` those whose body the inliner copied into it, and `called` those that it
keeps in the program once inlining is done through the lambdas it calls (`Compiler.MonoOpt.AbiCloning.calledHomes`). All of these are positions in `names`.
-}
type alias SpecRows =
    { symbol : String
    , source : Maybe Stored
    , inline : Maybe Stored
    , optimize : Maybe Stored
    , closures : Maybe Stored
    , emit : Maybe Stored
    , offers : Offers
    , slice : String
    , before : List Int
    , inlined : List Int
    , final : List Int
    , stamped : List Int
    , copies : List Int
    , called : List Int
    }


{-| A hash of what each step sees of a specialization when it works on another one.
-}
type alias Offers =
    { source : Name
    , inline : Name
    , optimize : Name
    , emit : Name
    }


{-| The names that a part reads in another part, as positions in `names`, and a hash of their values.
-}
type alias Ask =
    { part : String
    , names : List Int
    , values : Name
    }


{-| Writes a part.
-}
encodePart : Part -> Bytes
encodePart part =
    BE.encode
        (BE.sequence
            [ Codec.u formatVersion
            , Codec.stringE part.label
            , hashE part.unit
            , Codec.u part.hoisted
            , Codec.listE Codec.stringE part.strings
            , Codec.listE Codec.rowEncoder part.rows
            , Codec.listE nameE part.names
            , Codec.listE specRowsE part.specs
            , Codec.listE askE part.asks
            , numbersE part.through
            , numbersE part.layouts
            , nameE part.layoutsHash
            , numbersE part.erasures
            , numbersE part.tested
            , Codec.listE (\( member, origin ) -> BE.sequence [ Codec.u member, Codec.u origin ]) part.members
            ]
        )


{-| Reads a part, or gives `Nothing` for bytes that are not one of this format.
-}
decodePart : Bytes -> Maybe Part
decodePart bytes =
    BD.decode (versioned partD) bytes


partD : BD.Decoder Part
partD =
    BD.succeed Part
        |> ap Codec.stringD
        |> ap hashD
        |> ap Codec.tok
        |> ap (Codec.listD Codec.stringD)
        |> ap (Codec.listD Codec.rowDecoder)
        |> ap (Codec.listD nameD)
        |> ap (Codec.listD specRowsD)
        |> ap (Codec.listD (BD.map3 Ask Codec.stringD numbersD nameD))
        |> ap numbersD
        |> ap numbersD
        |> ap nameD
        |> ap numbersD
        |> ap numbersD
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.tok Codec.tok))


askE : Ask -> BE.Encoder
askE ask =
    BE.sequence [ Codec.stringE ask.part, numbersE ask.names, nameE ask.values ]


specRowsE : SpecRows -> BE.Encoder
specRowsE spec =
    BE.sequence
        [ Codec.stringE spec.symbol
        , maybeE storedE spec.source
        , maybeE storedE spec.inline
        , maybeE storedE spec.optimize
        , maybeE storedE spec.closures
        , maybeE storedE spec.emit
        , nameE spec.offers.source
        , nameE spec.offers.inline
        , nameE spec.offers.optimize
        , nameE spec.offers.emit
        , hashE spec.slice
        , numbersE spec.before
        , numbersE spec.inlined
        , numbersE spec.final
        , numbersE spec.stamped
        , numbersE spec.copies
        , numbersE spec.called
        ]


specRowsD : BD.Decoder SpecRows
specRowsD =
    BD.succeed SpecRows
        |> ap Codec.stringD
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (Codec.mayD storedD)
        |> ap (BD.map4 Offers nameD nameD nameD nameD)
        |> ap hashD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD
        |> ap numbersD



-- ====== THE INDEX ======


{-| What every build reads of the facts: the index, with the rows of the specializations as bytes.

  - `state` and `definitions` are the hashes of the state file and of the definitions file that the build wrote.
  - `readers` is the hash that names the file with the readers of names, types and members (`Compiler.Facts.Readers`).
  - `buckets` has the number of output units of each module.
  - `blocked` has the hashes of the members of lambda sets that no call may be stamped with.
  - `homeTypes` has for each part, by its label, a hash of what the declared types of its functions leave open (`Compiler.IR.Mono.HomeType`).
  - `roots` are the names of the specializations that the program starts from. What is reached from these is in the program.
  - `forms` are the types that did not get the ordinary representation, and what they got.
  - `parts` are the parts in the order of their units, and `rows` has for each of them, in that order, the rows of its specializations
    (`Segment`, as `encodeSegment` writes it).

The rows of a part are bytes here, and say nothing of another part but names. So a build that does not make a part again writes its rows as they are, and
reads of them only what it is asked for. Two indexes are not compared with `==`, which does not look into bytes: compare what `rows` says.

-}
type alias Index =
    { state : String
    , definitions : String
    , readers : String
    , buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    , forms : Forms
    , parts : List PartRow
    , rows : List Bytes
    }


{-| The types that did not get the ordinary representation, as positions in `rows`, which with `strings` are tables of their own: those that were erased,
and those that got another form with the name of that form.
-}
type alias Forms =
    { strings : List String
    , rows : List Codec.Row
    , erased : List Int
    , nullable : List ( Int, String )
    , tagged : List ( Int, String )
    }


{-| A part in the index: its label, the hash that names its file, the key of its unit as the file has it (or an empty string for a part without a unit), the
sections of the state file that its specializations are in, with a hash of the records of each, how many specializations it has, and the parts that it
reads, as positions in the parts of the index.

The key of the unit is here so that a build which does not make the part again can take the unit from the fragment cache without reading the file of the
part.

-}
type alias PartRow =
    { label : String
    , file : String
    , unit : String
    , sections : List ( String, String )
    , specs : Int
    , asks : List Int
    }


{-| The rows of the specializations of a part in the index, with the tables that they refer to by position.

  - `names` has first the names of its own specializations, in the order of `specs`, and then those of the others that its rows name.
  - `strings` and `rows` are the tables of the items. The first `made.strings` and `made.rows` of them are all that the `madeAs` items refer to.
  - `specs` are its specializations, in the order of their symbols.

-}
type alias Segment =
    { names : List Name
    , strings : List String
    , rows : List Codec.Row
    , made : { strings : Int, rows : Int }
    , specs : List SpecRow
    }


{-| A specialization in the index: its global (the home, as a unit names it, and the name), whether the final program has it, the rows that each build needs
of the whole program, and the specializations that it refers to in the final program, as positions in the names of its `Segment`. From these come the
users of each specialization.

  - `made` says that a step after the monomorphizer made it, `loops` that it is in a cycle of calls when the inliner runs. `madeAs` is then
    what the registry says of it (`Compiler.Facts.Rows.MadeRow`).
  - `counts` says that the number of units of its module is made from it, among others.
  - `arity` is one more than the number of its parameters in the final program, or 0 when that does not have it.
  - `shows` is what global optimization sees of its arity (`Compiler.MonoOpt.MemberArity.Facts`): 0 when it did not look at it, 1 or 2 when it shows none, and
    otherwise three more than the number of its parameters.
  - `decided` is a hash of what code generation decided for it with the help of others (`Compiler.Facts.Rows.Decided`), if that is anything.
  - `refs` are those that its final code refers to, in the order of their symbols, and `needs` the others that it kept in the program, in that order too.
  - `edges` are the specializations that its node refers to once inlining is done, with those that it keeps in the program then through the lambdas it
    calls, each once and in the order of their positions. A function in a cycle of these is not copied by code generation
    (`Compiler.MonoOpt.InlineRun.copyableBodies`). One that the final program does not have has none.
  - `holds` are the hashes of the members of lambda sets that its row of closures says something of (`Compiler.Facts.Rows.ClosuresRow`), in order. What
    the whole program says of such a member is made from the rows of all that hold it.

-}
type alias SpecRow =
    { home : String
    , name : String
    , live : Bool
    , made : Bool
    , loops : Bool
    , counts : Bool
    , arity : Int
    , shows : Int
    , decided : Maybe Name
    , adds : Maybe Stored
    , graph : Maybe Stored
    , chain : Maybe Stored
    , madeAs : Maybe Stored
    , refs : List Int
    , needs : List Int
    , edges : List Int
    , holds : List Int
    }


{-| Writes the index: what it says of the whole program and of each part, and then the rows of the parts one after the other.
-}
encodeIndex : Index -> Bytes
encodeIndex index =
    BE.encode
        (BE.sequence
            ([ Codec.u formatVersion
             , hashE index.state
             , hashE index.definitions
             , hashE index.readers
             , Codec.listE (\( home, n ) -> BE.sequence [ Codec.stringE home, Codec.u n ]) index.buckets
             , Codec.listE memberHashE index.blocked
             , Codec.listE (\( home, hash ) -> BE.sequence [ Codec.stringE home, nameE hash ]) index.homeTypes
             , Codec.listE nameE index.roots
             , Codec.listE Codec.stringE index.forms.strings
             , Codec.listE Codec.rowEncoder index.forms.rows
             , numbersE index.forms.erased
             , Codec.listE formE index.forms.nullable
             , Codec.listE formE index.forms.tagged
             , Codec.listE
                (\( part, rows ) ->
                    BE.sequence
                        [ Codec.stringE part.label, hashE part.file, hashE part.unit, Codec.listE pairE part.sections, Codec.u part.specs, numbersE part.asks, Codec.u (Bytes.width rows) ]
                )
                (List.map2 Tuple.pair index.parts index.rows)
             ]
                ++ List.map BE.bytes index.rows
            )
        )


{-| The hashes of the state file and of the definitions file.
-}
type alias FileHashes =
    { state : String
    , definitions : String
    }


{-| Returns the bytes of an index with the hashes `to` of the state file and the definitions file. It is `Nothing` for bytes that are no
index of this format, and for an index that has other hashes than `from`. The rest is copied without a look at it.
-}
withFiles : { from : FileHashes, to : FileHashes } -> Bytes -> Maybe Bytes
withFiles { from, to } bytes =
    let
        rest : Int -> Int -> BD.Decoder Bytes
        rest state definitions =
            let
                head : Int
                head =
                    Bytes.width (BE.encode (BE.sequence [ Codec.u formatVersion, hashE (String.repeat state "0"), hashE (String.repeat definitions "0") ]))
            in
            BD.bytes (Bytes.width bytes - head)
    in
    BD.decode
        (versioned
            (BD.map2
                (\state definitions ->
                    if { state = state, definitions = definitions } == from then
                        rest (String.length state) (String.length definitions)

                    else
                        BD.fail
                )
                hashD
                hashD
                |> BD.andThen identity
            )
        )
        bytes
        |> Maybe.map (\body -> BE.encode (BE.sequence [ Codec.u formatVersion, hashE to.state, hashE to.definitions, BE.bytes body ]))


{-| Reads an index, or gives `Nothing` for bytes that are not one of this format. The rows of the parts are not looked into: a part whose rows are
damaged is found when they are read (`decodeSegment`, `sectionsOf`).
-}
decodeIndex : Bytes -> Maybe Index
decodeIndex bytes =
    BD.decode (versioned indexD) bytes


indexD : BD.Decoder Index
indexD =
    BD.succeed
        (\state definitions readers buckets blocked homeTypes roots forms parts ->
            { state = state, definitions = definitions, readers = readers, buckets = buckets, blocked = blocked, homeTypes = homeTypes, roots = roots, forms = forms, parts = parts }
        )
        |> ap hashD
        |> ap hashD
        |> ap hashD
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.stringD Codec.tok))
        |> ap (Codec.listD memberHashD)
        |> ap (Codec.listD (BD.map2 Tuple.pair Codec.stringD nameD))
        |> ap (Codec.listD nameD)
        |> ap (BD.map5 Forms (Codec.listD Codec.stringD) (Codec.listD Codec.rowDecoder) numbersD (Codec.listD formD) (Codec.listD formD))
        |> ap (Codec.listD (BD.map2 Tuple.pair (BD.succeed PartRow |> ap Codec.stringD |> ap hashD |> ap hashD |> ap (Codec.listD pairD) |> ap Codec.tok |> ap numbersD) Codec.tok))
        |> BD.andThen
            (\head ->
                BD.loop ( head.parts, [] )
                    (\( left, acc ) ->
                        case left of
                            [] ->
                                BD.succeed (BD.Done (List.reverse acc))

                            ( _, width ) :: more ->
                                BD.map (\rows -> BD.Loop ( more, rows :: acc )) (BD.bytes width)
                    )
                    |> BD.map
                        (\rows ->
                            { state = head.state
                            , definitions = head.definitions
                            , readers = head.readers
                            , buckets = head.buckets
                            , blocked = head.blocked
                            , homeTypes = head.homeTypes
                            , roots = head.roots
                            , forms = head.forms
                            , parts = List.map Tuple.first head.parts
                            , rows = rows
                            }
                        )
            )



-- ====== THE ROWS OF A PART IN THE INDEX ======


{-| The rows of a part cut into their sections, of which each is read alone: `own` is the number of its specializations, `names` has the names (13 bytes
each, its own first), and the others are what `colsIn`, `globalsIn`, `linksIn`, `holdsIn`, `tablesIn`, `madeIn` and `itemAt` read.
-}
type alias Sections =
    { own : Int
    , others : Int
    , names : Bytes
    , cols : Bytes
    , globals : Bytes
    , links : Bytes
    , holds : Bytes
    , tables : Bytes
    , made : Bytes
    , adds : Bytes
    , graph : Bytes
    , chain : Bytes
    }


{-| What the flags and small numbers of a specialization say (`SpecRow`).
-}
type alias Cols =
    { live : Bool
    , made : Bool
    , loops : Bool
    , counts : Bool
    , arity : Int
    , shows : Int
    , decided : Maybe Name
    }


{-| The specializations that one refers to (`SpecRow`), as positions in the names.
-}
type alias Links =
    { refs : List Int
    , needs : List Int
    , edges : List Int
    }


{-| Writes the rows of a part.

    names      13 bytes each, its own first
    cols       for each: flags, arity, shows, and the hash of what was decided if the flags say so
    globals    the homes and names as a table of strings, and for each its two positions there
    links      for each: refs, a byte that says what follows, needs, edges
    holds      for each that holds a member: its position and the hashes
    tables     how many strings and rows the `madeAs` items need, the strings, the rows
    made       for each that a later step made: its position and its `madeAs` item
    adds, graph, chain
               for each the end of its item, as 4 bytes, and then the items

Every section but the names comes after its width, so that one is reached without reading those before it.

-}
encodeSegment : Segment -> Bytes
encodeSegment segment =
    let
        own : Int
        own =
            List.length segment.specs

        ( globalAt, globals ) =
            List.foldl
                (\text ( at, acc ) ->
                    if Dict.member text at then
                        ( at, acc )

                    else
                        ( Dict.insert text (Dict.size at) at, text :: acc )
                )
                ( Dict.empty, [] )
                (List.concatMap (\spec -> [ spec.home, spec.name ]) segment.specs)

        placeOf : String -> Int
        placeOf text =
            Maybe.withDefault 0 (Dict.get text globalAt)

        block : BE.Encoder -> BE.Encoder
        block encoder =
            let
                bytes : Bytes
                bytes =
                    BE.encode encoder
            in
            BE.sequence [ Codec.u (Bytes.width bytes), BE.bytes bytes ]

        positioned : (SpecRow -> Maybe a) -> List ( Int, a )
        positioned field =
            List.indexedMap (\i spec -> Maybe.map (Tuple.pair i) (field spec)) segment.specs |> List.filterMap identity

        items : (SpecRow -> Maybe Stored) -> BE.Encoder
        items field =
            let
                written : List Bytes
                written =
                    List.map (\spec -> Maybe.withDefault emptyBytes (Maybe.map (\item -> BE.encode (storedE item)) (field spec))) segment.specs

                ends : List Int
                ends =
                    List.foldl (\bytes ( end, acc ) -> ( end + Bytes.width bytes, (end + Bytes.width bytes) :: acc )) ( 0, [] ) written |> Tuple.second |> List.reverse
            in
            block (BE.sequence (List.map (BE.unsignedInt32 Bytes.LE) ends ++ List.map BE.bytes written))
    in
    BE.encode
        (BE.sequence
            [ Codec.u own
            , Codec.u (List.length segment.names - own)
            , BE.sequence (List.map nameE segment.names)
            , block
                (BE.sequence
                    (List.map
                        (\spec ->
                            BE.sequence
                                [ BE.unsignedInt8 (flag 1 spec.live + flag 2 spec.made + flag 4 spec.loops + flag 8 (spec.decided /= Nothing) + flag 32 spec.counts)
                                , Codec.u spec.arity
                                , Codec.u spec.shows
                                , Maybe.withDefault nothingE (Maybe.map nameE spec.decided)
                                ]
                        )
                        segment.specs
                    )
                )
            , block
                (BE.sequence
                    (Codec.listE Codec.stringE (List.reverse globals)
                        :: List.map (\spec -> BE.sequence [ Codec.u (placeOf spec.home), Codec.u (placeOf spec.name) ]) segment.specs
                    )
                )
            , block
                (BE.sequence
                    (List.map
                        (\spec ->
                            BE.sequence
                                [ numbersE spec.refs

                                -- The edges are most often the references and the needs together, so a byte says whether they are written.
                                , BE.unsignedInt8 (flag 1 (not (List.isEmpty spec.needs)) + flag 2 (edgesDiffer spec))
                                , if List.isEmpty spec.needs then
                                    nothingE

                                  else
                                    numbersE spec.needs
                                , if edgesDiffer spec then
                                    numbersE spec.edges

                                  else
                                    nothingE
                                ]
                        )
                        segment.specs
                    )
                )
            , block
                (Codec.listE (\( at, holds ) -> BE.sequence [ Codec.u at, Codec.listE memberHashE holds ])
                    (positioned
                        (\spec ->
                            if List.isEmpty spec.holds then
                                Nothing

                            else
                                Just spec.holds
                        )
                    )
                )
            , block
                (BE.sequence
                    [ Codec.u segment.made.strings
                    , Codec.u segment.made.rows
                    , block (Codec.listE Codec.stringE segment.strings)
                    , Codec.listE Codec.rowEncoder segment.rows
                    ]
                )
            , block (Codec.listE (\( at, item ) -> BE.sequence [ Codec.u at, storedE item ]) (positioned .madeAs))
            , items .adds
            , items .graph
            , items .chain
            ]
        )


emptyBytes : Bytes
emptyBytes =
    BE.encode (BE.sequence [])


{-| Reads all the rows of a part, or gives `Nothing` for bytes that `encodeSegment` did not write.
-}
decodeSegment : Bytes -> Maybe Segment
decodeSegment bytes =
    sectionsOf bytes
        |> Maybe.andThen
            (\sections ->
                let
                    stored : Bytes -> Maybe (List (Maybe Stored))
                    stored section =
                        List.foldr (\at acc -> Maybe.map2 (::) (itemAt sections.own at section) acc) (Just []) (List.range 0 (sections.own - 1))

                    sparse : List ( Int, a ) -> Int -> Maybe a
                    sparse found =
                        let
                            byPlace : Dict Int a
                            byPlace =
                                Dict.fromList found
                        in
                        \at -> Dict.get at byPlace
                in
                Maybe.map5
                    (\names cols globals links holds ->
                        Maybe.map5
                            (\tables made adds graph chain ->
                                let
                                    madeAt : Int -> Maybe Stored
                                    madeAt =
                                        sparse made.items

                                    holdsAt : Int -> Maybe (List Int)
                                    holdsAt =
                                        sparse holds

                                    rowOf : Int -> ( ( Cols, ( String, String ), Links ), ( Maybe Stored, Maybe Stored, Maybe Stored ) ) -> SpecRow
                                    rowOf at ( ( col, ( home, name ), link ), ( add, graphItem, chainItem ) ) =
                                        { home = home
                                        , name = name
                                        , live = col.live
                                        , made = col.made
                                        , loops = col.loops
                                        , counts = col.counts
                                        , arity = col.arity
                                        , shows = col.shows
                                        , decided = col.decided
                                        , adds = add
                                        , graph = graphItem
                                        , chain = chainItem
                                        , madeAs = madeAt at
                                        , refs = link.refs
                                        , needs = link.needs
                                        , edges = link.edges
                                        , holds = Maybe.withDefault [] (holdsAt at)
                                        }
                                in
                                { names = names
                                , strings = tables.strings
                                , rows = tables.rows
                                , made = tables.made
                                , specs = List.indexedMap rowOf (List.map2 Tuple.pair (List.map3 (\a b c -> ( a, b, c )) cols globals links) (List.map3 (\a b c -> ( a, b, c )) adds graph chain))
                                }
                            )
                            (tablesIn sections)
                            (madeIn sections)
                            (stored sections.adds)
                            (stored sections.graph)
                            (stored sections.chain)
                    )
                    (namesIn sections)
                    (colsIn sections)
                    (globalsIn sections)
                    (linksIn sections)
                    (holdsIn sections)
                    |> Maybe.andThen identity
                    |> Maybe.andThen
                        (\segment ->
                            if List.length segment.specs == sections.own then
                                Just segment

                            else
                                Nothing
                        )
            )


{-| Cuts the rows of a part into their sections, or gives `Nothing` for bytes that are too short for what they say of themselves. Nothing of a section
is read.
-}
sectionsOf : Bytes -> Maybe Sections
sectionsOf bytes =
    let
        blockD : BD.Decoder Bytes
        blockD =
            Codec.tok |> BD.andThen BD.bytes
    in
    BD.decode
        (BD.map2 Tuple.pair Codec.tok Codec.tok
            |> BD.andThen
                (\( own, others ) ->
                    BD.succeed (Sections own others)
                        |> ap (BD.bytes (13 * (own + others)))
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                        |> ap blockD
                )
        )
        bytes


times : Int -> BD.Decoder a -> BD.Decoder (List a)
times count decoder =
    BD.loop ( count, [] )
        (\( left, acc ) ->
            if left <= 0 then
                BD.succeed (BD.Done (List.reverse acc))

            else
                BD.map (\a -> BD.Loop ( left - 1, a :: acc )) decoder
        )


{-| Returns the names of a part: those of its own specializations first, and then the others that its rows name.
-}
namesIn : Sections -> Maybe (List Name)
namesIn sections =
    BD.decode (times (sections.own + sections.others) nameD) sections.names


{-| Returns the names of the specializations of a part, in their order.
-}
ownNamesIn : Sections -> Maybe (List Name)
ownNamesIn sections =
    BD.decode (times sections.own nameD) sections.names


{-| Returns the names of the specializations of other parts that the rows of a part name.
-}
otherNamesIn : Sections -> Maybe (List Name)
otherNamesIn sections =
    BD.decode (BD.bytes (13 * sections.own) |> BD.andThen (\_ -> times sections.others nameD)) sections.names


{-| Returns the name at a position of the names of a part.
-}
nameAt : Sections -> Int -> Maybe Name
nameAt sections at =
    if at < 0 || at >= sections.own + sections.others then
        Nothing

    else
        BD.decode (BD.bytes (13 * at) |> BD.andThen (\_ -> nameD)) sections.names


{-| Returns the flags and small numbers of the specializations of a part.
-}
colsIn : Sections -> Maybe (List Cols)
colsIn sections =
    BD.decode
        (times sections.own
            (BD.unsignedInt8
                |> BD.andThen
                    (\flags ->
                        let
                            has : Int -> Bool
                            has bit =
                                modBy 2 (flags // bit) == 1
                        in
                        if flags > 63 || has 16 then
                            BD.fail

                        else
                            BD.map3 (Cols (has 1) (has 2) (has 4) (has 32))
                                Codec.tok
                                Codec.tok
                                (if has 8 then
                                    BD.map Just nameD

                                 else
                                    BD.succeed Nothing
                                )
                    )
            )
        )
        sections.cols


{-| Returns the home and the name of the global of each specialization of a part.
-}
globalsIn : Sections -> Maybe (List ( String, String ))
globalsIn sections =
    BD.decode
        (Codec.listD Codec.stringD
            |> BD.andThen
                (\strings ->
                    let
                        texts : Array String
                        texts =
                            Array.fromList strings

                        textD : BD.Decoder String
                        textD =
                            Codec.tok
                                |> BD.andThen
                                    (\at ->
                                        case Array.get at texts of
                                            Just text ->
                                                BD.succeed text

                                            Nothing ->
                                                BD.fail
                                    )
                    in
                    times sections.own (BD.map2 Tuple.pair textD textD)
                )
        )
        sections.globals


{-| Returns what each specialization of a part refers to.
-}
linksIn : Sections -> Maybe (List Links)
linksIn sections =
    BD.decode
        (times sections.own
            (BD.map2 Tuple.pair numbersD BD.unsignedInt8
                |> BD.andThen
                    (\( refs, more ) ->
                        if more > 3 then
                            BD.fail

                        else
                            BD.map2
                                (\needs edges ->
                                    { refs = refs, needs = needs, edges = Maybe.withDefault (bothOf { refs = refs, needs = needs }) edges }
                                )
                                (if modBy 2 more == 1 then
                                    numbersD

                                 else
                                    BD.succeed []
                                )
                                (if more >= 2 then
                                    BD.map Just numbersD

                                 else
                                    BD.succeed Nothing
                                )
                    )
            )
        )
        sections.links


{-| Returns the members of lambda sets that the specializations of a part hold, each with its position in the part. One that holds none is not listed.
-}
holdsIn : Sections -> Maybe (List ( Int, List Int ))
holdsIn sections =
    BD.decode (Codec.listD (BD.map2 Tuple.pair Codec.tok (Codec.listD memberHashD))) sections.holds


{-| Returns the tables of the items of a part.
-}
tablesIn : Sections -> Maybe { strings : List String, rows : List Codec.Row, made : { strings : Int, rows : Int } }
tablesIn sections =
    BD.decode
        (BD.map4 (\madeStrings madeRows strings rows -> { strings = strings, rows = rows, made = { strings = madeStrings, rows = madeRows } })
            Codec.tok
            Codec.tok
            (Codec.tok |> BD.andThen (\_ -> Codec.listD Codec.stringD))
            (Codec.listD Codec.rowDecoder)
        )
        sections.tables


{-| Returns the `madeAs` items of a part, each with its position in the part, and of the tables only what these items refer to.
-}
madeIn : Sections -> Maybe { strings : List String, rows : List Codec.Row, items : List ( Int, Stored ) }
madeIn sections =
    BD.decode (Codec.listD (BD.map2 Tuple.pair Codec.tok storedD)) sections.made
        |> Maybe.andThen
            (\items ->
                if List.isEmpty items then
                    Just { strings = [], rows = [], items = [] }

                else
                    BD.decode
                        (BD.map2 Tuple.pair Codec.tok Codec.tok
                            |> BD.andThen
                                (\( madeStrings, madeRows ) ->
                                    BD.map2 (\strings rows -> { strings = strings, rows = rows, items = items })
                                        (Codec.tok |> BD.andThen BD.bytes |> BD.andThen (\table -> fromMaybe (BD.decode (Codec.tok |> BD.andThen (\_ -> times madeStrings Codec.stringD)) table)))
                                        (Codec.tok |> BD.andThen (\_ -> times madeRows Codec.rowDecoder))
                                )
                        )
                        sections.tables
            )


fromMaybe : Maybe a -> BD.Decoder a
fromMaybe maybe =
    case maybe of
        Just a ->
            BD.succeed a

        Nothing ->
            BD.fail


{-| Returns the item of the specialization at a position in a part with `own` specializations, from the section of the `adds`, `graph` or `chain` items
(`Sections`). The answer is `Just Nothing` for one that has no item, and `Nothing` when the section cannot be read there.
-}
itemAt : Int -> Int -> Bytes -> Maybe (Maybe Stored)
itemAt own at section =
    if at < 0 || at >= own then
        Nothing

    else
        BD.decode
            (BD.bytes (4 * max 0 (at - 1))
                |> BD.andThen
                    (\_ ->
                        if at == 0 then
                            BD.map (Tuple.pair 0) (BD.unsignedInt32 Bytes.LE)

                        else
                            BD.map2 Tuple.pair (BD.unsignedInt32 Bytes.LE) (BD.unsignedInt32 Bytes.LE)
                    )
            )
            section
            |> Maybe.andThen
                (\( from, to ) ->
                    if to == from then
                        Just Nothing

                    else if to < from then
                        Nothing

                    else
                        BD.decode (BD.bytes (4 * own + from) |> BD.andThen (\_ -> BD.bytes (to - from))) section
                            |> Maybe.andThen (BD.decode storedD)
                            |> Maybe.map Just
                )


{-| The references and the needs of a row together, each once, in the order of their positions.
-}
bothOf : { a | refs : List Int, needs : List Int } -> List Int
bothOf spec =
    Set.toList (Set.fromList (spec.refs ++ spec.needs))


edgesDiffer : SpecRow -> Bool
edgesDiffer spec =
    spec.edges /= bothOf spec


flag : Int -> Bool -> Int
flag bit there =
    if there then
        bit

    else
        0


nothingE : BE.Encoder
nothingE =
    BE.sequence []


{-| Writes the hash of a member, which has 52 bits, as two numbers. `Codec.tok` reads none of more than 35 bits.
-}
memberHashE : Int -> BE.Encoder
memberHashE hash =
    BE.sequence [ Codec.u (hash // 67108864), Codec.u (modBy 67108864 hash) ]


{-| Reads the hash of a member.
-}
memberHashD : BD.Decoder Int
memberHashD =
    BD.map2 (\high low -> high * 67108864 + low) Codec.tok Codec.tok


formE : ( Int, String ) -> BE.Encoder
formE ( row, form ) =
    BE.sequence [ Codec.u row, Codec.stringE form ]


formD : BD.Decoder ( Int, String )
formD =
    BD.map2 Tuple.pair Codec.tok Codec.stringD



-- ====== PIECES ======


{-| Reads the version of the format and then the rest, or fails for another version.
-}
versioned : BD.Decoder a -> BD.Decoder a
versioned decoder =
    Codec.tok
        |> BD.andThen
            (\version ->
                if version == formatVersion then
                    decoder

                else
                    BD.fail
            )


{-| Most items have no strings, closures or type variables. So a first byte says which of the three there are.
-}
storedE : Stored -> BE.Encoder
storedE item =
    let
        strings : Bool
        strings =
            not (List.isEmpty item.strings)

        lambdas : Bool
        lambdas =
            not (List.isEmpty item.lambdas)

        vars : Bool
        vars =
            item.vars /= 0

        optional : Bool -> BE.Encoder -> List BE.Encoder -> List BE.Encoder
        optional there encoder rest =
            if there then
                encoder :: rest

            else
                rest
    in
    BE.sequence
        (BE.unsignedInt8 (flag 1 strings + flag 2 lambdas + flag 4 vars)
            :: numbersE item.rows
            :: numbersE item.specs
            :: optional strings
                (numbersE item.strings)
                (optional lambdas
                    (numbersE item.lambdas)
                    (optional vars
                        (Codec.u item.vars)
                        [ Codec.u (Bytes.width item.blob), BE.bytes item.blob ]
                    )
                )
        )


storedD : BD.Decoder Stored
storedD =
    let
        optional : Bool -> a -> BD.Decoder a -> BD.Decoder a
        optional there none decoder =
            if there then
                decoder

            else
                BD.succeed none
    in
    BD.unsignedInt8
        |> BD.andThen
            (\has ->
                if has > 7 then
                    BD.fail

                else
                    BD.succeed (\rows specs strings lambdas vars blob -> { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = vars, blob = blob })
                        |> ap numbersD
                        |> ap numbersD
                        |> ap (optional (modBy 2 has == 1) [] numbersD)
                        |> ap (optional (modBy 2 (has // 2) == 1) [] numbersD)
                        |> ap (optional (has >= 4) 0 Codec.tok)
                        |> ap (Codec.tok |> BD.andThen BD.bytes)
            )


{-| Writes a name in 13 bytes: the low 32 bits of each lane, then the high 20 bits of both.
-}
nameE : Name -> BE.Encoder
nameE ( a, b ) =
    let
        high : Int
        high =
            (a // 4294967296) * 1048576 + b // 4294967296
    in
    BE.sequence
        [ BE.unsignedInt32 Bytes.LE (modBy 4294967296 a)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 b)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 high)
        , BE.unsignedInt8 (high // 4294967296)
        ]


{-| Reads a name.
-}
nameD : BD.Decoder Name
nameD =
    BD.map4
        (\a b low top ->
            let
                high : Int
                high =
                    top * 4294967296 + low
            in
            ( (high // 1048576) * 4294967296 + a, modBy 1048576 high * 4294967296 + b )
        )
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        BD.unsignedInt8


{-| Writes a hash of 32 hex digits in 16 bytes, after a byte that says that there is one. The empty text stands for none.
-}
hashE : String -> BE.Encoder
hashE hash =
    if hash == "" then
        BE.unsignedInt8 0

    else
        BE.sequence (BE.unsignedInt8 1 :: List.map (\at -> BE.unsignedInt32 Bytes.BE (hexToInt (String.slice at (at + 8) hash))) [ 0, 8, 16, 24 ])


hashD : BD.Decoder String
hashD =
    Codec.boolD
        |> BD.andThen
            (\there ->
                if there then
                    BD.map4 (\a b c d -> String.concat [ intToHex a, intToHex b, intToHex c, intToHex d ])
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)
                        (BD.unsignedInt32 Bytes.BE)

                else
                    BD.succeed ""
            )


hexToInt : String -> Int
hexToInt =
    String.foldl
        (\c n ->
            let
                code : Int
                code =
                    Char.toCode c
            in
            16
                * n
                + (if code >= 97 then
                    code - 87

                   else
                    code - 48
                  )
        )
        0


{-| Writes a number below 2^32 with eight hex digits.
-}
intToHex : Int -> String
intToHex n0 =
    let
        go : Int -> Int -> String -> String
        go left n acc =
            if left == 0 then
                acc

            else
                go (left - 1) (n // 16) (String.cons (digit (modBy 16 n)) acc)

        digit : Int -> Char
        digit d =
            if d < 10 then
                Char.fromCode (48 + d)

            else
                Char.fromCode (87 + d)
    in
    go 8 n0 ""


numbersE : List Int -> BE.Encoder
numbersE =
    Codec.listE Codec.u


numbersD : BD.Decoder (List Int)
numbersD =
    Codec.listD Codec.tok


pairE : ( String, String ) -> BE.Encoder
pairE ( a, b ) =
    BE.sequence [ Codec.stringE a, hashE b ]


pairD : BD.Decoder ( String, String )
pairD =
    BD.map2 Tuple.pair Codec.stringD hashD


boolE : Bool -> BE.Encoder
boolE b =
    BE.unsignedInt8
        (if b then
            1

         else
            0
        )


maybeE : (a -> BE.Encoder) -> Maybe a -> BE.Encoder
maybeE encoder maybe =
    case maybe of
        Just a ->
            BE.sequence [ boolE True, encoder a ]

        Nothing ->
            boolE False


ap : BD.Decoder a -> BD.Decoder (a -> b) -> BD.Decoder b
ap argument function =
    BD.map2 (<|) function argument
