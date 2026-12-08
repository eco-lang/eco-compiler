module DebugTodoFunctionTest exposing (main)

{-| `Debug.todo "fn" : Int -> Int`, bound and never applied, crashes when the
binding is evaluated, as Elm's does (plans/primitive-boxing-elimination.md step
7b, F6). Before the fix it became a partial application of arity 2 over the
one-parameter kernel, and the crash waited until the function was applied (here,
never), so the program finished.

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
