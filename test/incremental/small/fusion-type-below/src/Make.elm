module Make exposing (make)

import Kind exposing (Kind(..))


make : Int -> Kind
make i =
    if i > 100 then
        make (i - 100)

    else
        Two i (i + 1)
