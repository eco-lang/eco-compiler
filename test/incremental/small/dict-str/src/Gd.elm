module Gd exposing (total)

import Dict exposing (Dict)


total : Dict comparable Int -> Int
total d =
    Dict.foldl (\_ v acc -> acc * 3 + v) 0 d
