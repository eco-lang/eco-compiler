module FlagsBytesNativeTest exposing (main)

{-| `Bytes` in a program's flags type.

Native flags are a value of the flags type built by the host
(plans/native-port-values.md, "Flags"), so they may hold `Bytes`; before, they
were JSON text, and a native build rejected this program with BAD FLAGS. The
harness gives no flags here (JSON text cannot carry `Bytes`), so a `Maybe` flags
type starts with `Nothing`.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Bytes in flags; eco's JS target accepts them
-- CHECK: FlagsBytesNativeTest flags: Nothing

import Bytes exposing (Bytes)
import Platform


main : Program (Maybe { name : String, blob : Bytes }) () ()
main =
    Platform.worker
        { init =
            \flags ->
                let
                    _ =
                        Debug.log "FlagsBytesNativeTest flags" (Maybe.map .name flags)
                in
                ( (), Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
