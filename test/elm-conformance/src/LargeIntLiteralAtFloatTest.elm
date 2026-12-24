module LargeIntLiteralAtFloatTest exposing (main)

{-| An integer-form literal (no `.`, no exponent) used at type `Float` means its exact value,
correctly rounded to the nearest Float, however large it is.

At type `Int` such a literal is its digits modulo 2^64. A compiler that read the Int value first and
converted it would make `9223372036854775808` -2^63 at `Float` too. A compiler that itself runs on
JavaScript must also accept a literal that needs more than 53 significant bits, which it cannot hold
as an Int.

Each row prints `String.fromFloat` of a literal used at `Float`:

  - annotated top-level values: 2^63, 2^64, `0xFFFFFFFFFFFFFFFF` (rounds to 2^64), 2^53 + 3 (54
    bits, rounds to even, up to 2^53 + 4) and 2^63 + 1025 (rounds up to 2^63 + 2048: a reading
    through the wrapped Int, or a truncation, gives another value);
  - top-level values that are not Floats by annotation (`number`) used as `Float`: 2^63, and
    2^53 + 3 divided by 2;
  - a literal inside an expression at `Float`, a negated one, and a `let`-bound `number` (2^65).

The wrap at type `Int` is tested natively by test/elm/src/LargeIntLiteralIntAndFloatTest.elm and not
here, since an Int beyond 2^53 prints differently in JavaScript.

-}

-- DIVERGENCE: Elm 0.19.1 reads 9223372036854775808 as -9223372036854775808 at Float too
-- CHECK: annotated 2^63: "9223372036854776000"
-- CHECK: annotated 2^64: "18446744073709552000"
-- CHECK: annotated hex all ones: "18446744073709552000"
-- CHECK: annotated 2^53+3: "9007199254740996"
-- CHECK: annotated 2^63+1025: "9223372036854778000"
-- CHECK: number 2^63 as Float: "9223372036854776000"
-- CHECK: number 2^53+3 / 2: "4503599627370498"
-- CHECK: inline 2^63 * 2: "18446744073709552000"
-- CHECK: negated 2^63+1: "-9223372036854776000"
-- CHECK: let number 2^65: "36893488147419103000"


import ConformanceHelp exposing (logAll, worker)


{-| 2^63, the first positive value whose Int reading is negative.
-}
twoTo63 : Float
twoTo63 =
    9223372036854775808


{-| 2^64, whose Int reading is 0.
-}
twoTo64 : Float
twoTo64 =
    18446744073709551616


{-| 2^64 - 1 in hexadecimal, whose Int reading is -1. The nearest Float is 2^64.
-}
hexAllOnes : Float
hexAllOnes =
    0xFFFFFFFFFFFFFFFF


{-| 2^53 + 3, halfway between two Floats. The even one is 2^53 + 4.
-}
twoTo53Plus3 : Float
twoTo53Plus3 =
    9007199254740995


{-| 2^63 + 1025, just over halfway to the next Float, 2^63 + 2048.
-}
twoTo63Plus1025 : Float
twoTo63Plus1025 =
    9223372036854776833


{-| 2^63 with no annotation, so that its type is inferred as `number`.
-}
numberTwoTo63 =
    9223372036854775808


{-| 2^53 + 3 annotated as `number`.
-}
numberTwoTo53Plus3 : number
numberTwoTo53Plus3 =
    9007199254740995


{-| Returns 2^65, from a literal bound by an unannotated `let`.
-}
letNumber : () -> Float
letNumber () =
    let
        p =
            36893488147419103232
    in
    p * 1


{-| Logs one row for each literal.
-}
report : ()
report =
    logAll
        [ ( "annotated 2^63", String.fromFloat twoTo63 )
        , ( "annotated 2^64", String.fromFloat twoTo64 )
        , ( "annotated hex all ones", String.fromFloat hexAllOnes )
        , ( "annotated 2^53+3", String.fromFloat twoTo53Plus3 )
        , ( "annotated 2^63+1025", String.fromFloat twoTo63Plus1025 )
        , ( "number 2^63 as Float", String.fromFloat numberTwoTo63 )
        , ( "number 2^53+3 / 2", String.fromFloat (numberTwoTo53Plus3 / 2) )
        , ( "inline 2^63 * 2", String.fromFloat (9223372036854775808 * 2) )
        , ( "negated 2^63+1", String.fromFloat -9223372036854775809 )
        , ( "let number 2^65", String.fromFloat (letNumber ()) )
        ]


main : Program () () ()
main =
    worker report
