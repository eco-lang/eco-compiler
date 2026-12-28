module StageHintOverApplyTest exposing (main)

{-| A call passes two arguments to a closure that takes one and returns another closure. The closure
is `adder` applied to a value of one of two types, chosen per iteration, and it makes its inner
closure in a recursive helper. The CHECK lines give the result of each iteration and their sum.

## eco

The closure's type does not say which type `adder` was applied to, so the call is generic. Every
version of `adder` takes one more argument, so the compiler can split the call: a generic apply of the
first argument, carrying `_stage_hint = 1`, and then an apply of the second argument to its result.
The first can take the guarded fast path for a saturated call, which one apply of both arguments
cannot. The CHECK-MLIR line checks that a hint is written.

-}

-- CHECK-MODE: optimized
-- CHECK-MLIR: _stage_hint = 1
-- CHECK: i0: 8
-- CHECK-NEXT: i1: 13
-- CHECK-NEXT: i2: 13
-- CHECK-NEXT: i3: 21
-- CHECK-NEXT: sum: 55

import Html exposing (text)


{-| Builds the inner closure after `n` recursive steps, adding 1 to `k` in each. The recursion is
meant to keep the compiler from giving `adder` one parameter more.
-}
build : Int -> Int -> (Int -> Int -> Int) -> (Int -> Int)
build n k op =
    if n <= 0 then
        \b -> op k b

    else
        build (n - 1) (k + 1) op


{-| Returns, after `modBy 3 a` steps of `build`, a function that adds `a * 2 + modBy 3 a` and the
number of values in `[ x ]`.
-}
adder : x -> Int -> (Int -> Int)
adder x a =
    build (modBy 3 a) (a * 2 + List.length [ x ]) (+)


{-| Applies `f` to `n` and then to `n + 3`, or first goes on to `n + 1` if `n` is even.
-}
twice : (Int -> (Int -> Int)) -> Int -> Int
twice f n =
    if modBy 2 n == 0 then
        twice f (n + 1)

    else
        f n (n + 3)


{-| Runs iterations `i` to 3, logging each result, and returns `acc` plus their sum.
-}
go : Int -> Int -> Int
go i acc =
    if i > 3 then
        acc

    else
        let
            r =
                Debug.log ("i" ++ String.fromInt i)
                    (if modBy 2 i == 0 then
                        twice (adder "even") (i + 1)

                     else
                        twice (adder i) (i + 1)
                    )
        in
        go (i + 1) (acc + r)


main =
    text (String.fromInt (Debug.log "sum" (go 0 0)))
