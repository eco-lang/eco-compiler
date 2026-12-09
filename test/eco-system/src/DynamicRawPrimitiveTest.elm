module DynamicRawPrimitiveTest exposing (main)

{-| A Dynamic holds an Int, Float or Char raw (HEAP_092, plans/primitive-boxing-elimination.md
step 6e): `Dynamic.from` of a primitive calls `Eco_Kernel_Dynamic_from_typed_Int`
(`_Float`, `_Char`) with the value raw, `Dynamic.to` reads it back raw through
`unsafeValue_Int` and its kin, and equality and `toString` read the payload by
its kind. Nothing is boxed.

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
