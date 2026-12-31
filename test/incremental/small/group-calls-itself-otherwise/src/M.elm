module M exposing (..)

import K


g : (Int -> Int) -> Int -> Int
g f x =
    m0 f (x + 1)


m0 : (Int -> Int) -> Int -> Int
m0 f x =
    let
        a0 =
            f (x * 2)

        a1 =
            f (x * 3)

        a2 =
            f (x * 4)

        a3 =
            f (x * 5)

        a4 =
            f (x * 6)

        a5 =
            f (x * 7)

        a6 =
            f (x * 8)
    in
    if x > 3 then
        a0 * a1 + a1 * a2 + a2 * a3 + a3 * a4 + a4 * a5 + a5 * a6 + a6 * a0 + far f (x - 1)

    else
        a0


far : (Int -> Int) -> Int -> Int
far f x =
    let
        a0 =
            f (x * 2)

        a1 =
            f (x * 3)

        a2 =
            f (x * 4)

        a3 =
            f (x * 5)

        a4 =
            f (x * 6)

        a5 =
            f (x * 7)

        a6 =
            f (x * 8)
    in
    if x > 3 then
        a0 * a1 + a1 * a2 + a2 * a3 + a3 * a4 + a4 * a5 + a5 * a6 + a6 * a0 + g f (x - 50)

    else
        a0
