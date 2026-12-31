module PolymorphicRecursionFiniteWrapTest exposing (main)

{-| Mutual recursion with larger types in it that no turn makes larger.

`f` passes a list to `g`, whose type variable is the element, and `g` passes the element back. `keep` and `back` stay at
their type and use `size` at larger ones, which leads nowhere.

-}

-- CHECK: wrap: 4
-- CHECK: keep: 10

import Html exposing (text)


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ x ]


g : Int -> List a -> Int
g n xs =
    case xs of
        x :: _ ->
            f n x

        [] ->
            0


keep : Int -> a -> Int
keep n x =
    if n <= 0 then
        size [ [ x ] ]

    else
        size [ x ] + back (n - 1) x


back : Int -> a -> Int
back n x =
    keep n x


size : a -> Int
size _ =
    1


main =
    let
        _ =
            Debug.log "wrap" (f 4 1)

        _ =
            Debug.log "keep" (keep 4 1 + keep 4 [ 1 ])
    in
    text "done"
