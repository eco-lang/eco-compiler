module DupIndexedTests exposing (scale, scaleTest, plainScale3, again, againTest)

{-| Labels that collide across the exposed tests: a plain test labelled `scale #3` beside an
`IndexedSuite` named `scale`, whose index 3 has that label too, and two suites of one name.

elm-explorations/test makes a `Test.concat` with duplicate names one failing test. eco-test does not
put its indexed suites in a `Test.concat`, so it has to find the clashes itself and report them the
same way.

eco-test runs `scale`, `again` and `plainScale3`; elm-test-rs runs `scaleTest`, `againTest` and
`plainScale3`. `compare.py` rewrites the exposing list above to one set or the other, as
`compat.json` states.

-}

import Expect
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


{-| A suite of five passing tests, labelled `scale #0` to `scale #4`.
-}
scale : IndexedSuite
scale =
    Test.Indexed.indexed "scale" 5 (\i -> Test.test "t" (\_ -> Expect.equal (modBy 7 i) (modBy 7 i)))


{-| A second suite named `scale`. Its two labels are also labels of the first.
-}
again : IndexedSuite
again =
    Test.Indexed.indexed "scale" 2 (\i -> Test.test "u" (\_ -> Expect.atLeast 0 i))


{-| An ordinary test with the label that index 3 of `scale` has.
-}
plainScale3 : Test
plainScale3 =
    Test.test "scale #3" (\_ -> Expect.pass)


{-| `scale` as an ordinary test, for elm-test-rs.
-}
scaleTest : Test
scaleTest =
    Test.Indexed.toTest scale


{-| `again` as an ordinary test, for elm-test-rs.
-}
againTest : Test
againTest =
    Test.Indexed.toTest again
