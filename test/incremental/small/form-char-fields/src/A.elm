module A exposing (main)

import B
import Html
import T exposing (..)


main =
    let
        _ =
            Debug.log "R" (B.spin 3 [ P 'a' 3, P 'b' 4 ])

        _ =
            Debug.log "S" ( P 'a' 3 == P 'b' 4, List.reverse [ P 'a' 3, P 'b' 4 ], List.member (P 'a' 3) [ P 'a' 3, P 'b' 4 ] )
    in
    Html.text ""
