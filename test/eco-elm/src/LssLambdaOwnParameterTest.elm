module LssLambdaOwnParameterTest exposing (main)

{-| Checks a lambda that takes a function, in a definition that is used with two different functions.

`scale` and `twice` each hold a lambda whose parameter `h` is a function, and pass it on to `pass`, a
loop that is too large to be inlined and that calls it with the function `scale` or `twice` was given.
The lambda captures no function, so nothing in what identifies it tells which function `h` is. If the
compiler took the code made for one use of `scale` for the lambda in general, and that code called the
function of this use directly, the other use would call the wrong function.

Each definition is called with a function that adds and one that multiplies, from two places.

-}

-- CHECK: scale: (157,56)
-- CHECK: twice: (62,50)

import Html exposing (text)


pass : ((Int -> Int) -> Int) -> (Int -> Int) -> Int -> Int
pass f g n =
    if n <= 0 then
        g n

    else
        f g + 2 * pass f g (n - 1)


scale : (Int -> Int) -> Int -> Int
scale g n =
    if n > 100 then
        scale g (n - 1)

    else
        g n + pass (\h -> h (h n + h 1) + n) g n


twice : (Int -> Int) -> Int -> Int
twice g n =
    if n > 100 then
        twice g (n - 1)

    else
        let
            apply h =
                h (h n)
        in
        apply g + pass apply g 1


adding : ((Int -> Int) -> Int -> Int) -> Int -> Int
adding f n =
    f (\x -> x + 10) n


multiplying : ((Int -> Int) -> Int -> Int) -> Int -> Int
multiplying f n =
    f (\x -> x * 5) n


main =
    let
        _ =
            Debug.log "scale" ( adding scale 2, multiplying scale 1 )

        _ =
            Debug.log "twice" ( adding twice 1, multiplying twice 1 )
    in
    text "done"
