module P4Fold exposing (main)

{-| RA pattern P4: the kernel fold `Array.foldl` (JsArray.foldl) with a zero-capture callback
`Int -> Int -> Int`, 1000 elements. Calls: ITER x 1000.
-}

import Array exposing (Array)
import Html exposing (text)


step : Int -> Int -> Int
step x acc =
    modBy 1000000007 (acc * 31 + x)


loop : Array Int -> Int -> Int -> Int
loop arr r acc =
    if r >= ITER then
        acc

    else
        loop arr (r + 1) (Array.foldl step acc arr)


main =
    let
        _ =
            Debug.log "result" (loop (Array.initialize 1000 identity) 0 0)
    in
    text "done"
