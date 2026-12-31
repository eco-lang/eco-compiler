module Compiler.Facts.PartsTest exposing (suite)

{-| Tests of the files that hold the facts for the next build (`Compiler.Facts.Parts`).

What the tests establish, with random contents:

  - "part reads back", "index reads back": what is read is what was written.
  - "cut short": a part or an index that lacks its last bytes is not read.
  - "other version": a file of another format is not read.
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
            \value -> Parts.decodeIndex (Parts.encodeIndex value) |> Expect.equal (Just value)
        , fuzz part "cut short" <|
            \value ->
                [ cut 1 (Parts.encodePart value), cut 9 (Parts.encodePart value) ]
                    |> List.filterMap Parts.decodePart
                    |> Expect.equal []
        , fuzz index "index cut short" <|
            \value ->
                [ cut 1 (Parts.encodeIndex value), cut 5 (Parts.encodeIndex value) ]
                    |> List.filterMap Parts.decodeIndex
                    |> Expect.equal []
        , fuzz index "other version" <|
            \value ->
                BE.encode (BE.sequence [ BE.unsignedInt8 (Parts.formatVersion + 1), BE.bytes (tail (Parts.encodeIndex value)) ])
                    |> Parts.decodeIndex
                    |> Expect.equal Nothing
        , fuzz3 index hash hash "other files" <|
            \value state definitions ->
                Parts.encodeIndex value
                    |> Parts.withFiles { from = { state = value.state, definitions = value.definitions }, to = { state = state, definitions = definitions } }
                    |> Maybe.andThen Parts.decodeIndex
                    |> Expect.equal (Just { value | state = state, definitions = definitions })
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
    BD.decode (BD.bytes (Bytes.width bytes - n)) bytes |> Maybe.withDefault bytes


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
    in
    Fuzz.constant Parts.Index
        |> ap hash
        |> ap hash
        |> ap (many text)
        |> ap (many row)
        |> ap (many name)
        |> ap (many (Fuzz.constant Parts.PartRow |> ap text |> ap hash |> ap hash |> ap (many (Fuzz.pair text hash)) |> ap position |> ap (many position)))
        |> ap (many (Fuzz.pair text position))
        |> ap (many specRow)
        |> ap (many (Fuzz.oneOfValues [ 0, 77, 4503599627370495, 3580221230076401 ]))
        |> ap (many (Fuzz.pair text name))
        |> ap (many position)
        |> ap hash
        |> ap (many position)
        |> ap (many form)
        |> ap (many form)


specRow : Fuzzer Parts.SpecRow
specRow =
    Fuzz.constant Parts.SpecRow
        |> ap position
        |> ap position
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
        |> ap (many position)
