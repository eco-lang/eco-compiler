module A exposing (main)

import B
import Html
import T exposing (..)


main =
    let
        _ =
            Debug.log "R" (B.spin 3 [ P, Q [ 1 ] ])

        _ =
            Debug.log "S" ( P == Q [ 1 ], List.reverse [ P, Q [ 1 ] ], List.member (P) [ P, Q [ 1 ] ] )
    in
    Html.text ""
