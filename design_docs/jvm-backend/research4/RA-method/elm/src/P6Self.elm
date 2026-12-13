module P6Self exposing (main)

{-| RA pattern P6: recursion through closures: a local recursive function capturing a value (self
capture), and a local mutually recursive pair (a closure group), depth 100 each. Calls: ITER x 200.
-}

import Html exposing (text)


selfRec : Int -> Int
selfRec k =
    let
        go n acc =
            if n <= 0 then
                acc

            else
                go (n - 1) (acc + n * k)
    in
    go 100 0


pair : Int -> Int
pair k =
    let
        ev n =
            if n <= 0 then
                k

            else
                od (n - 1) + 1

        od n =
            if n <= 0 then
                k * 2

            else
                ev (n - 1) + 2
    in
    ev 100


loop : Int -> Int -> Int
loop r acc =
    if r >= ITER then
        acc

    else
        loop (r + 1) (modBy 1000000007 (acc + selfRec r + pair r))


main =
    let
        _ =
            Debug.log "result" (loop 0 0)
    in
    text "done"
