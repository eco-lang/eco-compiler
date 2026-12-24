module LssGapLambdaStages exposing (main)

{-| Functions whose results are themselves functions can be partially applied, passed on, and
called with their remaining arguments.

  - `stageFragment`: `mkAdd3v` is a two-parameter lambda returning a one-parameter lambda.
    `mkAdd3v 1` is passed to `useStage`, which applies it to 2 and then 10, printing
    1 + 2 + 10 = 13.
  - `blockedCell`: `pick` returns `double` for a positive argument and `\y -> y - x` otherwise.
    `pickyWrap` receives `\x -> pick x` and applies it to a seed and then 7: seed 3 gives
    `7 * 2`, which is 14, and seed -4 gives `7 + 4`, which is 11, printing 25.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. The type of `mkAdd3v` does not show that its third argument goes to a different
lambda from its first two, and the function `pick` returns is one of two.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

import Html exposing (text)


{-| Adds three Ints, written as a two-parameter lambda returning a
one-parameter lambda.
-}
mkAdd3v : Int -> Int -> (Int -> Int)
mkAdd3v =
    \a b -> \c -> a + b + c


{-| Applies `f` to `n` and then applies the resulting function to 10.
-}
useStage : (Int -> (Int -> Int)) -> Int -> Int
useStage f n =
    (f n) 10


{-| Doubles an Int.
-}
double : Int -> Int
double n =
    n * 2


{-| Returns `double` for a positive `x`, and otherwise a function that subtracts `x`.
-}
pick : Int -> (Int -> Int)
pick x =
    if x > 0 then
        double

    else
        \y -> y - x


{-| Applies `g` to `seed` and then applies the resulting function to 7.
-}
pickyWrap : (Int -> (Int -> Int)) -> Int -> Int
pickyWrap g seed =
    (g seed) 7


main =
    let
        _ =
            Debug.log "stageFragment" (useStage (mkAdd3v 1) 2)

        _ =
            Debug.log "blockedCell" (pickyWrap (\x -> pick x) 3 + pickyWrap (\x -> pick x) (negate 4))
    in
    text "hello"



-- CHECK: stageFragment: 13
-- CHECK: blockedCell: 25
