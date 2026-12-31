module A exposing (main)

import Html
import P
import Q


main =
    let
        _ =
            Debug.log "x" ( P.run P.empty 3, P.keep [] 4, Q.q 5 )
    in
    Html.text "hi"
