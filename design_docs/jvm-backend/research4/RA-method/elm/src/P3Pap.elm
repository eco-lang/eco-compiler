module P3Pap exposing (main)

{-| RA pattern P3: partial application of `add3 : Int -> Int -> Int -> Int` reached through a function
value (a record field), four shapes: `((f a) b) c`, `(f a b) c`, `f a b c`, and `adder k x` (a function
returning a function). Calls: ITER x 4 applications.
-}

import Html exposing (text)


add3 : Int -> Int -> Int -> Int
add3 a b c =
    a * 100 + b * 10 + c


adder : Int -> (Int -> Int)
adder k =
    \x -> x + k


type alias Fns =
    { f : Int -> Int -> Int -> Int, g : Int -> Int -> Int }


oneStep : Fns -> Int -> Int
oneStep fns i =
    let
        p1 =
            fns.f i

        p2 =
            p1 1

        s1 =
            p2 2

        p3 =
            fns.f i 1

        s2 =
            p3 3

        s3 =
            fns.f i 2 3

        s4 =
            fns.g i 4
    in
    s1 + s2 + s3 + s4


loop : Fns -> Int -> Int -> Int
loop fns i acc =
    if i >= ITER then
        acc

    else
        loop fns (i + 1) (modBy 1000000007 (acc + oneStep fns i))


main =
    let
        _ =
            Debug.log "result" (loop { f = add3, g = adder } 0 0)
    in
    text "done"
