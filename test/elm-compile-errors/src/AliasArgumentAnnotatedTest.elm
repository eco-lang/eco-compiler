module AliasArgumentAnnotatedTest exposing (..)

{-| An error shows the argument of an alias inside an annotated record as it is written.

`model.names` is a `Pair (List Name)`. Comparing one of its fields with a
`List String` unifies that field with it, and must not turn the argument in the
second error message into `List String`: the two are equal, but the program never
wrote the second.

-}

-- COMPILE-ERROR: TYPE MISMATCH, naming the alias's argument as it was written
-- CHECK: -- TYPE MISMATCH -
-- CHECK: Pair (List Name)


type alias Name =
    String


type alias Pair a =
    { first : a, second : a }


type alias Model =
    { names : Pair (List Name), count : Int }


f : Model -> Bool
f model =
    [ "a" ] == model.names.first && model.names + 1 > 0
