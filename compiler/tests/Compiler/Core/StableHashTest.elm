module Compiler.Core.StableHashTest exposing (suite)

{-| Tests that `Compiler.Core.StableHash` gives the numbers it is pinned to.

Names the compiler writes into its output are built from this hash, and every
host that runs the compiler must write the same names, so the numbers must not
change by accident. The tests cover the first lane (`State`): two
multiplicative hashes modulo 67108859 and 67108837, with multipliers 16777619
and 40503 and a U+0001 separator after each string, packed as `a * 2^26 + b`.
The expected values were computed outside Elm, by a direct transcription of that
definition, so they are not the module's own output copied back.

What the tests establish:

  - "init", "empty string", "one character", "integer": pinned values of
    `finish` after hashing nothing, `""`, `"a"`, and `int 42` (which is the
    same as `string "42"`).
  - "astral characters": the pinned value of a string with a character outside
    the Basic Multilingual Plane, which is hashed by code point.
  - "separator": hashing `"ab"` then `"c"` differs from `"a"` then `"bc"`, and
    `strings` gives the same as successive `string` calls.
  - "range": five hashes are in [0, 2^52).

Among what is not tested: the second lane (`Lane2`) and `Wide`, and that two
hosts agree, since a run of these tests uses one host. The compiler's bootstrap,
which compares the output of successive builds of the compiler, is meant to show
that.

-}

import Compiler.Core.StableHash as StableHash
import Expect
import Test exposing (Test, describe, test)


{-| The tests of the pinned numbers.
-}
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


{-| Returns the hash of the strings `ss`, hashed in order from `init`.
-}
hashOf : List String -> Int
hashOf ss =
    StableHash.finish (StableHash.strings ss StableHash.init)
