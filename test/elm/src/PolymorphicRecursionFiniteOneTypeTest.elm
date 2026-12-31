module PolymorphicRecursionFiniteOneTypeTest exposing (main)

{-| `f` uses `g` at larger types, but `h` goes back to `f` at `Int` only, so the specializations are few.

The inference of lambda sets gives the three functions one type together. In it `a` is a list of itself and `b` a list of
lists of itself, and the last parameters make the two equal. The inference has to notice that and must not follow them.

-}

-- CHECK: f: 6
-- CHECK: g: 5
-- CHECK: h: 4

import Html exposing (text)


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ a ] [ [ b ] ] b + 0 * h (min 1 (n - 1)) a b a


g : Int -> a -> b -> c -> Int
g n s t u =
    if n <= 0 then
        0

    else
        1 + h (n - 1) s t u


h : Int -> a -> b -> c -> Int
h n p q r =
    if n <= 0 then
        0

    else
        1 + f (n - 1) n n


main =
    let
        _ =
            Debug.log "f" (f 6 'c' "s")

        _ =
            Debug.log "g" (g 5 1 'c' 'd')

        _ =
            Debug.log "h" (h 4 [ 1 ] 2 3)
    in
    text "done"
