module Main exposing (main)

import Html exposing (text)


f : List Int -> List Int
f xs =
    case xs of
        [] ->
            []

        h :: t ->
            let
                rest =
                    f t
            in
            h
                :: (if modBy 5 h /= 0 then
                        rest

                    else
                        []
                   )


p : List Int -> List Int -> List Int
p acc xs =
    case xs of
        [] ->
            acc

        h :: t ->
            let
                r =
                    h :: acc
            in
            p
                (if modBy 3 h == 0 then
                    r

                 else
                    acc
                )
                t


main =
    let
        _ =
            Debug.log "f" (f (List.range 1 12))

        _ =
            Debug.log "p" (p [] (List.range 1 9))
    in
    text "done"
