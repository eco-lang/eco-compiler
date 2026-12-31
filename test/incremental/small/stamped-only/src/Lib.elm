module Lib exposing (each)


each : (String -> Int -> b) -> (b -> c) -> List ( String, Result Int Int ) -> List (Result Int c)
each toPair last items =
    List.map (\( name, r ) -> later last (change (toPair name) r)) items


change : (a -> b) -> Result Int a -> Result Int b
change f r =
    case r of
        Ok a ->
            Ok (f a)

        Err e ->
            Err e


later : (a -> b) -> Result Int a -> Result Int b
later f r =
    case r of
        Ok a ->
            Ok (f a)

        Err e ->
            Err (List.length (String.indexes "a" (String.repeat e "ab")))
