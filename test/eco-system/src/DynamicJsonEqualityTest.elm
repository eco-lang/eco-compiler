module DynamicJsonEqualityTest exposing (main)

{-| A Dynamic holding a `Json.Encode.Value` compares that Value by JSON equality, after the type ids match
(plans/dynamic.md, decision 2): `from (E.int 1) == from (E.float 1.0)`, through native `==`'s JSON branch
(plans/json-value-native-representation.md step 3, HEAP_093).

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
