module FuzzFailTests exposing (suite)

{-| Properties false for every input, whose shrunk counterexample is the fuzzer's simplest value, so that the status
and the minimum do not depend on the seed or on the backend's inputs (ruling M2).
-}

import Compat
import Expect
import Fuzz
import Test exposing (Test, describe, fuzz, fuzz2)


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
