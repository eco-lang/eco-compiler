module LssGapDecoderChain exposing (main)

{-| An applicative chain over a custom type wrapping a function builds a constructor value one
field at a time.

`D e a` wraps an `Int -> Result e a`. `pureD Pair` stores the two-argument constructor `Pair`, and
each `applyD` supplies one more argument, so after `applyD (dInt 7)` and then `applyD (dInt 2)`
the result is `Ok (Pair 7 2)`; `pairValue` gives 7 + 2 = 9.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. Here a constructor is stored in a container and receives its arguments one at a
time, in more than one definition.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: decoderChain: 9

import Html exposing (text)


{-| A decoder: a function from an Int to a value or an error.
-}
type D e a
    = D (Int -> Result e a)


{-| Two Ints, built by the chain one argument at a time.
-}
type Pair
    = Pair Int Int


{-| Returns a decoder that gives `a` for any input.
-}
pureD : a -> D e a
pureD a =
    D (\_ -> Ok a)


{-| Returns a decoder that applies the function from the second decoder to the value from the
first. When both fail, the error is the second decoder's.
-}
applyD : D e a -> D e (a -> b) -> D e b
applyD (D da) (D df) =
    D
        (\i ->
            case ( df i, da i ) of
                ( Ok f, Ok a ) ->
                    Ok (f a)

                ( Err e, _ ) ->
                    Err e

                ( _, Err e ) ->
                    Err e
        )


{-| Returns a decoder that gives `n` for any input.
-}
dInt : Int -> D e Int
dInt n =
    D (\_ -> Ok n)


{-| Runs a decoder on 0.
-}
runD : D e a -> Result e a
runD (D f) =
    f 0


{-| Adds the two Ints of a `Pair`.
-}
pairValue : Pair -> Int
pairValue (Pair a b) =
    a + b


main =
    let
        _ =
            Debug.log "decoderChain"
                (case runD (applyD (dInt 2) (applyD (dInt 7) (pureD Pair))) of
                    Ok p ->
                        pairValue p

                    Err () ->
                        -1
                )
    in
    text "h"
