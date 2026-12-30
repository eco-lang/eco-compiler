module CrashOverAppliedTest exposing (main)

{-| A crash function of type `String -> a` applied to three Strings, so that `a` is itself a
function type and the crash kernel, which takes one argument, gets more than it takes.

The kernel's own result here is a function, whatever type the whole expression has. Code generation
that chose the kernel's Int variant because the whole expression is an Int would then apply an
`i64` as a closure. The CHECK-MLIR-NOT line asserts that no `eco.papExtend` applies an `i64`.

`pick` and `pickInt` have a tuple and an Int as the final result, through `myCrash` in this module.
`lookupId` has a wrapper over Int, through a crash function in another module. The crash branches
are not taken, and the other CHECK lines give the results of the branches that are.

-}

-- CHECK: pair: (3,"x")
-- CHECK: int: 4
-- CHECK: id: 5
-- CHECK-MLIR-NOT: "eco.papExtend"(%{{[0-9]+}}, {{.*}} : (i64

import CrashOverAppliedHelper exposing (Id(..))
import Eco.Crash
import Html


{-| Ends the program through `Eco.Crash.crash`, with `s` as the message.
-}
myCrash : String -> a
myCrash s =
    Eco.Crash.crash s


{-| Returns `( n, "x" )` for a positive `n`, and otherwise crashes at a tuple type.
-}
pick : Int -> ( Int, String )
pick n =
    if n > 0 then
        ( n, "x" )

    else
        myCrash "a" "b" "c"


{-| Returns `n + 1` for a positive `n`, and otherwise crashes at Int.
-}
pickInt : Int -> Int
pickInt n =
    if n > 0 then
        n + 1

    else
        myCrash "a" "b" "c"


{-| Returns `Id n` for a positive `n`, and otherwise crashes at `Id`, through the helper module.
-}
lookupId : Int -> Id
lookupId n =
    if n > 0 then
        Id n

    else
        CrashOverAppliedHelper.crash "Analysis" "lookupId" "unbound"


{-| Returns the Int inside an `Id`.
-}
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
