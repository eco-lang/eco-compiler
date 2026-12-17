module LargeIntLiteralAtFloatTest exposing (main)

{-| An integer-form literal (no `.`, no exponent) used at type `Float` means its exact value,
correctly rounded to the nearest Float, however large it is
(plans/eco-0.3.0-elm-exp-issue-fixes.md F3; `design_docs/elm-divergence.md` 1). Before the fix
every backend took the literal's Int value first, its digits modulo 2^64, so
`9223372036854775808` was -2^63 at `Float` too, natively, on the JVM and in eco's JS output; and
the JavaScript-hosted compiler rejected a literal needing more than 53 significant bits outright
(`NumberInexactOnHost`).

Each row prints `String.fromFloat` of a literal used at `Float`:

  - annotated top-level values: 2^63, 2^64, `0xFFFFFFFFFFFFFFFF` (rounds to 2^64),
    2^53 + 3 (54 bits, rounds to even, up to 2^53 + 4) and 2^63 + 1025 (rounds up to
    2^63 + 2048: a reading through the wrapped Int, or a truncation, gives another value);
  - unannotated (`number`) top-level values used as `Float`: 2^63, and 2^53 + 3 divided by 2;
  - a literal inside an expression at `Float`, a negated one, and a `let`-bound `number` (2^65).

At type `Int` such a literal still wraps modulo 2^64 (decision D1; pinned natively by
`test/elm/src/LargeIntLiteralIntAndFloatTest.elm`, not here, since an Int beyond 2^53 prints
differently in JavaScript).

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


twoTo63 : Float
twoTo63 =
    9223372036854775808


twoTo64 : Float
twoTo64 =
    18446744073709551616


hexAllOnes : Float
hexAllOnes =
    0xFFFFFFFFFFFFFFFF


twoTo53Plus3 : Float
twoTo53Plus3 =
    9007199254740995


twoTo63Plus1025 : Float
twoTo63Plus1025 =
    9223372036854776833


numberTwoTo63 =
    9223372036854775808


numberTwoTo53Plus3 : number
numberTwoTo53Plus3 =
    9007199254740995


letNumber : () -> Float
letNumber () =
    let
        p =
            36893488147419103232
    in
    p * 1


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
