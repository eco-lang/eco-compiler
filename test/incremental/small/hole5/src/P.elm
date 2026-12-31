module P exposing (Text(..), text)


type Text
    = Text String


text : String -> Text
text s =
    Text s
