module T exposing (Kind(..), R)


type Kind
    = Red
    | Green
    | Blue


type alias R =
    { kind : Kind, size : Int }
