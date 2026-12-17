module TestRunThunkFailTest exposing (main)

{-| Failing expectations run through `Test.Runner` and the
`Elm.Kernel.Test.runThunk` kernel (plans/eco-0.3.0-elm-explorations-05-test-kernels.md,
step 5). The failure texts come from `Test.Internal.toString`, an alias of
`Elm.Kernel.Debug.toString`, so they pin that it prints records and custom types
(constructor names, nested values) as Elm does (caveat 4).
-}

-- CHECK: fail / int: ["fail: Expect.equal reason Equality \"42\" \"43\""]
-- CHECK: fail / string: ["fail: Expect.equal reason Equality \"\\\"ab\\\"\" \"\\\"a\\\\\\\"b\\\"\""]
-- CHECK: fail / record: ["fail: Expect.equal reason Equality \"{ a = 1, b = \\\"x\\\" }\" \"{ a = 2, b = \\\"x\\\" }\""]
-- CHECK: fail / custom: ["fail: Expect.equal reason Equality \"Square 2\" \"Circle 2.5\""]
-- CHECK: fail / custom record: ["fail: Expect.equal reason Equality \"Named { name = \\\"tri\\\", sides = [1,2,3] }\" \"Named { name = \\\"tri\\\", sides = [1,2] }\""]
-- CHECK: fail / maybe: ["fail: Expect.equal reason Equality \"Just (Square 1)\" \"Nothing\""]
-- CHECK: fail / tuple: ["fail: Expect.equal reason Equality \"(1,'c')\" \"(1,'d')\""]
-- CHECK: fail / within: ["fail: Expect.within Absolute 0.1 reason Comparison \"1\" \"1.5\""]
-- CHECK: fail / lessThan: ["fail: Expect.lessThan reason Comparison \"1\" \"2\""]
-- CHECK: fail / lists: ["fail: Expect.equalLists reason ListDiff [\"1\",\"2\",\"3\"] [\"1\",\"5\",\"3\",\"4\"]"]
-- CHECK: fail / dicts: ["fail: Expect.equalDicts reason CollectionDiff { actual = \"Dict.fromList [(1,\\\"b\\\"),(2,\\\"c\\\")]\", expected = \"Dict.fromList [(1,\\\"a\\\")]\", extra = [\"(1,\\\"b\\\")\",\"(2,\\\"c\\\")\"], missing = [\"(1,\\\"a\\\")\"] }"]
-- CHECK: fail / sets: ["fail: Expect.equalSets reason CollectionDiff { actual = \"Set.fromList [2,3]\", expected = \"Set.fromList [1,2]\", extra = [\"3\"], missing = [\"1\"] }"]
-- CHECK: fail / err: ["fail: Expect.ok reason Comparison \"Ok _\" \"Err (Square 3)\""]
-- CHECK: fail / custom fail: ["fail: custom message reason Custom"]
-- CHECK: fail / onFail: ["fail: overridden reason Custom"]
-- CHECK: fail / all: ["fail: Expect.equal reason Equality \"Circle 1\" \"Circle 2\""]
-- CHECK: fail: ["fail: later reason TODO"]
-- CHECK: fail: ["fail: This test has a blank description. Let's give it a useful one! reason Invalid BadDescription"]

import Dict
import Expect
import Set
import Test exposing (Test, describe, test)
import TestRunnerHelp


type Shape
    = Circle Float
    | Square Int
    | Named { name : String, sides : List Int }


suite : Test
suite =
    describe "fail"
        [ test "int" (\_ -> Expect.equal 42 (40 + 3))
        , test "string" (\_ -> Expect.equal "ab" "a\"b")
        , test "record" (\_ -> Expect.equal { a = 1, b = "x" } { a = 2, b = "x" })
        , test "custom" (\_ -> Expect.equal (Square 2) (Circle 2.5))
        , test "custom record" (\_ -> Expect.equal (Named { name = "tri", sides = [ 1, 2, 3 ] }) (Named { name = "tri", sides = [ 1, 2 ] }))
        , test "maybe" (\_ -> Expect.equal (Just (Square 1)) Nothing)
        , test "tuple" (\_ -> Expect.equal ( 1, 'c' ) ( 1, 'd' ))
        , test "within" (\_ -> Expect.within (Expect.Absolute 0.1) 1.0 1.5)
        , test "lessThan" (\_ -> Expect.lessThan 1 2)
        , test "lists" (\_ -> Expect.equalLists [ 1, 2, 3 ] [ 1, 5, 3, 4 ])
        , test "dicts" (\_ -> Expect.equalDicts (Dict.fromList [ ( 1, "a" ) ]) (Dict.fromList [ ( 1, "b" ), ( 2, "c" ) ]))
        , test "sets" (\_ -> Expect.equalSets (Set.fromList [ 1, 2 ]) (Set.fromList [ 2, 3 ]))
        , test "err" (\_ -> Expect.ok (Err (Square 3)))
        , test "custom fail" (\_ -> Expect.fail "custom message")
        , test "onFail" (\_ -> Expect.equal 1 2 |> Expect.onFail "overridden")
        , test "all" (\_ -> Expect.all [ Expect.equal (Circle 1), Expect.equal (Circle 2) ] (Circle 2))
        , Test.todo "later"
        , test "" (\_ -> Expect.pass)
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
