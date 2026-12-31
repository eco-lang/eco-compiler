module PartialApplicationOfLambdaTest exposing (main)

{-| `h` returns a lambda of two parameters applied to one argument, and its result is given to `h` again and then to `difference`.
The call returns 0.

## eco

The parameter and the result of `h` have one lambda set, because of how `t` uses them. The functions that reach `h` were the
only members in it: the signature of `h` (`sealSignature` in compiler/src/Compiler/Monomorphize/Solver/LssInfer.elm)
did not tell that the result can be another function. The optimized program then called `\k -> k` in place of the partial
application and printed -1 (LSS\_045).

-}

-- CHECK: t: 0

import Html


difference : (Int -> Int) -> Int -> Int
difference fn x =
    fn 1 - fn x


h : (Int -> Int) -> Int -> Int
h g =
    (\p q -> p) 2


t : Int -> Int
t v =
    difference (h (h (\k -> k))) v


main : Html.Html msg
main =
    let
        _ =
            Debug.log "t" (t 2)
    in
    Html.text ""
