module BrowserEventsWorkerSubscriptionCrashTest exposing (main)

{-| A known compiler bug, kept as a test until it is fixed. A worker whose
subscriptions use `Browser.Events.onVisibilityChange` crashes the monomorphizer:
the record expression built for the subscription has a type that is not an
`MRecord` (MONO_001). Elm 0.19.1 compiles this program. Found while porting the
JVM backend; the crash is the same under the default configuration and the JVM
profile, so it is not a JVM bug.

When the bug is fixed the program compiles, this test fails, and it should
become an ordinary test that runs the worker.
-}

-- DIVERGENCE: Elm 0.19.1 compiles this program; eco crashes in the monomorphizer (known bug)
-- COMPILE-ERROR: Expr.getRecordFields crash, MONO_001
-- CHECK: MONO_001 record expression whose type is not an MRecord

import Browser.Events as Ev


type Msg
    = M


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Ev.onVisibilityChange (\_ -> M)
        }
