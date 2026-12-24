module NullConsOrderTest exposing (main)

{-| `Order` values returned by `compare` are the same as the constructors
`LT`, `EQ` and `GT` written in source: they are equal to them under `==` and
are matched by them in a `case`.

The tests compare `Int`s, `String`s, `Float`s and tuples with `compare`, and
sort `[ 3, 1, 2 ]` with `List.sortWith compare`.


## eco

A constructor without fields, such as `LT`, is represented by a constant word and not by a heap
object. `Order` values are made both by compiled code and by the runtime's `compare`
(`elm-kernel/src/core/Utils.cpp`), so equality and `case` work only if the two use the same words.
The sort is meant to check `Order` values that a comparison function returns to a sort.

-}

-- CHECK: intLt: True
-- CHECK: intEq: True
-- CHECK: intGt: True
-- CHECK: strCmp: "lt"
-- CHECK: floatCmp: "gt"
-- CHECK: listSort: [1,2,3]
-- CHECK: orderCase: "eq"

import Html exposing (text)


{-| Names an `Order` by matching it in a `case`.
-}
showOrder : Order -> String
showOrder o =
    case o of
        LT ->
            "lt"

        EQ ->
            "eq"

        GT ->
            "gt"


main =
    let
        -- `compare` results tested against `Order` constructors with `==`.
        _ =
            Debug.log "intLt" (compare 1 2 == LT)

        _ =
            Debug.log "intEq" (compare 5 5 == EQ)

        _ =
            Debug.log "intGt" (compare 9 2 == GT)

        -- `compare` results matched by `case`.
        _ =
            Debug.log "strCmp" (showOrder (compare "apple" "banana"))

        _ =
            Debug.log "floatCmp" (showOrder (compare 2.5 1.5))

        _ =
            Debug.log "listSort"
                (List.sortWith compare [ 3, 1, 2 ])

        _ =
            Debug.log "orderCase" (showOrder (compare ( 1, "a" ) ( 1, "a" )))
    in
    text "done"
