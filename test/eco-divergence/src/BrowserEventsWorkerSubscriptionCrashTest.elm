module BrowserEventsWorkerSubscriptionCrashTest exposing (main)

{-| A known compiler bug, kept as a test until it is fixed. A worker whose subscriptions use
`Browser.Events.onVisibilityChange` crashes the compiler while it generates MLIR:
`Expr.getRecordFields` is given the type of a record expression, built for the subscription, and it
is not a record type. Elm 0.19.1 compiles this program. The default configuration and the JVM
backend's crash in the same way, so the bug does not belong to one backend.

The test passes while the compiler fails with the message of the CHECK line. Once the bug is fixed
the program compiles and the test fails; it should then become an ordinary test that runs the
worker.

-}

-- DIVERGENCE: Elm 0.19.1 compiles this program; eco crashes in the monomorphizer (known bug)
-- COMPILE-ERROR: Expr.getRecordFields crash, MONO_001
-- CHECK: MONO_001 record expression whose type is not an MRecord

import Browser.Events as Ev


{-| The message for a change of visibility.
-}
type Msg
    = M


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Ev.onVisibilityChange (\_ -> M)
        }
