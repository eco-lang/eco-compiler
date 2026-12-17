module NoTests exposing (helper, notATest)

{-| A test module that exposes no `Test`: a helper function and a value of another type.
-}

import Expect exposing (Expectation)


helper : Int -> Expectation
helper n =
    Expect.equal n n


notATest : Int
notATest =
    42
