module TestRunThunkTodoNativeTest exposing (main)

{-| A test that reaches `Debug.todo`, run through `Test.Runner`, natively
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md, step 5, D8): native
`Elm.Kernel.Test.runThunk` cannot catch, so the program ends as `Debug.todo`
always ends it, with the message on stderr and status 1. The JVM (ruling M1)
and JavaScript catch it instead (`TestRunThunkTodoCaughtTest`).
-}

-- SKIP-JVM: native ends the process by design (D8); the JVM catches (TestRunThunkTodoCaughtTest)
-- SKIP-JS: native ends the process by design (D8); JavaScript catches (TestRunThunkTodoCaughtTest)
-- CHECK: before: 0
-- CHECK: Debug.todo: unfinished test
-- CHECK-NOT: after
-- EXIT: 1

import Expect
import Random
import Test exposing (Test, test)
import Test.Runner


suite : Test
suite =
    test "todo" (\_ -> Debug.todo "unfinished test")


run : () -> ()
run _ =
    case Test.Runner.fromTest 100 (Random.initialSeed 42) suite of
        Test.Runner.Plain runners ->
            let
                -- The runs depend on the log, so it comes first.
                skip =
                    Debug.log "before" 0

                outcomes =
                    List.concatMap (\r -> r.run ()) (List.drop skip runners)

                _ =
                    Debug.log "after" (List.length outcomes)
            in
            ()

        _ ->
            Debug.log "unexpected runner shape" ()


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( run (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
