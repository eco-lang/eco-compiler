module DebugTodoFunctionTest exposing (main)

{-| `Debug.todo "fn"` at the type `Int -> Int`, bound to `f` and never applied, crashes when the
binding is evaluated, as it does in Elm. The text of the crash differs from Elm's.

The kernel function takes one argument, the message, but the type makes the call look as if an `Int`
were still missing. Compiled as a partial application it would crash only when `f` is applied, which
does not happen here, so the program would log `after todo` and finish. The checks are that
`after todo` is not logged and that the exit status is 1.

-}

-- DIVERGENCE: eco reports a Debug.todo as "Debug.todo: fn"; Elm throws "TODO in module ... on line ..."
-- CHECK: before todo
-- CHECK: Debug.todo: fn
-- CHECK-NOT: after todo
-- EXIT: 1

import Html


main =
    let
        start =
            Debug.log "before todo" "x"

        f : Int -> Int
        f =
            if String.length start > 0 then
                Debug.todo "fn"

            else
                identity

        -- Reads `f` as a value (never applying it), so `f` is evaluated first.
        _ =
            Debug.log "after todo" (always (String.length start) f)
    in
    Html.text (String.fromInt (String.length start) ++ (if String.length start > 100 then String.fromInt (f 1) else ""))
