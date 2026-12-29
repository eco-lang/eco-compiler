module AliasArgumentImportedHelper exposing (Model, Name, Pair, model)

{-| The types and the value that AliasArgumentImportedTest imports.
-}


type alias Name =
    String


type alias Pair a =
    { first : a, second : a }


type alias Model =
    { names : Pair (List Name), count : Int }


model : Model
model =
    { names = { first = [], second = [] }, count = 0 }
