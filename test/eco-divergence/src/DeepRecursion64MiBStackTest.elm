module DeepRecursion64MiBStackTest exposing (main)

{-| A recursion that is not a tail call, 120,000 calls deep, tests two things: that a program has a
stack large enough for it, and that the garbage collector finds the roots in every one of its
frames.

eco runs a native program on a thread with a 64 MiB stack, and the JIT test suite does the same. The
depth is chosen to need more than 8 MiB, a common size for a main thread's stack, even with the
small frames of optimized code, and about half of the 64 MiB with the larger frames of unoptimized
code.

Each level of `deep` allocates a cons cell `here` before its recursive call and reads it after the
call returns, so the cell is a root in every frame. At the deepest level `burst` allocates eight
million short-lived strings, meant to force minor collections while the whole stack is live. They
can move the cells, so a frame whose stack-map entry the collector misses could give a wrong sum.

-}

-- DIVERGENCE: Elm on Node.js overflows its call stack (RangeError) long before this depth; eco runs Elm on a 64 MiB stack
-- CHECK: depth: 120000 sum: 7200060000 burst: 55008896 head: 120000,119999,119998

import Html exposing (text)


{-| Returns `acc` plus the total number of digits of 1 to `k`, allocating one String per number.
-}
burst : Int -> Int -> Int
burst k acc =
    if k <= 0 then
        acc

    else
        burst (k - 1) (acc + String.length (String.fromInt k))


{-| Returns the sum of `n`, `n - 1`, ..., 1, the first three of those numbers, and the result of the
`burst` at the deepest level plus the length of the list built on the way down.

`k`, the size of the burst, is a parameter so that the burst stays inside `deep` and is not hoisted
out as a constant.

-}
deep : Int -> Int -> List Int -> ( Int, List Int, Int )
deep k n down =
    if n == 0 then
        ( 0, [], burst k 0 + List.length down )

    else
        let
            here =
                n :: down

            ( s, xs, b ) =
                deep k (n - 1) here

            h =
                List.head here |> Maybe.withDefault -1
        in
        ( s + h, h :: List.take 2 xs, b )


main =
    let
        ( sum, top, b ) =
            deep 8000000 120000 []

        _ =
            Debug.log "result"
                ("depth: 120000 sum: "
                    ++ String.fromInt sum
                    ++ " burst: "
                    ++ String.fromInt b
                    ++ " head: "
                    ++ String.join "," (List.map String.fromInt top)
                )
    in
    text "done"
