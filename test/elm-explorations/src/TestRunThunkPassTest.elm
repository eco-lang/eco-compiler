module TestRunThunkPassTest exposing (main)

{-| Passing tests run through `Test.Runner` and the `Elm.Kernel.Test.runThunk`
kernel (plans/eco-0.3.0-elm-explorations-05-test-kernels.md, step 5): each
runner's expectations are all passes.
-}

-- CHECK: pass / int: ["pass"]
-- CHECK: pass / string: ["pass"]
-- CHECK: pass / record: ["pass"]
-- CHECK: pass / custom: ["pass"]
-- CHECK: pass / float within: ["pass"]
-- CHECK: pass / list: ["pass"]
-- CHECK: pass / all: ["pass"]
-- CHECK: pass / nested / bool: ["pass"]
-- CHECK: pass / nested / ok: ["pass"]

import Expect
import Test exposing (Test, describe, test)
import TestRunnerHelp


type Shape
    = Circle Float
    | Square Int


suite : Test
suite =
    describe "pass"
        [ test "int" (\_ -> Expect.equal 42 (40 + 2))
        , test "string" (\_ -> Expect.equal "ab" ("a" ++ "b"))
        , test "record" (\_ -> Expect.equal { a = 1, b = "x" } { a = 1, b = "x" })
        , test "custom" (\_ -> Expect.equal (Square 2) (Square (1 + 1)))
        , test "float within" (\_ -> Expect.within (Expect.Absolute 0.01) 0.1 (0.3 - 0.2))
        , test "list" (\_ -> Expect.equalLists [ 1, 2, 3 ] (List.range 1 3))
        , test "all" (\_ -> Expect.all [ Expect.notEqual (Circle 1), Expect.equal (Circle 2) ] (Circle 2))
        , describe "nested"
            [ test "bool" (\_ -> Expect.equal True (not False))
            , test "ok" (\_ -> Expect.ok (Ok 3 |> Result.mapError (\() -> ())))
            ]
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
