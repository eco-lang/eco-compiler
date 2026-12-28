module Phan exposing (Feet, Id(..), Metres, Qty(..), User, add, scale, toFloat_)


type Qty unit
    = Qty Float


type Metres
    = Metres


type Feet
    = Feet


type User
    = User


type Id tag
    = Id Int


add : Qty u -> Qty u -> Qty u
add (Qty a) (Qty b) =
    Qty (a + b)


scale : Float -> Qty u -> Qty u
scale k (Qty a) =
    Qty (k * a)


toFloat_ : Qty u -> Float
toFloat_ (Qty a) =
    a
