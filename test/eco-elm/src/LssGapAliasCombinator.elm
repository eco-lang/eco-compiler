module LssGapAliasCombinator exposing (main)

{-| Combinators over a function-typed type alias work when the callback passed to `andThenP`
returns its function in three different ways.

`P a` is an alias for `Int -> ( a, Int )`, so a callback of type `a -> P b` returns a function.
The three definitions summed in `main` differ only in how that function is produced:

  - `viaCall`: the callback calls another combinator, `\x -> pureP (x + 1)`, giving 1 + 1 = 2
  - `viaLambda`: the callback returns a lambda literal, `\x -> \i -> ( x + 2, i )`, giving
    2 + 2 = 4
  - `viaLocal`: the callback is a let-bound function returning a let-bound `P` value, giving
    3 + 3 = 6

The total printed is 12.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. Here the function to track is the result of a callback.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: aliasCombinator: 12

import Html exposing (text)


{-| A step that turns a counter into a value and the next counter.
-}
type alias P a =
    Int -> ( a, Int )


{-| Returns a step that gives `a` and leaves the counter unchanged.
-}
pureP : a -> P a
pureP a =
    \i -> ( a, i )


{-| Returns a step that runs `p` and then the step `f` makes from its value.
-}
andThenP : (a -> P b) -> P a -> P b
andThenP f p =
    \i ->
        let
            ( a, i2 ) =
                p i
        in
        f a i2


{-| Runs a step from counter 0 and returns its value.
-}
runP : P a -> a
runP p =
    Tuple.first (p 0)


{-| The value when the callback returns the result of a call.
-}
viaCall : Int
viaCall =
    runP (andThenP (\x -> pureP (x + 1)) (pureP 1))


{-| The value when the callback returns a lambda literal.
-}
viaLambda : Int
viaLambda =
    runP (andThenP (\x -> \i -> ( x + 2, i )) (pureP 2))


{-| The value when the callback returns a let-bound step.
-}
viaLocal : Int
viaLocal =
    let
        mk x =
            let
                inner =
                    pureP (x + 3)
            in
            inner
    in
    runP (andThenP mk (pureP 3))


main =
    let
        _ =
            Debug.log "aliasCombinator" (viaCall + viaLambda + viaLocal)
    in
    text "h"
