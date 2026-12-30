module Other exposing (other)

{-| Checks that a `Test.only` in one module leaves out the tests of another. The marks are in
`OnlyTests`; this module has none.
-}

import Expect
import Test exposing (Test, test)


{-| A test that fails if it is run.
-}
other : Test
other =
    test "another module, not run" (\_ -> Expect.fail "not in the only")
