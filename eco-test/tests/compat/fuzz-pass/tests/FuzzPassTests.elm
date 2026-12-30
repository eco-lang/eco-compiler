module FuzzPassTests exposing (suite)

{-| Fuzz tests over many of the fuzzers in `Fuzz`, each true for every input, so that they pass
whatever the seed and on every backend. Native and JVM workers draw other inputs than JavaScript for
the same seed.

Among the fuzzers with no test here: `uniformInt`, `weightedBool`, `shuffledList`, `filterMap`,
`sequence` and `lazy`.

-}

import Array
import Compat
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test, describe, fuzz, fuzz2, fuzz3)


{-| The values that the `oneOfValues` test draws from.
-}
type Colour
    = Red
    | Green
    | Blue


{-| A fuzzer that draws any of the three colours.
-}
colour : Fuzzer Colour
colour =
    Fuzz.oneOfValues [ Red, Green, Blue ]


{-| Passing tests named after the function they use. The last is named for logging nothing instead,
which neither it nor `compare.py` checks.
-}
suite : Test
suite =
    describe "FuzzPass"
        [ fuzz Fuzz.int "int" (\n -> Expect.equal (Compat.double n) (n + n))
        , fuzz (Fuzz.intRange -50 50) "intRange" (\n -> Expect.all [ Expect.atLeast -50, Expect.atMost 50 ] n)
        , fuzz (Fuzz.intAtLeast 3) "intAtLeast" (Expect.atLeast 3)
        , fuzz (Fuzz.intAtMost 3) "intAtMost" (Expect.atMost 3)
        , fuzz Fuzz.niceFloat "niceFloat" (\f -> Expect.within (Expect.Absolute 0) f f)
        , fuzz (Fuzz.floatRange 0 1) "floatRange" (\f -> Expect.all [ Expect.atLeast 0, Expect.atMost 1 ] f)
        , fuzz Fuzz.percentage "percentage" (\f -> Expect.all [ Expect.atLeast 0, Expect.atMost 1 ] f)
        , fuzz Fuzz.string "string" (\s -> Expect.equal s (String.reverse (String.reverse s)))
        , fuzz Fuzz.asciiString "asciiString" (\s -> Expect.equal (String.length s) (List.length (String.toList s)))
        , fuzz (Fuzz.stringOfLength 4) "stringOfLength" (\s -> Expect.equal 4 (List.length (String.toList s)))
        , fuzz Fuzz.char "char" (\c -> Expect.equal c (Char.fromCode (Char.toCode c)))
        , fuzz Fuzz.bool "bool" (\b -> Expect.equal b (not (not b)))
        , fuzz Fuzz.unit "unit" (\u -> Expect.equal () u)
        , fuzz Fuzz.order "order" (\o -> Expect.notEqual (Just o) Nothing)
        , fuzz (Fuzz.maybe Fuzz.int) "maybe" (\m -> Expect.equal m (Maybe.map identity m))
        , fuzz (Fuzz.result Fuzz.string Fuzz.int) "result" (\r -> Expect.equal r (Result.map identity r))
        , fuzz (Fuzz.list Fuzz.int) "list" (\xs -> Expect.equal (List.length xs) (List.length (List.reverse xs)))
        , fuzz (Fuzz.listOfLength 3 Fuzz.bool) "listOfLength" (\xs -> Expect.equal 3 (List.length xs))
        , fuzz (Fuzz.array Fuzz.int) "array" (\a -> Expect.equal (Array.toList a) (Array.toList (Array.fromList (Array.toList a))))
        , fuzz (Fuzz.pair Fuzz.int Fuzz.int) "pair" (\( a, b ) -> Expect.equal (a + b) (b + a))
        , fuzz (Fuzz.triple Fuzz.int Fuzz.int Fuzz.int) "triple" (\( a, b, c ) -> Expect.equal (a + b + c) (c + b + a))
        , fuzz colour "oneOfValues" (\c -> Expect.equal True (List.member c [ Red, Green, Blue ]))
        , fuzz (Fuzz.oneOf [ Fuzz.constant 1, Fuzz.intRange 2 3 ]) "oneOf" (\n -> Expect.all [ Expect.atLeast 1, Expect.atMost 3 ] n)
        , fuzz (Fuzz.frequency [ ( 1, Fuzz.constant "a" ), ( 3, Fuzz.constant "b" ) ]) "frequency" (\s -> Expect.equal True (s == "a" || s == "b"))
        , fuzz (Fuzz.map Compat.double Fuzz.int) "map" (\n -> Expect.equal 0 (modBy 2 n))
        , fuzz (Fuzz.andThen (\n -> Fuzz.listOfLength n Fuzz.unit) (Fuzz.intRange 0 5)) "andThen" (\xs -> Expect.atMost 5 (List.length xs))
        , fuzz (Fuzz.filter (\n -> n /= 0) (Fuzz.intRange -5 5)) "filter" (Expect.notEqual 0)
        , fuzz2 Fuzz.int Fuzz.int "fuzz2" (\a b -> Expect.equal (max a b) (max b a))
        , fuzz3 Fuzz.int Fuzz.int Fuzz.int "fuzz3" (\a b c -> Expect.equal (a + (b + c)) ((a + b) + c))
        , fuzz (Fuzz.intRange 0 10) "a passing fuzz test logs nothing" (\n -> Expect.atLeast 0 n)
        ]
