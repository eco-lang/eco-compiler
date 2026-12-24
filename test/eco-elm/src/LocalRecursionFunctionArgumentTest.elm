module LocalRecursionFunctionArgumentTest exposing (main)

{-| A local function that calls itself, not in tail position, with another function argument.

`go`'s parameter types are read from the type of its use, `go 1 inc`, before its body is translated,
so inside the body `k` was the one function `inc` and `k 1` was compiled as a direct call of it. The
call `go (n - 1) dec` added `dec` too late. The parameters of a local function are now read as
unknown (LSS\_046). The same loop with a tail call was right, because the
parameters a tail call changes are made unknown first (LSS\_044). Found 2026-12-23; see
plans/incremental-front-end-05-skip-global-phase.md, "Parameter-set fix as landed".

-}

-- CHECK: recursion: 1

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


start =
    let
        go n k =
            if n <= 0 then
                k 1

            else
                1 + go (n - 1) dec
    in
    go 1 inc


main =
    let
        _ =
            Debug.log "recursion" start
    in
    text "done"
