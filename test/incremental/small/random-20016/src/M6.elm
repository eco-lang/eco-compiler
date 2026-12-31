module M6 exposing (..)



unused : Int
unused =
    0


f3 : a -> List a -> List a
f3 a xs =
    case xs of
        [] ->
            [ a ]

        y :: ys ->
            y :: f3 a ys
