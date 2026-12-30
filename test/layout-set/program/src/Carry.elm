module Carry exposing (rotate)

{-| Only passes a `Carried` on, inside a record, a tuple and a list. Nothing here depends on its layout.
-}

import Types exposing (Carried)


rotate : Int -> List { kind : Carried, size : Int } -> ( List { kind : Carried, size : Int }, Int )
rotate n items =
    case items of
        [] ->
            ( items, n )

        first :: rest ->
            if n <= 0 then
                ( items, first.size )

            else
                rotate (n - 1) (rest ++ [ first ])
