module Inner exposing (Inner(..), text)


type Inner
    = INone
    | ISome String


text : Inner -> String
text i =
    case i of
        INone ->
            "-"

        ISome s ->
            s
