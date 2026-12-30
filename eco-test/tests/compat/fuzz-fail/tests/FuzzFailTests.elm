module FuzzFailTests exposing (suite)

{-| Five properties false for every input, beside one that is true. The shrunk counterexample of
each false one is the fuzzer's simplest value, so that neither the outcome nor the counterexample
depends on the seed or on the inputs drawn. Native and JVM workers draw other inputs than JavaScript
for the same seed. `compare.py` compares the outcomes only, not the counterexamples.
-}

import Compat
import Expect
import Fuzz
import Test exposing (Test, describe, fuzz, fuzz2)


{-| Five fuzz tests that fail, and one that passes beside them.
-}
suite : Test
suite =
    describe "FuzzFail"
        [ fuzz (Fuzz.intRange 1 1000) "an int is negative" (\n -> Expect.lessThan 0 n)
        , fuzz Fuzz.string "a string is longer than itself" (\s -> Expect.greaterThan (String.length s) (String.length s))
        , fuzz (Fuzz.list Fuzz.int) "a list has a negative length" (\xs -> Expect.lessThan 0 (List.length xs))
        , fuzz2 (Fuzz.intRange 0 100) (Fuzz.intRange 0 100) "a sum is negative" (\a b -> Expect.lessThan 0 (a + b))
        , fuzz (Fuzz.intRange 0 20) "doubling changes nothing, with a message" (\n -> Compat.double n |> Expect.equal (n - 1) |> Expect.onFail "doubled wrongly")
        , fuzz Fuzz.int "passes beside them" (\n -> Expect.equal n n)
        ]
