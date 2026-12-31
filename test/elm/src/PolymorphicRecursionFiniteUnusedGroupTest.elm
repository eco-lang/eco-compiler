module PolymorphicRecursionFiniteUnusedGroupTest exposing (main)

{-| `g` and `h` call each other at ever larger types, and only two local functions of `f` that nothing uses lead there.

Such a group of local functions gets no copy, so `g` and `h` are not needed. `f` is used at six types, enough for the
compiler to ask whether its types end.

-}

-- CHECK: group: 12

import Html exposing (text)


f : Int -> a -> Int
f n x =
    let
        u : Int -> b -> Int
        u i y =
            v i y

        v : Int -> b -> Int
        v i y =
            if i <= 0 then
                0

            else
                u (i - 1) y + g i y
    in
    size [ x ] + n


g : Int -> a -> Int
g n x =
    h n [ x ]


h : Int -> a -> Int
h n x =
    if n <= 0 then
        f n x

    else
        g (n - 1) x


size : a -> Int
size _ =
    1


main =
    let
        _ =
            Debug.log "group" (f 1 1 + f 1 "s" + f 1 [ 1 ] + f 1 'c' + f 1 1.5 + f 1 ( 1, 2 ))
    in
    text "done"
