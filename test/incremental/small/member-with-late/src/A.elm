module A exposing (main)

import Html exposing (text)
import Zm3 exposing (..)
import Zm4 exposing (..)


main =
    let
        ( final, sum ) =
            foldM addM 0 [ 1, 2, 3, 4, 5 ] 99

        _ =
            Debug.log "sum" sum

        _ =
            Debug.log "final" final
    in
    text "done"
