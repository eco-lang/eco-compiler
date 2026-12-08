module CrashPrimitiveBranchTest exposing (main)

{-| `if bad then Eco.Crash.crash msg else n` at Int, Float and Char, the shape of
the compiler's `assertStageArity` (plans/primitive-boxing-elimination.md step
2): the call selects `Eco_Kernel_Crash_crash_Int` (`_Float`, `_Char`), whose
result is the primitive itself, so neither the crash's result nor the other
branch is boxed. Each assertion runs many times with the crash untaken.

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


assertI : Int -> Int
assertI n =
    if n < 0 then
        Eco.Crash.crash ("negative: " ++ String.fromInt n)

    else
        n


assertF : Float -> Float
assertF x =
    if x < 0 then
        Eco.Crash.crash "negative float"

    else
        x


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
