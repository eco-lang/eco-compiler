module B exposing (x)
import H
x : Int -> List String
x n =
    let
        r = H.mk "b" n
        s = H.mk r.v (r.u - n)
    in
    [ String.fromInt (r.w + s.u), s.v ]
