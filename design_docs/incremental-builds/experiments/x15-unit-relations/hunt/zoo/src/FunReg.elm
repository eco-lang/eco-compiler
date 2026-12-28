module FunReg exposing (find, handlers)

import FunT exposing (Handler)


handlers : List Handler
handlers =
    [ { name = "inc", run = \n -> n + 1 }
    , { name = "dbl", run = (*) 2 }
    , { name = "neg", run = negate }
    , { name = "sq", run = square }
    ]


square : Int -> Int
square n =
    n * n


find : String -> Maybe Handler
find s =
    List.head (List.filter (\h -> h.name == s) handlers)
