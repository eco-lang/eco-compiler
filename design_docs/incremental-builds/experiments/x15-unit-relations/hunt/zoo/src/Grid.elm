module Grid exposing (Grid, count, get, make, set)

import Array exposing (Array)


type alias Grid a =
    { w : Int, cells : Array a }


make : Int -> Int -> a -> Grid a
make w h x =
    { w = w, cells = Array.repeat (w * h) x }


get : Int -> Int -> Grid a -> Maybe a
get x y g =
    Array.get (y * g.w + x) g.cells


set : Int -> Int -> a -> Grid a -> Grid a
set x y v g =
    { g | cells = Array.set (y * g.w + x) v g.cells }


count : (a -> Bool) -> Grid a -> Int
count p g =
    Array.foldl
        (\c n ->
            if p c then
                n + 1

            else
                n
        )
        0
        g.cells
