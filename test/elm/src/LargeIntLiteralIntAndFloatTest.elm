module LargeIntLiteralIntAndFloatTest exposing (main)

{-| A whole-number literal too large for `Int` means two things: at type `Int` its value modulo 2^64
as a signed number, and at type `Float` its exact value correctly rounded. A top-level value of type
`number` used at both types in one program must get each meaning in its own specialization.

Were the literal wrapped before its type is known, the `Float` lines would print the wrapped number,
as the `Int` lines do. The literals are 2^63, 2^64 - 1 in hexadecimal, and 2^64.

-}

-- CHECK: poly at Int: "-9223372036854775808"
-- CHECK: poly at Float: "9223372036854776000"
-- CHECK: hex at Int: "-1"
-- CHECK: hex at Float: "18446744073709552000"
-- CHECK: 2^64 at Int: "0"
-- CHECK: 2^64 at Float: "18446744073709552000"


import Html exposing (text)


{-| 2^63, one more than the largest `Int`. Its type `number` is inferred.
-}
poly =
    9223372036854775808


{-| 2^64 - 1 in hexadecimal, whose 64 bits are all ones. Its type `number` is inferred.
-}
hex =
    0xFFFFFFFFFFFFFFFF


{-| 2^64, which is 0 as an `Int`. Its type is annotated, unlike those of `poly` and `hex`.
-}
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
