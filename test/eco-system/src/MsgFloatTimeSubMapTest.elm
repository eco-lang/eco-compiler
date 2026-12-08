module MsgFloatTimeSubMapTest exposing (main)

{-| A `Time.every` subscription whose message is a raw Float, under `Sub.map` (plans/primitive-boxing-zero.md
§3): the Time manager composes the map over the tagger (`composeTaggers`), each in its own kind, and the
tick's message reaches `update` raw. After the first tick the subscription is dropped and the program ends.
Nothing is boxed.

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
