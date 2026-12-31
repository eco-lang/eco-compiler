module Use exposing (..)

import T
import Lib


type alias Ops =
    { inc : Int -> Int, dbl : Int -> Int }


run : Maybe (T.W (Int -> Int)) -> Int -> Int
run m x =
    case m of
        Just w ->
            T.un w x

        Nothing ->
            x


ops : Ops
ops =
    { inc = \x -> x + 1, dbl = \x -> x * 2 }


maybeF : Maybe (T.W (Int -> Int))
maybeF =
    Just (T.mk ops.dbl)


wrapped : Maybe (T.W (Int -> Int))
wrapped =
    Lib.wrap 3 (T.mk ops.dbl)


use : Int -> Int
use n =
    run maybeF n + run wrapped 7
