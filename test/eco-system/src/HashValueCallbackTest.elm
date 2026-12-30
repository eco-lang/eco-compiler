module HashValueCallbackTest exposing (main)

{-| Checks `Hash.hashed` and `Hash.value` passed to `List.map` as function values at Int, Float and
Char. These types are held raw in compiled code, so a kernel function that took or returned them
boxed when called through a function value would give compiled code a pointer to read as a number.

The sums and the String are computed from the values after a round trip through both functions.

-}

-- CHECK: ints: 12
-- CHECK: floats: 1.75
-- CHECK: chars: "xy"
-- CHECK: equal: True

import Hash
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs what comes back from the round trips, and one comparison of two `Hashed` Ints.
-}
report : () -> ()
report () =
    let
        ints =
            List.map Hash.hashed [ 3, 4, 5 ] |> List.map Hash.value

        floats =
            List.map Hash.hashed [ 0.5, 1.25 ] |> List.map Hash.value

        chars =
            List.map Hash.hashed [ 'x', 'y' ] |> List.map Hash.value

        _ =
            Debug.log "ints" (List.sum ints)

        _ =
            Debug.log "floats" (List.sum floats)

        _ =
            Debug.log "chars" (String.fromList chars)

        _ =
            Debug.log "equal" (Hash.hashed 7 == Hash.hashed (3 + 4))
    in
    ()
