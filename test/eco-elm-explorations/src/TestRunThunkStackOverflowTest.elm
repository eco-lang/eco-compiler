module TestRunThunkStackOverflowTest exposing (main)

{-| A test that recurses without bound should fail by itself and not take the rest of the run with
it. On JavaScript and the JVM the kernel function that `Test.Runner` calls a test through,
`runThunk`, catches the overflow. The assertions check that the overflowing test fails with the
same message on both, and that the test after it still runs and passes. Native code cannot catch a
stack overflow, so there the test is expected to fail.
-}

-- XFAIL-NATIVE: native ends the process by design (D8): unbounded recursion overflows the stack; the JVM (M1) and JS catch
-- LEVEL-DEPENDENT: unbounded recursion: at -O2 LLVM folds `depth 0` to a constant in its caller (exit 0, wrong text); at -O0 the stack overflows (signal 11); with only `depth` at -O2 its body is a loop of 2^63 turns
-- CHECK: overflow: ["This test failed because it threw an exception: \"RangeError: Maximum call stack size exceeded\""]
-- CHECK: after: ["pass"]

import Expect
import Random
import Test exposing (Test, describe, test)
import Test.Runner


{-| Recurses on `n + 1` until `n` is negative. The call is not a tail call, so from 0 up it
exhausts the stack unless an optimizer removes the recursion.
-}
depth : Int -> Int
depth n =
    if n < 0 then
        0

    else
        1 + depth (n + 1)


{-| A test that overflows the stack, then one that passes.
-}
suite : Test
suite =
    describe "stack"
        [ test "overflow" (\_ -> Expect.equal 0 (depth 0))
        , test "after" (\_ -> Expect.equal 1 1)
        ]


{-| Runs a test and logs its label with the failure text, or `pass`, of each of its expectations.
-}
outcome : Test.Runner.Runner -> ()
outcome runner =
    Debug.log (Maybe.withDefault "" (List.head runner.labels))
        (List.map (\e -> Test.Runner.getFailureReason e |> Maybe.map .description |> Maybe.withDefault "pass") (runner.run ()))
        |> always ()


{-| Runs the tests of `suite` in order and logs the outcome of each.
-}
run : () -> ()
run _ =
    case Test.Runner.fromTest 100 (Random.initialSeed 42) suite of
        Test.Runner.Plain runners ->
            List.foldl (\r _ -> outcome r) () runners

        _ ->
            Debug.log "unexpected runner shape" ()


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( run (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
