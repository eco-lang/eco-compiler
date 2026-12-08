module CrashPrimitiveExitTest exposing (main)

{-| The Int variant of `Eco.Crash.crash` (`Eco_Kernel_Crash_crash_Int`,
plans/primitive-boxing-elimination.md step 2) taken: it writes `Eco crash:`
and the message and ends the program with status 1, as the root does
(CrashExitPendingTimerTest pins the root).

-}

-- CHECK: before crash
-- CHECK: Eco crash: boom 7
-- CHECK-NOT: after crash
-- EXIT: 1

import Eco.Crash
import Html


check : Int -> Int
check n =
    if n == 7 then
        Eco.Crash.crash ("boom " ++ String.fromInt n)

    else
        n


main =
    let
        -- The fold reads the log's result, so the log is printed before the crash.
        start =
            String.length (Debug.log "before crash" "x")

        total =
            List.foldl (\i acc -> acc + check i) start (List.range 1 10)

        _ =
            Debug.log "after crash" (String.fromInt total)
    in
    Html.text "done"
