module UnusedLocalFunctionTest exposing (main)

{-| A local function that nothing uses is left out of the program.

`g` and `h` call each other at ever larger types, which the compiler refuses when they are needed. Here only local functions
that nothing uses lead to them: one alone, one that calls itself, one written as a lambda, one used only by another that is not
used, and one inside a function that is used. A local value that nothing uses is worked out all the same, as Elm does it.

-}

-- CHECK: value: "worked out"
-- CHECK: local: 9

import Html exposing (text)


f : Int -> a -> Int
f n x =
    let
        alone y =
            g n y

        loop i y =
            if i <= 0 then
                g n y

            else
                loop (i - 1) y + g i y

        lambda =
            \y -> g n y

        first y =
            g n y

        second y =
            first [ y ]

        tail i y =
            if i <= 0 then
                g n y

            else
                tail (i - 1) y

        used y =
            let
                inside z =
                    g n z
            in
            size y
    in
    size [ x ] + used x + n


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
        unused =
            Debug.log "value" "worked out"

        _ =
            Debug.log "local" (f 1 1 + f 1 "s" + f 1 [ 1 ])
    in
    text "done"
