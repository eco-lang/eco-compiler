module SystemEmptyLoopIntMsgTest exposing (main)

{-| `System.onEmptyEventLoop` must deliver a message that is held as a raw Int.

`type Msg = Tick Int` only wraps an Int, so `Compiler.MonoOpt.EraseWrappers` erases it and the
subscription's `OnEmptyEventLoop msg` holds the Int unboxed. The System manager must store the
message in its own kind, not assume a boxed value, and hand it to `update` as it is. `update` logs
the 3 it was given, and no Int may be boxed on the way.

-}

-- BOXES: 0
-- CHECK: tick: 3
-- EXIT: 0

import System


{-| The program's one message, sent when the event loop is empty. It has one Int field and no other
constructor so that it is erased to the Int.
-}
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
