module Compiler.Core.StableHashTest exposing (suite)

{-| Tests that `Compiler.Core.StableHash` gives the numbers it is pinned to.

The stable emitted names of NAME\_001 are built from this hash, and the JS and
native builds of the compiler must emit the same names, so the numbers must not
change by accident. The expected values were computed outside Elm, by a direct
transcription of the hash (two multiplicative hashes modulo 67108859 and
67108837, multipliers 16777619 and 40503, a U+0001 separator after each
string, packed as `a * 2^26 + b`). These tests run on the JS host only; that the
native host gives the same numbers is checked by the bootstrap fixed point.

What the tests establish:

  - "init", "empty string", "one character", "integer": pinned values of
    `finish` after hashing nothing, `""`, `"a"`, and `int 42` (which is the
    same as `string "42"`).
  - "astral characters": a non-ASCII string with a character outside the
    Basic Multilingual Plane is hashed by code point.
  - "separator": hashing `"ab"` then `"c"` differs from `"a"` then `"bc"`, and
    `strings` gives the same as successive `string` calls.
  - "range": every pinned value is in [0, 2^52).

-}

import Compiler.Core.StableHash as StableHash
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.Core.StableHash"
        [ test "init" <|
            \_ -> StableHash.finish StableHash.init |> Expect.equal 67108871
        , test "empty string" <|
            \_ -> hashOf [ "" ] |> Expect.equal 1125927019107202
        , test "one character" <|
            \_ -> hashOf [ "a" ] |> Expect.equal 295073324700568
        , test "integer" <|
            \_ ->
                ( StableHash.finish (StableHash.int 42 StableHash.init), hashOf [ "42" ] )
                    |> Expect.equal ( 3667953269088121, 3667953269088121 )
        , test "astral characters" <|
            \_ -> hashOf [ "\u{03BB}\u{1F600}" ] |> Expect.equal 4389615659195722
        , test "separator" <|
            \_ ->
                ( hashOf [ "ab", "c" ]
                , hashOf [ "a", "bc" ]
                , StableHash.finish (StableHash.string "c" (StableHash.string "ab" StableHash.init))
                )
                    |> Expect.equal ( 1329642392047382, 1820911646754897, 1329642392047382 )
        , test "range" <|
            \_ ->
                [ hashOf [ "" ], hashOf [ "a" ], hashOf [ "ab", "c" ], hashOf [ "\u{03BB}\u{1F600}" ], hashOf [ "Basics.add" ] ]
                    |> List.all (\h -> h >= 0 && h < 4503599627370496)
                    |> Expect.equal True
        ]


hashOf : List String -> Int
hashOf ss =
    StableHash.finish (StableHash.strings ss StableHash.init)
