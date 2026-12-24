module EraseWrapperFloatTest exposing (main)

{-| A wrapper around a `Float`, `type Q = Q Float`, gives the same results however
`Compiler.MonoOpt.EraseWrappers` represents it. The pass can hold a `Q` as a raw
Float, or leave it a heap value when another view of the type in the program
conflicts with that. A place that took one for the other would read a wrong
number.

The program puts a `Q` inside a list, a `Dict` value, a record field, a closure
capture, a `Maybe` and a tuple, passes it through `List.foldl` and a polymorphic
helper, and prints it inside a list and a record.

-}

-- CHECK: sum: 6.5
-- CHECK: dict: 2.5
-- CHECK: rec: 1.25
-- CHECK: closure: 4.5
-- CHECK: maybe: 0.5
-- CHECK: tuple: 3
-- CHECK: poly: 2
-- CHECK: show: [Q 1.5,Q 2.5]
-- CHECK: showRec: { q = Q 1.25 }

import Dict
import Html exposing (text)


{-| The wrapper under test.
-}
type Q
    = Q Float


{-| Returns the sum of two values, unwrapping both and wrapping the result.
-}
addQ : Q -> Q -> Q
addQ (Q a) (Q b) =
    Q (a + b)


{-| Returns the Float in a value.
-}
val : Q -> Float
val (Q x) =
    x


{-| Returns the length of a list. It is the polymorphic helper.
-}
lengthOf : List a -> Int
lengthOf xs =
    List.length xs


main =
    let
        qs =
            List.map Q [ 1.5, 2.5, 2.5 ]

        _ =
            Debug.log "sum" (val (List.foldl addQ (Q 0) qs))

        d =
            Dict.fromList [ ( "a", Q 2.5 ) ]

        _ =
            Debug.log "dict" (Dict.get "a" d |> Maybe.map val |> Maybe.withDefault 0)

        r =
            { q = Q 1.25 }

        _ =
            Debug.log "rec" (val r.q)

        f =
            \(Q x) -> addQ (Q x) r.q

        _ =
            Debug.log "closure" (val (f (Q 3.25)))

        _ =
            Debug.log "maybe" (Maybe.map val (Just (Q 0.5)) |> Maybe.withDefault 0)

        ( Q t1, Q t2 ) =
            ( Q 1, Q 2 )

        _ =
            Debug.log "tuple" (t1 + t2)

        _ =
            Debug.log "poly" (lengthOf [ Q 1, Q 2 ])

        _ =
            Debug.log "show" (List.take 2 qs)

        _ =
            Debug.log "showRec" r
    in
    text "done"
