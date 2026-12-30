module TimeZoneNamePathTzTest exposing (main)

{-| `TZ` may hold the path of a zone file, written `:/usr/share/zoneinfo/Europe/Paris`. The name
of the zone is then the part after `zoneinfo/`, and a program that asked for its zone would get a
file path if the value were passed on as it is.

The program runs with that `TZ` and logs what `Time.getZoneName` gives, which must be
`Name "Europe/Paris"`. The rule is `zoneNameFromTz` in elm-kernel/src/time/TimeExports.cpp.

-}

-- DIVERGENCE: eco reads a path TZ (:/usr/share/zoneinfo/...) for Time.getZoneName; node Intl reports Name undefined
-- ENV: TZ=:/usr/share/zoneinfo/Europe/Paris
-- LINUX-ONLY: TZ parsing and the zoneinfo layout are platform-specific
-- CHECK: zone: "Name Europe/Paris"

import Platform
import Task
import Time


{-| The one message, which carries the answer of `Time.getZoneName`.
-}
type Msg
    = Got Time.ZoneName


{-| Returns a zone name as text, with its constructor's name first.
-}
show : Time.ZoneName -> String
show z =
    case z of
        Time.Name s ->
            "Name " ++ s

        Time.Offset n ->
            "Offset " ++ String.fromInt n


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.perform Got Time.getZoneName )
        , update =
            \(Got z) m ->
                let
                    _ =
                        Debug.log "zone" (show z)
                in
                ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
