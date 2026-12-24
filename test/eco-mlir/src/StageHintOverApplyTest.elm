module StageHintOverApplyTest exposing (main)

{-| A call passes two arguments to a closure that takes one and returns another closure. The closure
is one of two, chosen per iteration, and each makes its inner closure in a recursive helper. The
CHECK lines give the result of each iteration and their sum.

## eco

Both possible closures take one argument, so the compiler can split the call: a generic apply of the
first argument, carrying `_stage_hint = 1`, and then an apply of the second argument to its result.
The first can take the guarded fast path for a saturated call, which one apply of both arguments
cannot. The CHECK-MLIR line checks that a hint is written.

-}

-- CHECK-MODE: optimized
-- CHECK-MLIR: _stage_hint = 1
-- CHECK: i0: 7
-- CHECK-NEXT: i1: 5
-- CHECK-NEXT: i2: 12
-- CHECK-NEXT: i3: 21
-- CHECK-NEXT: sum: 45

import Html exposing (text)


{-| Builds the inner closure after `n` recursive steps, adding 1 to `k` in each. The recursion is
meant to keep the compiler from turning `adder` or `scaler` into a two-parameter function.
-}
build : Int -> Int -> (Int -> Int -> Int) -> (Int -> Int)
build n k op =
    if n <= 0 then
        \b -> op k b

    else
        build (n - 1) (k + 1) op


{-| Returns, after `modBy 3 a` steps of `build`, a function that adds `a * 2 + modBy 3 a`.
-}
adder : Int -> Int -> Int
adder a =
    build (modBy 3 a) (a * 2) (+)


{-| Returns, after `modBy 2 a` steps of `build`, a function that multiplies by `a - 1 + modBy 2 a`.
-}
scaler : Int -> Int -> Int
scaler a =
    build (modBy 2 a) (a - 1) (*)


{-| Chooses the closure of iteration `i`: `adder` for an even `i` and `scaler` for an odd one.
-}
pick : Int -> (Int -> Int -> Int)
pick i =
    if modBy 2 i == 0 then
        adder

    else
        scaler


{-| Runs iterations `i` to 3, logging each result, and returns `acc` plus their sum.
-}
go : Int -> Int -> Int
go i acc =
    if i > 3 then
        acc

    else
        let
            f =
                pick i

            r =
                Debug.log ("i" ++ String.fromInt i) (f (i + 1) (i + 4))
        in
        go (i + 1) (acc + r)


main =
    text (String.fromInt (Debug.log "sum" (go 0 0)))
