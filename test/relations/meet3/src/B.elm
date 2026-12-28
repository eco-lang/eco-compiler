module B exposing (b)


type alias R =
    { note : Maybe String, n : Int }


mk : Int -> R
mk n =
    if n > 2 then
        { note = Just "x", n = n }

    else
        { note = Nothing, n = n }


b : Int -> String
b n =
    case (mk n).note of
        Just s ->
            s

        Nothing ->
            "-"
