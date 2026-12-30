module CrashPrimitiveExitTest exposing (main)

{-| `Eco.Crash.crash` called where an Int is expected, and reached. Native code calls a separate
kernel variant there, `Eco_Kernel_Crash_crash_Int`, which must end the program as the ordinary one
does.

The program crashes at the 7th of ten items. The assertions are that it logs a line before the
crash, writes `Eco crash:` and the message, does not reach the log after the crash, and exits with
status 1.

-}

-- CHECK: before crash
-- CHECK: Eco crash: boom 7
-- CHECK-NOT: after crash
-- EXIT: 1

import Eco.Crash
import Html


{-| Returns `n`, or crashes when it is 7.
-}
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
