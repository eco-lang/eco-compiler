module Compiler.Facts.PartsTest exposing (suite)

{-| Tests of the files that hold the facts for the next build (`Compiler.Facts.Parts`).

What the tests establish, with random contents:

  - "part reads back", "index reads back": what is read is what was written. The rows of the parts of an index are bytes, which `==` does not look
    into, so they are compared by what they say and byte by byte.
  - "rows of a part read back", "rows of a part, one section alone": the rows that the index has of a part (`Parts.Segment`) are read back whole, and
    each section of them is read alone with the same answer: the names, the items by position, and the `madeAs` items with the start of the tables.
  - "cut short": a part, an index or the rows of a part that lack their last bytes are not read.
  - "other version": a file of another format is not read, a newer one or an older one.
  - "other files": `withFiles` changes the two hashes of an index and nothing else, also when there was none before.
  - "files of another program": `withFiles` gives nothing for an index that has other hashes than those it is told to replace.
  - "names": two symbols have two names, and a name is the same in each run.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Facts.Parts as Parts
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test, describe, fuzz, fuzz3, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Parts"
        [ fuzz part "part reads back" <|
            \value -> Parts.decodePart (Parts.encodePart value) |> Expect.equal (Just value)
        , fuzz index "index reads back" <|
            \value -> Maybe.map shown (Parts.decodeIndex (Parts.encodeIndex value)) |> alike (Just (shown value))
        , fuzz segment "rows of a part read back" <|
            \value ->
                Parts.decodeSegment (Parts.encodeSegment value)
                    |> Maybe.map (\read -> ( withoutBlobs read, bytesOf (Parts.encodeSegment read) ))
                    |> alike (Just ( withoutBlobs value, bytesOf (Parts.encodeSegment value) ))
        , fuzz segment "rows of a part, one section alone" <|
            \value ->
                case Parts.sectionsOf (Parts.encodeSegment value) of
                    Nothing ->
                        Expect.fail "the sections cannot be cut"

                    Just sections ->
                        let
                            own : Int
                            own =
                                List.length value.specs

                            items : (Parts.SpecRow -> Maybe Parts.Stored) -> List (Maybe (Maybe (List Int)))
                            items field =
                                List.map (field >> Maybe.map storedBytes >> Just) value.specs

                            read : Bytes -> List (Maybe (Maybe (List Int)))
                            read section =
                                List.map (\at -> Parts.itemAt own at section |> Maybe.map (Maybe.map storedBytes)) (List.range 0 (own - 1))
                        in
                        Expect.all
                            [ \_ -> alike (Just (List.take own value.names)) (Parts.ownNamesIn sections)
                            , \_ -> alike (Just (List.drop own value.names)) (Parts.otherNamesIn sections)
                            , \_ -> alike (List.map Just value.names) (List.map (Parts.nameAt sections) (List.range 0 (List.length value.names - 1)))
                            , \_ -> alike Nothing (Parts.nameAt sections (List.length value.names))
                            , \_ -> alike (items .adds) (read sections.adds)
                            , \_ -> alike (items .graph) (read sections.graph)
                            , \_ -> alike (items .chain) (read sections.chain)
                            , \_ -> alike Nothing (Parts.itemAt own own sections.adds)
                            , \_ ->
                                Parts.madeIn sections
                                    |> Maybe.map (\made -> ( made.strings, made.rows, List.map (Tuple.mapSecond storedBytes) made.items ))
                                    |> alike
                                        (Just
                                            ( if List.all (\spec -> spec.madeAs == Nothing) value.specs then
                                                []

                                              else
                                                List.take value.made.strings value.strings
                                            , if List.all (\spec -> spec.madeAs == Nothing) value.specs then
                                                []

                                              else
                                                List.take value.made.rows value.rows
                                            , List.indexedMap (\at spec -> Maybe.map (\item -> ( at, storedBytes item )) spec.madeAs) value.specs |> List.filterMap identity
                                            )
                                        )
                            , \_ -> alike (Just (List.map (\spec -> ( spec.home, spec.name )) value.specs)) (Parts.globalsIn sections)
                            , \_ -> alike (Just (List.map (\spec -> { refs = spec.refs, needs = spec.needs, edges = spec.edges }) value.specs)) (Parts.linksIn sections)
                            ]
                            ()
        , fuzz segment "rows of a part cut short" <|
            \value ->
                [ cut 1 (Parts.encodeSegment value), cut 3 (Parts.encodeSegment value) ]
                    |> List.filterMap Parts.decodeSegment
                    |> List.length
                    |> Expect.equal 0
        , fuzz part "cut short" <|
            \value ->
                [ cut 1 (Parts.encodePart value), cut 9 (Parts.encodePart value) ]
                    |> List.filterMap Parts.decodePart
                    |> List.length
                    |> Expect.equal 0
        , fuzz index "index cut short" <|
            \value ->
                [ cut 1 (Parts.encodeIndex value), cut 5 (Parts.encodeIndex value) ]
                    |> List.filterMap Parts.decodeIndex
                    |> List.length
                    |> Expect.equal 0
        , fuzz index "other version" <|
            \value ->
                [ Parts.formatVersion + 1, Parts.formatVersion - 1 ]
                    |> List.filterMap (\version -> Parts.decodeIndex (BE.encode (BE.sequence [ BE.unsignedInt8 version, BE.bytes (tail (Parts.encodeIndex value)) ])))
                    |> List.length
                    |> Expect.equal 0
        , fuzz3 index hash hash "other files" <|
            \value state definitions ->
                Parts.encodeIndex value
                    |> Parts.withFiles { from = { state = value.state, definitions = value.definitions }, to = { state = state, definitions = definitions } }
                    |> Maybe.andThen Parts.decodeIndex
                    |> Maybe.map shown
                    |> alike (Just (shown { value | state = state, definitions = definitions }))
        , fuzz3 index hash hash "files of another program" <|
            \value state definitions ->
                [ { state = state, definitions = value.definitions }, { state = value.state, definitions = definitions } ]
                    |> List.filter ((/=) { state = value.state, definitions = value.definitions })
                    |> List.filterMap (\from -> Parts.withFiles { from = from, to = { state = state, definitions = definitions } } (Parts.encodeIndex value))
                    |> Expect.equal []
        , test "names" <|
            \_ ->
                Expect.all
                    [ \_ -> Expect.notEqual (Parts.nameOf "Main_f_$_1") (Parts.nameOf "Main_f_$_2")
                    , \_ -> Expect.equal (Parts.nameOf "Main_f_$_1") (Parts.nameOf (String.join "_" [ "Main", "f", "$", "1" ]))
                    ]
                    ()
        ]


{-| Returns the bytes without the last `n`.
-}
cut : Int -> Bytes -> Bytes
cut n bytes =
    -- Copied, so that the bytes that were cut are not behind the end of what is returned.
    BE.encode (BE.bytes (BD.decode (BD.bytes (Bytes.width bytes - n)) bytes |> Maybe.withDefault bytes))


{-| Passes when the two are equal. Unlike `Expect.equal` it does not compare the texts of two large values when they are not.
-}
alike : a -> a -> Expect.Expectation
alike wanted found =
    if wanted == found then
        Expect.pass

    else
        Expect.fail ("wanted " ++ String.left 600 (Debug.toString wanted) ++ "\nfound  " ++ String.left 600 (Debug.toString found))


tail : Bytes -> Bytes
tail bytes =
    BD.decode (BD.unsignedInt8 |> BD.andThen (\_ -> BD.bytes (Bytes.width bytes - 1))) bytes |> Maybe.withDefault bytes



-- ====== RANDOM FILES ======


many : Fuzzer a -> Fuzzer (List a)
many =
    Fuzz.list >> Fuzz.map (List.take 4)


position : Fuzzer Int
position =
    Fuzz.oneOf [ Fuzz.intRange 0 200, Fuzz.intRange 16000 70000 ]


text : Fuzzer String
text =
    Fuzz.oneOfValues [ "", "x", "ü", "author/project:Main", String.repeat 200 "long" ]


hash : Fuzzer String
hash =
    Fuzz.oneOfValues [ "", "00000000000000000000000000000000", "ffffffffffffffffffffffffffffffff", "0123456789abcdef89abcdef01234567" ]


{-| The two lanes have 52 bits each.
-}
name : Fuzzer Parts.Name
name =
    let
        lane : Fuzzer Int
        lane =
            Fuzz.oneOfValues [ 0, 1, 4294967295, 4294967296, 4503599627370495, 1234567890123456 ]
    in
    Fuzz.pair lane lane


row : Fuzzer Row
row =
    Fuzz.map4 Row (Fuzz.intRange 0 30) (many position) (many position) (many position)


stored : Fuzzer Parts.Stored
stored =
    Fuzz.map5
        (\rows strings specs ( lambdas, vars ) blob -> { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = vars, blob = BE.encode (BE.sequence (List.map BE.unsignedInt8 blob)) })
        (many position)
        (many position)
        (many position)
        (Fuzz.pair (many position) (Fuzz.intRange 0 5))
        (many (Fuzz.intRange 0 255))


ap : Fuzzer a -> Fuzzer (a -> b) -> Fuzzer b
ap a f =
    Fuzz.map2 (<|) f a


part : Fuzzer Parts.Part
part =
    Fuzz.constant Parts.Part
        |> ap text
        |> ap hash
        |> ap position
        |> ap (many text)
        |> ap (many row)
        |> ap (many name)
        |> ap (many specRows)
        |> ap (many (Fuzz.map3 Parts.Ask text (many position) name))
        |> ap (many position)
        |> ap (many position)
        |> ap name
        |> ap (many position)
        |> ap (many position)
        |> ap (many (Fuzz.pair position position))


specRows : Fuzzer Parts.SpecRows
specRows =
    Fuzz.constant Parts.SpecRows
        |> ap text
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.map4 Parts.Offers name name name name)
        |> ap hash
        |> ap (many position)
        |> ap (many position)
        |> ap (many position)
        |> ap (many position)
        |> ap (many position)
        |> ap (many position)


index : Fuzzer Parts.Index
index =
    let
        form : Fuzzer ( Int, String )
        form =
            Fuzz.pair position text

        parts : Fuzzer (List ( Parts.PartRow, Bytes ))
        parts =
            many
                (Fuzz.pair
                    (Fuzz.constant Parts.PartRow |> ap text |> ap hash |> ap hash |> ap (many (Fuzz.pair text hash)) |> ap position |> ap (many position))
                    (Fuzz.map Parts.encodeSegment segment)
                )
    in
    Fuzz.constant
        (\state definitions readers buckets blocked homeTypes roots forms rows ->
            { state = state
            , definitions = definitions
            , readers = readers
            , buckets = buckets
            , blocked = blocked
            , homeTypes = homeTypes
            , roots = roots
            , forms = forms
            , parts = List.map Tuple.first rows
            , rows = List.map Tuple.second rows
            }
        )
        |> ap hash
        |> ap hash
        |> ap hash
        |> ap (many (Fuzz.pair text position))
        |> ap (many (Fuzz.oneOfValues [ 0, 77, 4503599627370495, 3580221230076401 ]))
        |> ap (many (Fuzz.pair text name))
        |> ap (many name)
        |> ap (Fuzz.map5 Parts.Forms (many text) (many row) (many position) (many form) (many form))
        |> ap parts


{-| An index with the rows of its parts as numbers, so that two can be compared.
-}
shown : Parts.Index -> ( ( List String, List Int, List ( String, Parts.Name ) ), ( List ( String, Int ), List Parts.Name, Parts.Forms ), ( List Parts.PartRow, List (List Int) ) )
shown value =
    ( ( [ value.state, value.definitions, value.readers ], value.blocked, value.homeTypes )
    , ( value.buckets, value.roots, value.forms )
    , ( value.parts, List.map bytesOf value.rows )
    )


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


{-| What an item says, with its blob as numbers.
-}
storedBytes : Parts.Stored -> List Int
storedBytes item =
    List.concat [ [ List.length item.rows ], item.rows, [ List.length item.strings ], item.strings, [ List.length item.specs ], item.specs, [ List.length item.lambdas ], item.lambdas, [ item.vars ], bytesOf item.blob ]


{-| The rows of a part without the blobs of their items, which `==` does not look into. The bytes of the whole say whether these are the same.
-}
withoutBlobs : Parts.Segment -> ( ( List Parts.Name, List String, List Row ), { strings : Int, rows : Int }, List ( ( String, String, List Bool ), ( List Int, Maybe Parts.Name ), ( List Int, List Int, ( List Int, List Int ) ) ) )
withoutBlobs value =
    ( ( value.names, value.strings, value.rows )
    , value.made
    , List.map
        (\spec ->
            ( ( spec.home, spec.name, [ spec.live, spec.made, spec.loops, spec.counts ] )
            , ( [ spec.arity, spec.shows ], spec.decided )
            , ( spec.refs, spec.needs, ( spec.edges, spec.holds ) )
            )
        )
        value.specs
    )


{-| The rows of a part. It has a name for each of its specializations and then some more, and the `madeAs` items need no more of the tables than there
is.
-}
segment : Fuzzer Parts.Segment
segment =
    Fuzz.map5
        (\specs others strings rows ( madeStrings, madeRows ) ->
            { names = List.map Tuple.first specs ++ others
            , strings = strings
            , rows = rows
            , made = { strings = min madeStrings (List.length strings), rows = min madeRows (List.length rows) }
            , specs = List.map Tuple.second specs
            }
        )
        (many (Fuzz.pair name specRow))
        (many name)
        (many text)
        (many row)
        (Fuzz.pair (Fuzz.intRange 0 4) (Fuzz.intRange 0 4))


specRow : Fuzzer Parts.SpecRow
specRow =
    Fuzz.constant Parts.SpecRow
        |> ap text
        |> ap text
        |> ap Fuzz.bool
        |> ap Fuzz.bool
        |> ap Fuzz.bool
        |> ap Fuzz.bool
        |> ap position
        |> ap position
        |> ap (Fuzz.maybe name)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (Fuzz.maybe stored)
        |> ap (many position)
        |> ap (many position)
        |> ap (many position)
        |> ap (many (Fuzz.oneOfValues [ 0, 77, 4503599627370495, 3580221230076401 ]))
