module NoTests exposing (helper, notATest)

{-| Checks that eco-test ends a run as elm-test-rs does when the project's one test module exposes
no `Test`. Its exposed values are a function and a value of another type, and neither may be taken
for a test.
-}

import Expect exposing (Expectation)


{-| Returns a passing expectation. It is what a test would call, but it is not a `Test`.
-}
helper : Int -> Expectation
helper n =
    Expect.equal n n


{-| An exposed constant that is not a `Test`.
-}
notATest : Int
notATest =
    42
