module DynamicCodegenTest exposing (main)

{-| The kernels behind `Dynamic.from` and `Dynamic.witness` need the id of the type they are used
at, which the compiler passes as an extra argument to their `_typed` symbols. The checks on the MLIR
require both `_typed` symbols and no call of the plain `from`, which natively fails when it is
called. The output check is one round trip of an Int.
-}

-- SKIP-JS: checks the MLIR the native compiler emits
-- CHECK-MLIR: Eco_Kernel_Dynamic_from_typed
-- CHECK-MLIR: Eco_Kernel_Dynamic_witnessFor_typed
-- CHECK-MLIR-NOT: @Eco_Kernel_Dynamic_from(
-- CHECK: ok: True

import Dynamic
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs whether an Int comes back from a `Dynamic` unchanged.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "ok" (Dynamic.to (Dynamic.from 3) == Ok (3 + 0))
    in
    ()
