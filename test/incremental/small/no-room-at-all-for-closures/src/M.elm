module M exposing (..)

import Lib


apply : (Int -> Int) -> Int -> Int
apply f n =
    f n + List.sum (List.map (\w -> n) (List.range 0 3))


step : Int -> Int
step =
    max 3


run : Int -> Int
run n =
    if n <= 0 then
        0

    else
        run (n - 1) + apply step n


settings : List Lib.Setting
settings =
    [ Lib.bool "one" (\b n -> if b then n + 1 else n)
    , Lib.bool "two" (\b -> plus (\n -> if b then n * 2 else n))
    ]


plus : (Int -> Int) -> Int -> Int
plus f n =
    f n + 1
