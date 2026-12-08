module HashedRawPrimitiveTest exposing (main)

{-| A `Hash.Hashed Int` holds its Int raw (HEAP_089, plans/primitive-boxing-elimination.md
step 6f): `Hash.hashed 5` calls `Eco_Kernel_FNV_hashed_Int`, `Hash.value` at
Int is one raw load (`eco.hashed.value ... -> i64`), a generic `Hashed a -> a` at
Int reads it alike, `==` reads the value by its kind, and the wrapper hashes as
the Int does (`TestHash.hash`, the value hash through a set). Nothing is boxed.

-}

-- BOXES: 0
-- CHECK: value: 6
-- CHECK: generic: 5
-- CHECK: float: 1.5
-- CHECK: char: 'k'
-- CHECK: equal: True
-- CHECK: unequal: False
-- CHECK: sameHash: True
-- CHECK-MLIR: @Eco_Kernel_FNV_hashed_Int
-- CHECK-MLIR: eco.hashed.value %{{.*}} : !eco.value -> i64

import Hash exposing (Hashed)
import System
import Task
import TestHash


unwrap : Hashed a -> a
unwrap h =
    Hash.value h


report : () -> Int
report () =
    let
        h5 =
            Hash.hashed 5

        _ =
            Debug.log "value" (Hash.value h5 + 1)

        _ =
            Debug.log "generic" (unwrap h5)

        _ =
            Debug.log "float" (Hash.value (Hash.hashed 1.5))

        _ =
            Debug.log "char" (Hash.value (Hash.hashed 'k'))

        _ =
            Debug.log "equal" (h5 == Hash.hashed 5)

        _ =
            Debug.log "unequal" (h5 == Hash.hashed 6)

        _ =
            Debug.log "sameHash" (TestHash.hash h5 == TestHash.hash 5)
    in
    0


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (always () (report ())))
