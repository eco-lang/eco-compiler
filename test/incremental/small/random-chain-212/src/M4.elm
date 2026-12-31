module M4 exposing (..)

import Dict
import M0
import M1
import M2
import M3
import T0


unused : Int
unused =
    0


f2 : ( Int, Int ) -> Int -> Int
f2 p n =
    if n <= 0 then
        M0.f11 p (n + 1)

    else
        case p of
            ( a, b ) ->
                f2 p (n - 1) + List.sum (List.map (\w2 -> M2.f4 b) (List.range 0 (modBy 4 (M2.f4 b))))


f6 : List comparable -> Int
f6 xs =
    Dict.foldl (\_ v acc -> acc * 3 + v) 0 (Dict.fromList (List.indexedMap (\i x -> ( x, i )) xs))
