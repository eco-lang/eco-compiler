module FunctionParameterSetReadEarlyTest exposing (main)

{-| A lambda inside a tuple between the two functions it is called with.

`x`, `y` and the parameter of `g` have one type, so their arrows share one lambda set. The parts of
the tuple are translated in order, and a lambda's parameter types are read when the lambda is
translated. The set then held `inc` only, so `f 10` was compiled as a direct call of `inc`, and the
second result was 11. A lambda's parameters are now read as unknown (LSS\_046).

A call's lambda arguments are translated after the other arguments for this reason (LSS\_043), but
not a lambda wrapped in something else, here a `case`, or in a data literal. Found 2026-12-23; see
plans/incremental-front-end-05-skip-global-phase.md, "Parameter-set fix as landed".

-}

-- CHECK: wrapped: [11,9]

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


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
