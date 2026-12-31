module A exposing (main)

import Html
import L


type Msg
    = Tick Int
    | Stop


step : Msg -> Int
step msg =
    case msg of
        Tick n ->
            n

        Stop ->
            0


fire : L.Timer msg -> msg
fire (L.Every n toMsg) =
    toMsg n


main =
    let
        _ =
            Debug.log "x" (step (fire (L.every 3 Tick)) + step Stop)
    in
    Html.text "hi"
