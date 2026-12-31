module A exposing (main)

import B
import Html
import T exposing (..)


main =
    let
        _ =
            Debug.log "R" (B.spin 3 [ P 3, Q 4 ])

        _ =
            Debug.log "S" ( P 3 == Q 4, List.reverse [ P 3, Q 4 ], List.member (P 3) [ P 3, Q 4 ] )
    in
    Html.text ""
