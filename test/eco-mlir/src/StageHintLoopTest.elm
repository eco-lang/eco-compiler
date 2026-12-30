module StageHintLoopTest exposing (main)

{-| A loop applies a callback to its state and then applies the result to the input, the shape of
`loopHelp` in elm/parser's `Parser.Advanced`. The callback is `step` applied to a value that
is a String in one half of the rounds and an Int in the other. The CHECK lines give the result of
each round and their total.

## eco

`P` only wraps a function and is erased, so `callback s` and `f input` are two generic applies in a
row. Fused into one apply of two arguments they would over-apply a closure that takes one, which the
guarded fast path for a saturated call cannot take. The callback is always `step`, but its type
`Int -> P` does not say which type the bound argument has, so which version of `step` it is stays
unknown and the call is generic. Every version takes one more argument, so the front end can write
`_stage_hint = 1` on the first apply, and the pass EcoPAPSimplify does not fuse past a hint. The CHECK-MLIR line checks that the front end writes such a hint. What the pass
does with it is tested by `test/codegen/pap_extend_stage_hint_fusion.mlir`.

-}

-- CHECK-MODE: optimized
-- CHECK-MLIR: _stage_hint = 1
-- CHECK: round0: 10
-- CHECK-NEXT: round1: 12
-- CHECK-NEXT: round2: 28
-- CHECK-NEXT: round3: 30
-- CHECK-NEXT: total: 80

import Html exposing (text)


{-| A wrapped function, standing for a parser. `callback s` returns one.
-}
type P
    = P (Int -> Step)


{-| What one application to the input gives: a new state to go on with, or the final result.
-}
type Step
    = Loop Int
    | Done Int


{-| The callback, once it has `x`. `c` is computed before the inner function is made.
-}
step : a -> Int -> P
step x s =
    let
        c =
            List.length [ x, x ] + s
    in
    P
        (\i ->
            if i <= 0 then
                Done (c * 2)

            else
                Loop (s + i)
        )


{-| Applies `callback` to the state and the result to `input`, counting `input` down, until `Done`.
-}
loop : (Int -> P) -> Int -> Int -> Int
loop callback s input =
    case callback s of
        P f ->
            case f input of
                Loop s2 ->
                    loop callback s2 (input - 1)

                Done r ->
                    r


{-| Runs rounds `i` to 3, logging each result, and returns `acc` plus their sum.
-}
rounds : Int -> Int -> Int
rounds i acc =
    if i > 3 then
        acc

    else
        let
            r =
                Debug.log ("round" ++ String.fromInt i)
                    (if modBy 2 i == 0 then
                        loop (step "even") i (i + 2)

                     else
                        loop (step i) i (i + 1)
                    )
        in
        rounds (i + 1) (acc + r)


main =
    text (String.fromInt (Debug.log "total" (rounds 0 0)))
