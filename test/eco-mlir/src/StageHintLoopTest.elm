module StageHintLoopTest exposing (main)

{-| A loop applies a callback to its state and then applies the result to the input, the shape of
`loopHelp` in elm/parser's `Parser.Advanced`. The callback is `stepA` or `stepB`, chosen per round,
so the call cannot be compiled for one known function. The CHECK lines give the result of each round
and their total.

## eco

`P` only wraps a function and is erased, so `callback s` and `f input` are two generic applies in a
row. Fused into one apply of two arguments they would over-apply a closure that takes one, which the
guarded fast path for a saturated call cannot take. Both possible callbacks take one argument, so
the front end can write `_stage_hint = 1` on the first apply, and the pass EcoPAPSimplify does not
fuse past a hint. The CHECK-MLIR line checks that the front end writes such a hint. What the pass
does with it is tested by `test/codegen/pap_extend_stage_hint_fusion.mlir`.

-}

-- CHECK-MODE: optimized
-- CHECK-MLIR: _stage_hint = 1
-- CHECK: round0: 13
-- CHECK-NEXT: round1: 22
-- CHECK-NEXT: round2: 49
-- CHECK-NEXT: round3: 62
-- CHECK-NEXT: total: 146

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


{-| The callback of the even rounds. `k` is computed before the inner function is made.
-}
stepA : Int -> P
stepA s =
    let
        k =
            s * 3 + 1
    in
    P
        (\i ->
            if i <= 0 then
                Done (k + s)

            else
                Loop (s + i)
        )


{-| The callback of the odd rounds. `k` is computed before the inner function is made.
-}
stepB : Int -> P
stepB s =
    let
        k =
            s - 2
    in
    P
        (\i ->
            if i <= 0 then
                Done (k * 2)

            else
                Loop (s + 2 * i)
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
                    (loop
                        (if modBy 2 i == 0 then
                            stepA

                         else
                            stepB
                        )
                        i
                        (i + 2)
                    )
        in
        rounds (i + 1) (acc + r)


main =
    text (String.fromInt (Debug.log "total" (rounds 0 0)))
