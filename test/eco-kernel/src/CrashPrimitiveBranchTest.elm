module CrashPrimitiveBranchTest exposing (main)

{-| An `if` with `Eco.Crash.crash` in one branch and an Int, a Float or a Char in the other. If the
crash call had a boxed result, the other branch might be boxed to match it, on every call, although
the crash is never reached.

The CHECK-MLIR lines assert that the crash kernel's `_Int`, `_Float` and `_Char` variants are
declared with raw results, and the CHECK-MLIR-NOT line that the variant with a boxed result is not
called. The `BOXES` line allows no boxed Int, Float or Char. The other CHECK lines give the results,
with the crash branches not taken.

-}

-- BOXES: 0
-- CHECK: sum: "5050"
-- CHECK: fsum: "55"
-- CHECK: chars: "abc"
-- CHECK-MLIR: @Eco_Kernel_Crash_crash_Int(%arg0: !eco.value) -> i64
-- CHECK-MLIR: @Eco_Kernel_Crash_crash_Float(%arg0: !eco.value) -> f64
-- CHECK-MLIR: @Eco_Kernel_Crash_crash_Char(%arg0: !eco.value) -> i32
-- CHECK-MLIR-NOT: callee = @Eco_Kernel_Crash_crash}

import Eco.Crash
import Html


{-| Returns `n`, or crashes when it is negative.
-}
assertI : Int -> Int
assertI n =
    if n < 0 then
        Eco.Crash.crash ("negative: " ++ String.fromInt n)

    else
        n


{-| Returns `x`, or crashes when it is negative.
-}
assertF : Float -> Float
assertF x =
    if x < 0 then
        Eco.Crash.crash "negative float"

    else
        x


{-| Returns `c`, or crashes when it is `'!'`.
-}
assertC : Char -> Char
assertC c =
    if c == '!' then
        Eco.Crash.crash "bang"

    else
        c


main =
    let
        _ =
            Debug.log "sum" (String.fromInt (List.foldl (\i acc -> acc + assertI i) 0 (List.range 1 100)))

        _ =
            Debug.log "fsum" (String.fromFloat (List.foldl (\i acc -> acc + assertF (toFloat i)) 0 (List.range 1 10)))

        _ =
            Debug.log "chars" (String.fromList (List.map assertC [ 'a', 'b', 'c' ]))
    in
    Html.text "done"
