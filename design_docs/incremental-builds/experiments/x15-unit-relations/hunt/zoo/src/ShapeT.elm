module ShapeT exposing (..)


type Colour
    = Red
    | Green
    | Blue


type Shape
    = Circle Float
    | Rect Int Int
    | Tag Colour String
    | Dot


type Wrap
    = Wrap Int


type alias Styled =
    { shape : Shape, colour : Colour, z : Int }


unit : Shape
unit =
    Rect 1 1


palette : List Colour
palette =
    [ Red, Green, Blue ]


unwrap : Wrap -> Int
unwrap (Wrap n) =
    n
