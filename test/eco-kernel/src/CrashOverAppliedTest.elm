module CrashOverAppliedTest exposing (main)

{-| `crash : String -> a` applied to three Strings, so that `a` is a function
type and the one-parameter kernel is over-applied, the shape of the compiler's
own `System.Crash.crash "Module" "function" "message"`
(plans/primitive-boxing-elimination.md). The kernel stage's result is a
closure, never an Int, Float or Char, whatever the final result type is: the
call must use `Eco_Kernel_Crash_crash` with an `!eco.value` result, not a
primitive variant (found by the Stage 7a self-build: an `eco.papExtend` of an
`i64`, in the compiler's `convertCanTypeNameToMVarId`, whose result is an
erased wrapper over Int and whose crash forwards through another module,
reproduced by `lookupId`). The crash branches are never taken.

-}

-- CHECK: pair: (3,"x")
-- CHECK: int: 4
-- CHECK: id: 5
-- CHECK-MLIR-NOT: "eco.papExtend"(%{{[0-9]+}}, {{.*}} : (i64

import CrashOverAppliedHelper exposing (Id(..))
import Eco.Crash
import Html


myCrash : String -> a
myCrash s =
    Eco.Crash.crash s


pick : Int -> ( Int, String )
pick n =
    if n > 0 then
        ( n, "x" )

    else
        myCrash "a" "b" "c"


pickInt : Int -> Int
pickInt n =
    if n > 0 then
        n + 1

    else
        myCrash "a" "b" "c"


lookupId : Int -> Id
lookupId n =
    if n > 0 then
        Id n

    else
        CrashOverAppliedHelper.crash "Analysis" "lookupId" "unbound"


idValue : Id -> Int
idValue (Id n) =
    n


main =
    let
        _ =
            Debug.log "id" (idValue (lookupId 5))

        _ =
            Debug.log "pair" (pick 3)

        _ =
            Debug.log "int" (pickInt 3)
    in
    Html.text "done"
