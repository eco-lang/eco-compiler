module LocalRecursionFunctionArgumentTest exposing (main)

{-| A local function that calls itself, not in tail position, with another function argument must
apply the function it was given.

`go 1 inc` calls `go 0 dec`, so `k` is `inc` in one call and `dec` in the next. If the compiler
takes the parameter from the outer use alone, it compiles `k 1` as a direct call of `inc` and the
result is 3. The CHECK line expects 1 + dec 1 = 1.

-}

-- CHECK: recursion: 1

import Html exposing (text)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| The result of a loop that starts with `inc` and passes `dec` to its one recursive call.
-}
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
