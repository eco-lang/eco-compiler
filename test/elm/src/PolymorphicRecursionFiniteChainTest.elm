module PolymorphicRecursionFiniteChainTest exposing (main)

{-| Mutual recursion at larger types that comes to an end: each turn shifts five type variables on by one.

The first variable becomes `List Int`, and each other one a list of the one before it. So no variable gets itself back
larger, and after five turns nothing is new. There are six specializations of `f` and five each of `g` and `h`. The
compiler must not take the growth for polymorphic recursion without end.

-}

-- CHECK: chain: 9

import Html exposing (text)


f : Int -> a1 -> a2 -> a3 -> a4 -> a5 -> Int
f n a1 a2 a3 a4 a5 =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ n ] [ a1 ] [ a2 ] [ a3 ] [ a4 ]


g : Int -> a1 -> a2 -> a3 -> a4 -> a5 -> Int
g n a1 a2 a3 a4 a5 =
    h n a1 a2 a3 a4 a5


h : Int -> a1 -> a2 -> a3 -> a4 -> a5 -> Int
h n a1 a2 a3 a4 a5 =
    f n a1 a2 a3 a4 a5


main =
    let
        _ =
            Debug.log "chain" (f 9 1 1 1 1 1)
    in
    text "done"
