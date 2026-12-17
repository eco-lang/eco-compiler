module LargeIntLiteralIntAndFloatTest exposing (main)

{-| A large integer-form literal keeps both meanings at once (plans/eco-0.3.0-elm-exp-issue-fixes.md
F3, decision D1): at type `Int` its digits modulo 2^64 as two's complement, at type `Float` its
exact value correctly rounded. A `number`-typed top-level value used at both types in one program
gets each meaning in its own specialisation (MONO_028), and so does a hex literal.

Before the fix the `Float` rows printed the wrapped Int value (-9223372036854775808, -1).
The `Int` rows are D1's wrap, unchanged.

-}

-- CHECK: poly at Int: "-9223372036854775808"
-- CHECK: poly at Float: "9223372036854776000"
-- CHECK: hex at Int: "-1"
-- CHECK: hex at Float: "18446744073709552000"
-- CHECK: 2^64 at Int: "0"
-- CHECK: 2^64 at Float: "18446744073709552000"


import Html exposing (text)


poly =
    9223372036854775808


hex =
    0xFFFFFFFFFFFFFFFF


twoTo64 : number
twoTo64 =
    18446744073709551616


main =
    let
        _ =
            Debug.log "poly at Int" (String.fromInt poly)

        _ =
            Debug.log "poly at Float" (String.fromFloat poly)

        _ =
            Debug.log "hex at Int" (String.fromInt hex)

        _ =
            Debug.log "hex at Float" (String.fromFloat hex)

        _ =
            Debug.log "2^64 at Int" (String.fromInt twoTo64)

        _ =
            Debug.log "2^64 at Float" (String.fromFloat twoTo64)
    in
    text "done"
