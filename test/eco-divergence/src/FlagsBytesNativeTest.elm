module FlagsBytesNativeTest exposing (main)

{-| A program whose flags type holds `Bytes` compiles and starts natively. The host builds native
flags as a value of the flags type, not as JSON text, so the compiler must not reject the type with
BAD FLAGS.

The test harness writes flags as JSON, which cannot carry `Bytes`, so it gives none here, and the
`Maybe` flags are `Nothing`. Flags that do hold `Bytes` are not tested by this program.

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
