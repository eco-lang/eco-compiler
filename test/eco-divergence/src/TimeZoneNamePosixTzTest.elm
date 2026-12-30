module TimeZoneNamePosixTzTest exposing (main)

{-| `TZ` may hold a POSIX rule, such as `CET-1CEST,M3.5.0,M10.5.0/3`, which gives offsets and the
dates they change but names no zone. `Time.getZoneName` must not return such a rule as a `Name`.

The program runs with that `TZ` and logs what `Time.getZoneName` gives, which must be an `Offset`:
60 minutes, or 120 when daylight saving time is in effect on the day of the run. The rule is
`zoneNameFromTz` in elm-kernel/src/time/TimeExports.cpp.

-}

-- DIVERGENCE: eco parses a POSIX TZ rule into an Offset; node Intl reports Name UTC
-- ENV: TZ=CET-1CEST,M3.5.0,M10.5.0/3
-- LINUX-ONLY: TZ parsing and the zoneinfo layout are platform-specific
-- CHECK: zone: "{{Offset (60|120)}}"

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
