module TestRunThunkTodoCaughtTest exposing (main)

{-| A test that crashes should fail by itself and not take the rest of the run with it. On
JavaScript and the JVM the kernel function that `Test.Runner` calls a test through, `runThunk`,
catches the crash. Native code cannot, so there the test is expected to fail, and
`TestRunThunkTodoNativeTest` checks what happens instead.

The assertions check that a test reaching `Debug.todo` and one reaching a crash in a kernel
function both fail because of an exception, and that the test after them still runs and passes.
For `Debug.todo` they check only how the failure text starts, because the rest differs: JavaScript
names the module and the place in it, and the JVM does not. The text of the kernel crash is the
same on both, so it is checked whole.

-}

-- XFAIL-NATIVE: native ends the process by design (D8); the JVM (M1) and JS catch
-- CHECK: todo: True
-- CHECK: crash: ["This test failed because it threw an exception: \"Error: Tensor.sub: Boolean tensors have no arithmetic\""]
-- CHECK: after: ["pass"]

import Expect
import Random
import Test exposing (Test, describe, test)
import Test.Runner
import Tensor exposing (DType(..))


{-| A test that reaches `Debug.todo`, one that subtracts `Boolean` tensors, which is a crash, and
one that passes.
-}
suite : Test
suite =
    describe "caught"
        [ test "todo" (\_ -> Debug.todo "unfinished test")
        , test "crash" (\_ -> Expect.equal 0 (Tensor.sum (Tensor.sub (bools [ 1, 0 ]) (bools [ 1, 1 ]))))
        , test "after" (\_ -> Expect.equal 1 1)
        ]


{-| Returns the `Boolean` vector of the given numbers.
-}
bools : List Float -> Tensor.Tensor
bools xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList Boolean [ List.length xs ] xs)


{-| Tells whether a failure text is the one `Test.Runner` gives to a test that threw an exception.
-}
threw : String -> Bool
threw =
    String.startsWith "This test failed because it threw an exception"


{-| Runs a test and logs its label with the failure text, or `pass`, of each of its expectations.
For the test `todo` it logs whether a text satisfies `threw`.
-}
outcome : Test.Runner.Runner -> ()
outcome runner =
    let
        name =
            Maybe.withDefault "" (List.head runner.labels)

        reasons =
            List.map (\e -> Test.Runner.getFailureReason e |> Maybe.map .description |> Maybe.withDefault "pass") (runner.run ())
    in
    if name == "todo" then
        Debug.log name (List.any threw reasons) |> always ()

    else
        Debug.log name reasons |> always ()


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
