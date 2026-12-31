module T exposing (..)


type S
    = Zero
    | One Int


show : S -> String
show s =
    case s of
        Zero ->
            "z"

        One i ->
            String.fromInt i
