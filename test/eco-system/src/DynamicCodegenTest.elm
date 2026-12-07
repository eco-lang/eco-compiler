module DynamicCodegenTest exposing (main)

{-| The compiler passes the use type's id to eco/system's Dynamic kernels as a constant
(plans/dynamic.md step 4): calls of the `_typed` symbols, never of the plain ones.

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


report : () -> ()
report () =
    let
        _ =
            Debug.log "ok" (Dynamic.to (Dynamic.from 3) == Ok (3 + 0))
    in
    ()
