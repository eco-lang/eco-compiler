module A exposing (main)

import Html
import M
import T


main =
    let
        _ =
            Debug.log "x" ( M.keep 3 (T.mk 5), T.un2 (T.mk2 4) )
    in
    Html.text "hi"
