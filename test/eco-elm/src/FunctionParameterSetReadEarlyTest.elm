module FunctionParameterSetReadEarlyTest exposing (main)

{-| A lambda that stands in a tuple between the two functions it is called with calls the right one
each time.

`x`, `y` and the parameter of `g` have one type, so they share one lambda set, which is the
monomorphizer's record of the functions a value can be. The parts of the tuple are translated in
order, so when the lambda in the middle is translated the set holds `inc` but not yet `dec`. Its
parameter must therefore be read as unknown. Read as `inc` alone, `f 10` would be a direct call of
`inc`, and the second result would be 11 instead of 9.

Lambda literals that are themselves arguments of a call are translated after the other arguments,
which avoids the problem there. That does not reach a lambda wrapped in something else, such as the
`case` here, or in a data literal.

-}

-- CHECK: wrapped: [11,9]

import Html exposing (text)


{-| Returns `x + 1`.
-}
inc x =
    x + 1


{-| Returns `x - 1`.
-}
dec x =
    x - 1


{-| Returns the results of calling the middle part of a tuple with `inc` and with `dec`. For `k` of
1 that part applies its argument to 10.
-}
wrapped k =
    (\( x, g, y ) -> [ g x, g y ])
        ( inc
        , case k of
            1 ->
                \f -> f 10

            _ ->
                \f -> f 11
        , dec
        )


main =
    let
        _ =
            Debug.log "wrapped" (wrapped 1)
    in
    text "done"
