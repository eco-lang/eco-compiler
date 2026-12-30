module Second exposing (more)

{-| Checks that the tests of a second module run beside those of `PassingTests`, and that a label
with a character outside ASCII is reported as elm-test-rs reports it.
-}

import Expect
import Test exposing (Test, describe, test)


{-| Two passing tests, one with a check mark in its name and in the string it measures.
-}
more : Test
more =
    describe "Second module"
        [ test "true" (\_ -> Expect.equal True (1 < 2))
        , test "unicode ✓" (\_ -> Expect.equal 3 (String.length "a✓b"))
        ]
