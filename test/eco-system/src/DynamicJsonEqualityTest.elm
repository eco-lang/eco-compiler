module DynamicJsonEqualityTest exposing (main)

{-| A `Dynamic` that holds a `Json.Encode.Value` must compare it as `==` does on such Values, where
the numbers 1 and 1.0 are equal. `types first` checks that a Value still differs from an Int, except
under JavaScript, where it prints `True` without a check.
-}

-- CHECK: json inside: True
-- CHECK: types first: True

import Dynamic
import Json.Encode as E
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs the two results that the output checks expect.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "json inside" (Dynamic.from (E.int 1) == Dynamic.from (E.float 1.0))

        _ =
            Debug.log "types first"
                (if Dynamic.isSupported then
                    Dynamic.from (E.int 1) /= Dynamic.from 1

                 else
                    True
                )
    in
    ()
