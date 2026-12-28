module ShapeOps exposing (..)

import ShapeT exposing (..)


area : Shape -> Float
area s =
    case s of
        Circle r ->
            r * r * 3

        Rect a b ->
            toFloat (a * b)

        Tag _ _ ->
            0

        Dot ->
            1


next : Colour -> Colour
next c =
    case c of
        Red ->
            Green

        Green ->
            Blue

        Blue ->
            Red


grow : Int -> Shape -> Shape
grow n s =
    case s of
        Rect a b ->
            Rect (a + n) (b + n)

        other ->
            other


restyle : (Shape -> Shape) -> Styled -> Styled
restyle f st =
    { st | shape = f st.shape, z = st.z + 1 }


rewrap : (Int -> Int) -> Wrap -> Wrap
rewrap f w =
    Wrap (f (unwrap w))
