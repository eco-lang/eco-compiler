module Use exposing (use)

import T


use : List (Maybe T.Shape) -> Int
use xs =
    case xs of
        (Just (T.Line a _)) :: rest ->
            a + use rest

        (Just s) :: rest ->
            T.area s + use rest

        Nothing :: rest ->
            1 + use rest

        [] ->
            0
