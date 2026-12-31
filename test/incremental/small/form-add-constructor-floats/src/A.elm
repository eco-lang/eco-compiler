module A exposing (main)

import B
import Html
import T exposing (..)


main =
    let
        _ =
            Debug.log "R" (B.spin 3 [ P 1.5 2.5, P 1.5 3.5 ])

        _ =
            Debug.log "S" ( P 1.5 2.5 == P 1.5 3.5, List.reverse [ P 1.5 2.5, P 1.5 3.5 ], List.member (P 1.5 2.5) [ P 1.5 2.5, P 1.5 3.5 ] )
    in
    Html.text ""
