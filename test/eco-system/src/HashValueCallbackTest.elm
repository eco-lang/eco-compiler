module HashValueCallbackTest exposing (main)

{-| `Hash.hashed` and `Hash.value` used as function values at Int, Float and Char, with the results
read by compiled code (plans/eco-span-02, G2). Before the typed kernel values pass, `Hash.value` as
a value returned its payload boxed where its Elm type says Int, and `Hash.hashed` took it boxed.

Recorded from Elm on node.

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
