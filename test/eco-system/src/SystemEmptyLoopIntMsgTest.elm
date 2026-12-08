module SystemEmptyLoopIntMsgTest exposing (main)

{-| `System.onEmptyEventLoop` with a message that is a raw Int (plans/primitive-boxing-zero.md §3.6):
`type Msg = Tick Int` is a one-field wrapper that `EraseWrappers` erases, so the subscription's
`OnEmptyEventLoop msg` holds the Int unboxed. The System manager keeps the stored message in its own
kind and delivers it to `update` as it is, which logs the 3 it was given.
-}

-- BOXES: 0
-- CHECK: tick: 3
-- EXIT: 0

import System


type Msg
    = Tick Int


main : Platform.Program System.Environment Int Msg
main =
    Platform.worker
        { init = \_ -> ( 0, Cmd.none )
        , update =
            \(Tick k) n ->
                let
                    _ =
                        Debug.log "tick" k
                in
                ( n + k, Cmd.none )
        , subscriptions = \_ -> System.onEmptyEventLoop (Tick 3)
        }
