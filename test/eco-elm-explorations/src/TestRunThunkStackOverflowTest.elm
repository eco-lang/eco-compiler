module TestRunThunkStackOverflowTest exposing (main)

{-| A test whose code recurses without bound, run through `Test.Runner`, fails
with "This test failed because it threw an exception" and the run goes on
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md, step 5, ruling M1: the JVM's
`runThunk` catches the `StackOverflowError`; JavaScript catches the RangeError).
Natively the process dies of the overflow.
-}

-- XFAIL-NATIVE: native ends the process by design (D8): unbounded recursion overflows the stack; the JVM (M1) and JS catch
-- LEVEL-DEPENDENT: unbounded recursion: at -O2 LLVM folds `depth 0` to a constant in its caller (exit 0, wrong text); at -O0 the stack overflows (signal 11); with only `depth` at -O2 its body is a loop of 2^63 turns
-- CHECK: overflow: ["This test failed because it threw an exception: \"RangeError: Maximum call stack size exceeded\""]
-- CHECK: after: ["pass"]

import Expect
import Random
import Test exposing (Test, describe, test)
import Test.Runner


depth : Int -> Int
depth n =
    if n < 0 then
        0

    else
        1 + depth (n + 1)


suite : Test
suite =
    describe "stack"
        [ test "overflow" (\_ -> Expect.equal 0 (depth 0))
        , test "after" (\_ -> Expect.equal 1 1)
        ]


outcome : Test.Runner.Runner -> ()
outcome runner =
    Debug.log (Maybe.withDefault "" (List.head runner.labels))
        (List.map (\e -> Test.Runner.getFailureReason e |> Maybe.map .description |> Maybe.withDefault "pass") (runner.run ()))
        |> always ()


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
