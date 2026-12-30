module HashedRawPrimitiveTest exposing (main)

{-| Checks that a `Hash.Hashed` of an Int, Float or Char holds the value raw, so that making one
and reading it back allocates no box.

`BOXES` allows no boxed primitive in the whole run. The `CHECK-MLIR` lines look for the kernel
function that takes a raw Int, and for a read of the value as an `i64`. The output shows that the
value comes back, also through a generic function, that `==` tells equal Ints from different ones,
and that the `Hashed` has the hash of its Int.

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


{-| Returns the value of a `Hashed`, in a function that is generic in its type.
-}
unwrap : Hashed a -> a
unwrap h =
    Hash.value h


{-| Logs what the `CHECK` lines compare. The result is not used.
-}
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
