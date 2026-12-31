module Lib exposing (small)


small : String -> String
small s =
    case wrap s of
        Just t ->
            t ++ "!"

        Nothing ->
            "-"


wrap : String -> Maybe String
wrap s =
    Just s
