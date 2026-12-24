module LssGapPapDeepArg exposing (main)

{-| A function partially applied to one of three arguments can be passed where a two-argument
function is expected.

`add3 10` is passed to `useIt`, which applies it to 1 and 2, giving 13. As a comparison, `add2 10`
(one argument of two supplied) is passed to `useOne`, which applies it to 2, giving 12.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. `add3 10` still needs two arguments and `add2 10` only one.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: papDeepArg: 13
-- CHECK: papDeepCtl: 12

import Html exposing (text)


{-| Adds three Ints.
-}
add3 : Int -> Int -> Int -> Int
add3 a b c =
    a + b + c


{-| Adds two Ints.
-}
add2 : Int -> Int -> Int
add2 a b =
    a + b


{-| Applies `g` to 1 and 2.
-}
useIt : (Int -> Int -> Int) -> Int
useIt g =
    g 1 2


{-| Applies `g` to 2.
-}
useOne : (Int -> Int) -> Int
useOne g =
    g 2


main =
    let
        _ =
            Debug.log "papDeepArg" (useIt (add3 10))

        _ =
            Debug.log "papDeepCtl" (useOne (add2 10))
    in
    text "hello"
