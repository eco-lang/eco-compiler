module Project exposing (sumSecond)

{-| Reads the second field of a `FieldKind`. The layout on the read has the kind of the first one too.
-}

import Types exposing (FieldKind(..))


sumSecond : List FieldKind -> Int -> Int
sumSecond items n =
    case items of
        [] ->
            n

        (Fields _ b) :: rest ->
            sumSecond rest (n + b)
