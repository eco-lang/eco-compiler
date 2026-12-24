module TestFuzzSmokeTest exposing (main)

{-| Fuzz tests of elm-explorations/test run through `Test.Runner`: inputs are generated, and those
that fail are shrunk.

The fuzzers cover Int, Float, String, Char, List, Array, `Maybe`, `Result`, pairs, a custom type,
ranges, `oneOf`, `oneOfValues`, `frequency` and `andThen`.

The generated inputs differ between backends, because eco's `Bitwise` works on 64 bits natively
and on the JVM. So only the outcome of each test is printed, and the properties are chosen so that
the outcome is meant to be the same on each backend. A test whose name ends in `fails` is meant to
fail.

-}

-- CHECK: fuzz / int identity: ["pass"]
-- CHECK: fuzz / int fails: ["fail"]
-- CHECK: fuzz / int range: ["pass"]
-- CHECK: fuzz / int at least: ["pass"]
-- CHECK: fuzz / nice float: ["pass"]
-- CHECK: fuzz / float fails: ["fail"]
-- CHECK: fuzz / float range: ["pass"]
-- CHECK: fuzz / string reverse: ["pass"]
-- CHECK: fuzz / ascii fails: ["fail"]
-- CHECK: fuzz / char: ["pass"]
-- CHECK: fuzz / list sort: ["pass"]
-- CHECK: fuzz / list length: ["pass"]
-- CHECK: fuzz / list fails: ["fail"]
-- CHECK: fuzz / array: ["pass"]
-- CHECK: fuzz / maybe: ["pass"]
-- CHECK: fuzz / result: ["pass"]
-- CHECK: fuzz / add commutes: ["pass"]
-- CHECK: fuzz / sub fails: ["fail"]
-- CHECK: fuzz / pair: ["pass"]
-- CHECK: fuzz / custom type: ["pass"]
-- CHECK: fuzz / frequency: ["pass"]
-- CHECK: fuzz / andThen: ["pass"]
-- CHECK: fuzz / oneOfValues: ["pass"]

import Array
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test, describe, fuzz, fuzz2, fuzz3)
import TestRunnerHelp


{-| A custom type to fuzz, with and without a payload.
-}
type Color
    = Red
    | Green
    | Blue Int


{-| A fuzzer for `Color`, whose `Blue` payload is from 0 to 255 and so is never the -1 that the
`custom type` test compares with.
-}
color : Fuzzer Color
color =
    Fuzz.oneOf [ Fuzz.constant Red, Fuzz.constant Green, Fuzz.map Blue (Fuzz.intRange 0 255) ]


{-| The fuzz tests, one per fuzzer or combinator, and some that are meant to fail.
-}
suite : Test
suite =
    describe "fuzz"
        [ fuzz Fuzz.int "int identity" (\n -> Expect.equal (n + 0) n)
        , fuzz Fuzz.int "int fails" (\n -> Expect.notEqual n n)
        , fuzz (Fuzz.intRange -10 10) "int range" (\n -> Expect.atMost 10 (abs n))
        , fuzz (Fuzz.intAtLeast 5) "int at least" (\n -> Expect.atLeast 5 n)
        , fuzz Fuzz.niceFloat "nice float" (\f -> Expect.within (Expect.Absolute 0) f (f * 1))
        , fuzz Fuzz.float "float fails" (\f -> Expect.greaterThan f f)
        , fuzz (Fuzz.floatRange 0 1) "float range" (\f -> Expect.all [ Expect.atLeast 0, Expect.atMost 1 ] f)
        , fuzz Fuzz.string "string reverse" (\s -> Expect.equal s (String.reverse (String.reverse s)))
        , fuzz Fuzz.asciiString "ascii fails" (\s -> Expect.lessThan 0 (String.length s))
        , fuzz Fuzz.char "char" (\c -> Expect.equal c (Char.fromCode (Char.toCode c)))
        , fuzz (Fuzz.list Fuzz.int) "list sort" (\xs -> Expect.equal (List.length xs) (List.length (List.sort xs)))
        , fuzz (Fuzz.listOfLengthBetween 2 5 Fuzz.int) "list length" (\xs -> Expect.all [ Expect.atLeast 2, Expect.atMost 5 ] (List.length xs))
        , fuzz (Fuzz.list Fuzz.int) "list fails" (\xs -> Expect.lessThan 0 (List.length xs))
        , fuzz (Fuzz.array Fuzz.bool) "array" (\a -> Expect.equal (Array.length a) (List.length (Array.toList a)))
        , fuzz (Fuzz.maybe Fuzz.int) "maybe" (\m -> Expect.equal m (Maybe.map identity m))
        , fuzz (Fuzz.result Fuzz.string Fuzz.int) "result" (\r -> Expect.equal r (Result.map identity r))
        , fuzz2 Fuzz.int Fuzz.int "add commutes" (\a b -> Expect.equal (a + b) (b + a))
        , fuzz3 Fuzz.int Fuzz.int Fuzz.int "sub fails" (\a b c -> Expect.equal (a - b - c) (a - (b - c)) |> Expect.onFail "sub")
        , fuzz (Fuzz.pair Fuzz.int Fuzz.string) "pair" (\( n, s ) -> Expect.equal ( n, s ) ( n, s ))
        , fuzz color "custom type" (\c -> Expect.notEqual (Blue -1) c)
        , fuzz (Fuzz.frequency [ ( 1, Fuzz.constant 0 ), ( 3, Fuzz.intRange 1 9 ) ]) "frequency" (\n -> Expect.atMost 9 n)
        , fuzz (Fuzz.intRange 1 5 |> Fuzz.andThen (\n -> Fuzz.listOfLength n Fuzz.int)) "andThen" (\xs -> Expect.atMost 5 (List.length xs))
        , fuzz (Fuzz.oneOfValues [ 1, 2, 3 ]) "oneOfValues" (\n -> Expect.atMost 3 n)
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report True suite)
