module Other exposing (other)

import Expect
import Test exposing (Test, test)


other : Test
other =
    test "another module, not run" (\_ -> Expect.fail "not in the only")
