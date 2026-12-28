module ShapeUse exposing (results)

import ShapeOps
import ShapeT exposing (Colour(..), Shape(..), Styled, Wrap(..))


mk : Int -> Styled
mk n =
    { shape = Rect n 2, colour = Red, z = n }


loop : Int -> Styled -> Styled
loop n st =
    if n <= 0 then
        st

    else
        loop (n - 1) (ShapeOps.restyle (ShapeOps.grow n) st)


results : Int -> List String
results n =
    [ String.fromFloat (ShapeOps.area (loop n (mk n)).shape)
    , String.fromInt (ShapeT.unwrap (ShapeOps.rewrap (\k -> k + n) (Wrap 4)))
    , String.fromInt (List.length (List.filter (\c -> ShapeOps.next c == Blue) ShapeT.palette))
    , String.fromFloat (List.sum (List.map ShapeOps.area [ Circle 2, ShapeT.unit, Tag Green "x", Dot ]))
    ]
