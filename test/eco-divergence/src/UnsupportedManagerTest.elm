module UnsupportedManagerTest exposing (main)

{-| A program that uses an effect manager which eco does not have ends with a
message that names it.

`Browser.Events.onAnimationFrameDelta` needs a browser. If its subscription were
dropped, the program would end with exit code 0 and no sign that anything is
missing.

-}

-- DIVERGENCE: Elm 0.19.1 runs this program in a browser; eco has no animation frames, natively or on the JVM
-- EXIT: 1
-- CHECK: started
-- CHECK: This program uses the effect manager Browser.AnimationManager, which this version of eco does not support.

import Browser.Events
import Platform


main : Program () Int Int
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "started" ()
                in
                ( 0, Cmd.none )
        , update = \_ n -> ( n, Cmd.none )
        , subscriptions = \_ -> Browser.Events.onAnimationFrameDelta round
        }
