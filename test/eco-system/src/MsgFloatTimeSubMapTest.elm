module MsgFloatTimeSubMapTest exposing (main)

{-| Checks a `Time.every` subscription whose message is a Float, under `Sub.map`. The Time manager
composes the mapped function with the subscription's own, and each must be called with, and return,
its value in its own raw or boxed form: the tick's message must reach `update` as a raw Float, with
nothing boxed on the way, which the `BOXES` line asserts.

The function under the map gives seconds and the map makes them milliseconds, so a message that had
missed only the map would be below `1.0e12`. After the first tick the subscription is dropped and
the program ends.

-}

-- BOXES: 0
-- CHECK: tick: True
-- EXIT: 0

import System
import Time


main : Platform.Program System.Environment Float Float
main =
    Platform.worker
        { init = \_ -> ( 0, Cmd.none )
        , update =
            \f _ ->
                let
                    _ =
                        Debug.log "tick" (f > 1.0e12)
                in
                ( f, Cmd.none )
        , subscriptions =
            \model ->
                if model == 0 then
                    Sub.map (\f -> f * 1000) (Time.every 5 (\p -> toFloat (Time.posixToMillis p) / 1000))

                else
                    Sub.none
        }
