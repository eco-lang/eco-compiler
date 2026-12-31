module Compiler.Facts.ReadersTest exposing (suite)

{-| Tests of the file that says which part asks for what (`Compiler.Facts.Readers`): what is read is what was written, and bytes that were cut short are not
read.
-}

import Bytes
import Bytes.Decode as BD
import Compiler.Facts.Parts as Parts
import Compiler.Facts.Readers as Readers
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test, describe, fuzz)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Readers"
        [ fuzz readers "reads back" <|
            \value -> Readers.decode (Readers.encode value) |> Expect.equal (Just value)
        , fuzz readers "cut short" <|
            \value ->
                let
                    bytes : Bytes.Bytes
                    bytes =
                        Readers.encode value
                in
                BD.decode (BD.bytes (Bytes.width bytes - 1)) bytes |> Maybe.andThen Readers.decode |> Expect.equal Nothing
        ]


readers : Fuzzer Readers.Readers
readers =
    let
        name : Fuzzer Parts.Name
        name =
            Fuzz.pair (Fuzz.oneOfValues [ 0, 4294967296, 4503599627370495 ]) (Fuzz.oneOfValues [ 1, 1234567890123456 ])

        numbers : Fuzzer (List Int)
        numbers =
            Fuzz.list (Fuzz.oneOf [ Fuzz.intRange 0 200, Fuzz.intRange 16000 70000 ])
    in
    Fuzz.map5 (\types layouts origins members ( fits, erased, parts ) -> { types = types, layouts = layouts, origins = origins, members = members, fits = fits, erased = erased, parts = parts })
        (Fuzz.list (Fuzz.pair name name))
        (Fuzz.list (Fuzz.pair name name))
        (Fuzz.list (Fuzz.oneOfValues [ "", "global author project Main ü 2" ]))
        (Fuzz.list (Fuzz.pair (Fuzz.oneOfValues [ 0, 77, 4503599627370495 ]) (Fuzz.intRange 0 300)))
        (Fuzz.triple (Fuzz.list (Fuzz.pair (Fuzz.intRange 0 300) name))
            (Fuzz.list (Fuzz.pair name (Fuzz.maybe name)))
            (Fuzz.list (Fuzz.map5 (\types layouts members ( fits, early ) ( late, lost ) -> { types = types, layouts = layouts, members = members, fits = fits, early = early, late = late, lost = lost }) numbers numbers numbers (Fuzz.pair numbers numbers) (Fuzz.pair numbers (Fuzz.intRange 0 3))))
        )
