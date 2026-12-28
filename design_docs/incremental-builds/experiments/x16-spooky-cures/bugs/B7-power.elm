module Pow exposing (main)

import Html exposing (text)




main =
    let
        _ =
            Debug.log "r" (power 1.5 3)
    in
    text "done"


power : number -> Int -> number
power b n =
    let
        v =
            if n <= 0 then
                1

            else
                b * power b (n - 1)
    in
    v
