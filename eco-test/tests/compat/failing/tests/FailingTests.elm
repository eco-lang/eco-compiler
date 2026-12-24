module FailingTests exposing (suite)

{-| Failing uses of most of the `Expect` functions, beside a passing test. eco-test must report the
same tests as failed as elm-test-rs does; `compare.py` does not compare the failure messages.

Among the reasons elm-explorations/test gives for a failure, `Custom`, `Equality`, `Comparison`,
`ListDiff` and `CollectionDiff` occur here. Among what is not here: `Expect.atLeast`, and failing
fuzz tests, for which there is the project `fuzz-fail`.

-}

import Compat exposing (Shape(..))
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


{-| A record, for the test that compares two records.
-}
type alias Point =
    { x : Int, y : Int, name : String }


{-| One passing test, then the failing ones. In "all, two failing" the second and fourth
expectations are false.
-}
suite : Test
suite =
    describe "Failing"
        [ test "passes" (\_ -> Expect.equal 4 (Compat.double 2))
        , describe "equal"
            [ test "Int" (\_ -> Expect.equal 5 (Compat.double 2))
            , test "String" (\_ -> Expect.equal "hello" "hellp")
            , test "record" (\_ -> Expect.equal { x = 1, y = 2, name = "a" } (Point 1 3 "a"))
            , test "custom type" (\_ -> Expect.equal (Circle 1) (Rect 1 2))
            , test "List" (\_ -> Expect.equal [ 1, 2, 3 ] [ 1, 2 ])
            , test "Maybe in a tuple" (\_ -> Expect.equal ( Just 1, "x" ) ( Nothing, "x" ))
            ]
        , test "notEqual" (\_ -> Expect.notEqual 4 (Compat.double 2))
        , test "lessThan" (\_ -> Expect.lessThan 3 (Compat.double 2))
        , test "atMost" (\_ -> Expect.atMost 3 (Compat.double 2))
        , test "greaterThan" (\_ -> Expect.greaterThan 5 (Compat.double 2))
        , test "within" (\_ -> Expect.within (Expect.Absolute 0.01) 3.0 (Compat.area (Circle 1.01)))
        , test "notWithin" (\_ -> Expect.notWithin (Expect.Relative 0.5) 3 (Compat.area (Circle 1)))
        , test "ok" (\_ -> Expect.ok (Err "it went wrong" |> Result.map Compat.double))
        , test "err" (\_ -> Expect.err (Ok 3 |> Result.mapError String.length))
        , test "equalLists" (\_ -> Expect.equalLists [ 1, 2, 3, 4 ] [ 1, 2, 5, 4, 6 ])
        , test "equalDicts" (\_ -> Expect.equalDicts (Dict.fromList [ ( 1, "a" ), ( 2, "b" ) ]) (Dict.fromList [ ( 1, "a" ), ( 3, "c" ) ]))
        , test "equalSets" (\_ -> Expect.equalSets (Set.fromList [ "a", "b" ]) (Set.fromList [ "b", "c" ]))
        , test "fail" (\_ -> Expect.fail "a custom message")
        , test "onFail" (\_ -> Expect.equal 1 2 |> Expect.onFail "one is not two")
        , test "true" (\_ -> Expect.equal True (Compat.double 1 == 3))
        , test "all, two failing" (\_ -> Expect.all [ Expect.equal 4, Expect.lessThan 3, Expect.greaterThan 0, Expect.equal 5 ] (Compat.double 2))
        ]
