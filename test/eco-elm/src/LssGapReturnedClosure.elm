module LssGapReturnedClosure exposing (main)

{-| A function that returns a lambda capturing its argument, and a function argument passed on to
`List.foldl`, are both called correctly.

`adder 3` returns `\y -> 3 + y`, and `applyIt` applies it to 4, logging 7.
`sumWith (+) [ 1, 2, 3 ]` passes the operator `(+)` to `List.foldl` with a starting value of 0,
logging 6.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. One function here is the result of a call, and the other is handed on by the
function that receives it.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: returnedClosure: 7
-- CHECK: kernelAliasHead: 6

import Html exposing (text)


{-| Returns a function that adds `x` to its argument.
-}
adder : Int -> (Int -> Int)
adder x =
    \y -> x + y


{-| Applies `f` to `n`.
-}
applyIt : (Int -> Int) -> Int -> Int
applyIt f n =
    f n


{-| Folds `xs` from the left with `f`, starting from 0.
-}
sumWith : (Int -> Int -> Int) -> List Int -> Int
sumWith f xs =
    List.foldl f 0 xs


main =
    let
        _ =
            Debug.log "returnedClosure" (applyIt (adder 3) 4)

        _ =
            Debug.log "kernelAliasHead" (sumWith (+) [ 1, 2, 3 ])
    in
    text "hello"
