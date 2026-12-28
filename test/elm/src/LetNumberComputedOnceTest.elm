module LetNumberComputedOnceTest exposing (main)

{-| A local value made of integer literals is computed once when all its uses need it at one type.

`Debug.log` around each value shows how often it is computed. The type of each value is open where
it is defined, and its uses make it a `Float`: a constructor, a pair, a list and a record that is read
in a pattern are each used by one `case`, and `twice` is used by two. The CHECK-NEXT lines leave no
room for a value that is logged again.

Two cases are not in this test, since the value is computed twice in them, which differs from Elm: a
value used as an `Int` and as a `Float`, and one whose parts are read by separate uses, as in
`half r.x + half r.y`, where each use fixes the type of its own part only.

-}

-- CHECK: twice: (7,8)
-- CHECK-NEXT: tuple: (3,4)
-- CHECK-NEXT: record: { p = 5, q = 6 }
-- CHECK-NEXT: list: [1,2]
-- CHECK-NEXT: built: Pair 30 40
-- CHECK-NEXT: fromBuilt: 145
-- CHECK-NEXT: fromTuple: 15
-- CHECK-NEXT: fromList: 3
-- CHECK-NEXT: fromRecord: 23
-- CHECK-NEXT: fromTwice: 36

import Html exposing (text)


type NumBox number
    = Lone number
    | Pair number number


main =
    let
        built =
            Debug.log "built" (Pair 30 40)

        fromBuilt =
            case built of
                Lone n ->
                    round (n * 1.5)

                Pair a b ->
                    round (a * 1.5 + b * 2.5)

        _ =
            Debug.log "fromBuilt" fromBuilt

        tuple =
            Debug.log "tuple" ( 3, 4 )

        fromTuple =
            case tuple of
                ( a, b ) ->
                    round (a * 1.5 + b * 2.5)

        _ =
            Debug.log "fromTuple" fromTuple

        list =
            Debug.log "list" [ 1, 2 ]

        fromList =
            case list of
                x :: _ ->
                    round (x * 2.5)

                [] ->
                    0

        _ =
            Debug.log "fromList" fromList

        record =
            Debug.log "record" { p = 5, q = 6 }

        fromRecord =
            case record of
                { p, q } ->
                    round (p * 1.5 + q * 2.5)

        _ =
            Debug.log "fromRecord" fromRecord

        twice =
            Debug.log "twice" ( 7, 8 )

        fromTwice =
            case twice of
                ( a, b ) ->
                    case twice of
                        ( c, d ) ->
                            round (a * 1.5 + b * 2.5 + c * 0.5 + d * 0.25)

        _ =
            Debug.log "fromTwice" fromTwice
    in
    text "done"
