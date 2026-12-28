module Bag exposing (Bag, add, empty, toList)

import Dict exposing (Dict)


type Bag k
    = Bag (Dict k Int)


empty : Bag k
empty =
    Bag Dict.empty


add : comparable -> Bag comparable -> Bag comparable
add k (Bag d) =
    Bag (Dict.update k (\m -> Just (Maybe.withDefault 0 m + 1)) d)


toList : Bag k -> List ( k, Int )
toList (Bag d) =
    Dict.toList d
