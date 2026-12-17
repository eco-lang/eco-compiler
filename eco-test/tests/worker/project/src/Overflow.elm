module Overflow exposing (main)

{-| The second test overflows the stack. Native and JS: the worker dies (the slot names id 1, running). JVM:
elm-explorations/test's runThunk catches the StackOverflowError, the worker records the failure and retires
(ruling M1).
-}

import Eco.Test.Worker
import Expect
import Test


deep : Int -> Int
deep n =
    if n <= 0 then
        0

    else
        -- Not a fold the compiler can turn into a loop: each level mixes the result of the next.
        modBy 1000003 (deep (n - 1) * 31 + n)


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain =
            [ Test.test "shallow" (\_ -> Expect.atLeast 0 (deep 10))
            , Test.test "deep" (\_ -> Expect.atLeast 0 (deep 100000000))
            , Test.test "after" (\_ -> Expect.pass)
            ]
        , indexed = []
        }
