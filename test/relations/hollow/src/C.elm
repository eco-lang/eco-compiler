module C exposing (c)


type Box a
    = Box a
    | Hollow


hollow : Box a
hollow =
    Hollow


c : Int -> String
c n =
    case hollow of
        Hollow ->
            "h"

        Box _ ->
            "b"
