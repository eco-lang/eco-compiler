module Lib exposing (Setting, bool)


type alias Setting =
    { name : String, set : String -> Int -> Int }


bool : String -> (Bool -> Int -> Int) -> Setting
bool name set =
    { name = name, set = \text -> set (text == "1") }
