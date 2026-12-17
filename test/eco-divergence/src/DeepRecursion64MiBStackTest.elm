module DeepRecursion64MiBStackTest exposing (main)

{-| A non-tail recursion 120,000 calls deep. Each level allocates a cons cell `here` before
its recursive call and reads it after the call returns, so the cell is a GC root in every
frame. At the deepest level `burst` allocates about 250 MB of short-lived strings, which
forces minor collections (2 with the default heap) while the whole stack is live; they move
every `here` cell, so a frame whose stack-map entry the collector misses gives a wrong sum.

Frame sizes of `deep` (eco-boot-native, 2026-12-14): 96 bytes at -O2, 272 bytes at -O0. The
depth needs 11.0 MiB at -O2, more than an 8 MiB main-thread stack, and 31.1 MiB at -O0, half
of the 64 MiB program thread (runtime/src/codegen/eco_entry.cpp; plans/eco-run-jit.md 3.7).
The JIT suite runs it on that thread too (EcoRunner::Options::programThread).
`k` is a parameter so the burst stays inside `deep` (not a hoisted constant).
-}

-- DIVERGENCE: Elm on Node.js overflows its call stack (RangeError) long before this depth; eco runs Elm on a 64 MiB stack
-- CHECK: depth: 120000 sum: 7200060000 burst: 55008896 head: 120000,119999,119998

import Html exposing (text)


{-| The total number of digits of 1..k, allocating one String per number. -}
burst : Int -> Int -> Int
burst k acc =
    if k <= 0 then
        acc

    else
        burst (k - 1) (acc + String.length (String.fromInt k))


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
