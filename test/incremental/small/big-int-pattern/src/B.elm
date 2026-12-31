module B exposing (show)


show : Int -> String
show n =
    case n of
        9007199254740992 ->
            "a"

        5 ->
            show (n + 1)

        _ ->
            "b"
