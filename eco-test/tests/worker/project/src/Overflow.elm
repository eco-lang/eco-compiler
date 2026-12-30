module Overflow exposing (main)

{-| A stack overflow in the second of three tests.

A native worker dies on a signal, and the slot, the small file in which a worker notes what it is
doing, must name id 1 and the phase `running`. On JavaScript and the JVM elm-explorations/test
catches the overflow, so it is that test's failure and the third test still runs. The JVM worker
also retires after it reports the failure: it asks to be replaced and exits, and a new worker runs
the rest.

-}

import Eco.Test.Worker
import Expect
import Test


{-| Returns a number from 0 to 1000002, by recursion `n` levels deep that is not a tail call, so
that a large enough `n` overflows the stack.
-}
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
