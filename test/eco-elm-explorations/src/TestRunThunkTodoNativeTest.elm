module TestRunThunkTodoNativeTest exposing (main)

{-| Native code cannot catch a crash, so a test that reaches `Debug.todo` under `Test.Runner` ends
the whole program. The assertions check that it ends as `Debug.todo` does elsewhere, with its
message and status 1, and that the line logged after the test is not printed.
`TestRunThunkTodoCaughtTest` has the behaviour of the JVM and JavaScript, where the test fails and
the run goes on.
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


{-| One test, which reaches `Debug.todo`.
-}
suite : Test
suite =
    test "todo" (\_ -> Debug.todo "unfinished test")


{-| Logs `before`, runs the test, and logs `after`, which is not reached.
-}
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
