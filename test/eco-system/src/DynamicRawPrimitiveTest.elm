module DynamicRawPrimitiveTest exposing (main)

{-| A `Dynamic` holds an Int, Float or Char raw, and boxing one on the way in or out would cost an
allocation without changing any result. The program round-trips a value of each kind, compares two
Dynamics of Ints and prints one, since equality and `toString` must read a raw payload by its kind.
The checks are the values, that the compiler calls the raw variant of the `from` kernel for each
kind, and that nothing is boxed.
-}

-- SKIP-JS: checks native raw payloads; under JavaScript Dynamic.to returns Err NotSupported
-- BOXES: 0
-- CHECK: int: 42
-- CHECK: float: 2.5
-- CHECK: char: 'x'
-- CHECK: equal: True
-- CHECK: unequal: False
-- CHECK: shown: "42"
-- CHECK-MLIR: @Eco_Kernel_Dynamic_from_typed_Int
-- CHECK-MLIR: @Eco_Kernel_Dynamic_from_typed_Float
-- CHECK-MLIR: @Eco_Kernel_Dynamic_from_typed_Char

import Dynamic
import System
import Task


{-| Logs the six results that the output checks expect, and returns 0.
-}
report : () -> Int
report () =
    let
        _ =
            Debug.log "int" (Result.withDefault 0 (Dynamic.to (Dynamic.from 42)))

        _ =
            Debug.log "float" (Result.withDefault 0.0 (Dynamic.to (Dynamic.from 2.5)))

        _ =
            Debug.log "char" (Result.withDefault ' ' (Dynamic.to (Dynamic.from 'x')))

        _ =
            Debug.log "equal" (Dynamic.from 7 == Dynamic.from 7)

        _ =
            Debug.log "unequal" (Dynamic.from 7 == Dynamic.from 8)

        _ =
            Debug.log "shown" (Dynamic.toString (Dynamic.from 42))
    in
    0


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (always () (report ())))
