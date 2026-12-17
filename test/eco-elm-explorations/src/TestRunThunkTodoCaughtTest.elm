module TestRunThunkTodoCaughtTest exposing (main)

{-| A test that reaches `Debug.todo` or a runtime crash (here a kernel's,
`Tensor.sub` of Boolean tensors), run through `Test.Runner`, fails with "This
test failed because it threw an exception" and the run goes on
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md, step 5, ruling M1). For
`Debug.todo` only whether the reason starts with that text is printed: the
exception's own text names the module and region in JavaScript and not in eco.
A crash's text is the same on both (`Error: <message>`), so it is printed whole.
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


suite : Test
suite =
    describe "caught"
        [ test "todo" (\_ -> Debug.todo "unfinished test")
        , test "crash" (\_ -> Expect.equal 0 (Tensor.sum (Tensor.sub (bools [ 1, 0 ]) (bools [ 1, 1 ]))))
        , test "after" (\_ -> Expect.equal 1 1)
        ]


bools : List Float -> Tensor.Tensor
bools xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList Boolean [ List.length xs ] xs)


threw : String -> Bool
threw =
    String.startsWith "This test failed because it threw an exception"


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
