module RdArrayTest exposing (main)

import Array exposing (Array)
import Html exposing (text)


sumArr : Array Int -> Int
sumArr a =
    Array.foldl (+) 0 a


sumSq : Array Int -> Int
sumSq a =
    Array.foldr (\x acc -> x * x + acc) 0 a


scaled : Int -> Array Int -> Array Int
scaled k a =
    Array.map (\x -> x * k) a


idx : Array Int -> Array Int
idx a =
    Array.indexedMap (\i x -> i + x) a


strs : Array String -> String
strs a =
    Array.foldl (\s acc -> acc ++ s) "" a


ops : Array Int -> Int
ops a =
    let
        b =
            Array.push 7 (Array.set 1 99 a)

        c =
            Array.append b (Array.slice 1 3 a)
    in
    Maybe.withDefault -1 (Array.get 2 c) + Array.length c


main : Html.Html msg
main =
    let
        a =
            Array.initialize 50 (\i -> i * 3)

        _ =
            Debug.log "r" ( sumArr a, sumSq a, ( Array.toList (scaled 2 a), Array.toList (idx a), ops a ) )

        _ =
            Debug.log "s" (strs (Array.fromList [ "a", "b", "c" ]))
    in
    text "done"
