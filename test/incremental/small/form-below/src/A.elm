module A exposing (main)

import B
import Html
import Json.Auto
import Json.Decode


main =
    let
        text =
            "[{\"tag\":\"X\",\"contents\":41},{\"tag\":\"X\",\"contents\":7}]"

        got =
            Json.Decode.decodeString Json.Auto.decoder text |> Result.withDefault []

        _ =
            Debug.log "R" (B.pick got)
    in
    Html.text ""
