module Lib exposing (Label(..), label, size)


{-| A type that only wraps another: a build holds it as the String. -}
type Label
    = Label String


label : Int -> Label
label n =
    if n > 100 then
        label (n - 9)

    else
        Label (String.fromInt n)


size : Int -> Int
size n =
    case label n of
        Label s ->
            String.length s
