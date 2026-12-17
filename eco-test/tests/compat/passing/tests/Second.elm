module Second exposing (more)

import Expect
import Test exposing (Test, describe, test)


more : Test
more =
    describe "Second module"
        [ test "true" (\_ -> Expect.equal True (1 < 2))
        , test "unicode ✓" (\_ -> Expect.equal 3 (String.length "a✓b"))
        ]
