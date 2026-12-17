module DupIndexedTests exposing (scale, scaleTest, plainScale3, again, againTest)

{-| Labels that collide across roots: a plain test labelled `scale #3` beside an `IndexedSuite` named `scale`, whose
index 3 has that label too, and two suites of one name (plan 10, Design 3 step 4: eco-test reports these as
elm-explorations/test reports duplicates in one `Test.concat`).

eco-test runs `scale`, `again` and `plainScale3`; elm-test-rs runs `scaleTest`, `againTest` and `plainScale3`
(compare.py exposes one set or the other).
-}

import Expect
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


scale : IndexedSuite
scale =
    Test.Indexed.indexed "scale" 5 (\i -> Test.test "t" (\_ -> Expect.equal (modBy 7 i) (modBy 7 i)))


again : IndexedSuite
again =
    Test.Indexed.indexed "scale" 2 (\i -> Test.test "u" (\_ -> Expect.atLeast 0 i))


plainScale3 : Test
plainScale3 =
    Test.test "scale #3" (\_ -> Expect.pass)


scaleTest : Test
scaleTest =
    Test.Indexed.toTest scale


againTest : Test
againTest =
    Test.Indexed.toTest again
