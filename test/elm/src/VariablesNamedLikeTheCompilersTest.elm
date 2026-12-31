module VariablesNamedLikeTheCompilersTest exposing (main)

{-| Checks variables with names like those the compiler makes up for its own: `mono_inline_0`, `mono_cse_0`, `x_pi1`, `pair_s0`.

They are ordinary Elm names. Code that the compiler copies or adds next to them must not take one for its own.

-}

-- CHECK: unused: 2
-- CHECK: inlined: 36
-- CHECK: shared: 171
-- CHECK: copied: 161
-- CHECK: split: 115

import Html


unused : Int -> Int
unused d =
    let
        mono_inline_0 =
            1

        a _ =
            1
    in
    d


helper : Int -> Int
helper x =
    let
        y =
            x * x
    in
    y + x


inlined : Int -> Int
inlined mono_inline_1 =
    let
        mono_inline_0 =
            mono_inline_1 + 1

        mono_inline_2 =
            helper mono_inline_0
    in
    mono_inline_2 + helper mono_inline_1 + mono_inline_0


shared : Int -> Int -> Int
shared a mono_cse_1 =
    let
        mono_cse_0 =
            a - 1
    in
    (a * a + mono_cse_1) * (a * a + mono_cse_1) + mono_cse_0


copied : Int -> Int
copied x_pi1 =
    let
        x =
            x_pi1 + 1

        x_pi2 =
            helper x
    in
    helper x_pi2 + x_pi1 + x


split : ( Int, Int ) -> Int -> Int -> Int
split pair pair_s0 pair_s1 =
    if pair_s0 <= 0 then
        Tuple.first pair + pair_s1

    else
        split ( Tuple.second pair, Tuple.first pair + 1 ) (pair_s0 - 1) (pair_s1 + Tuple.first pair)


main : Html.Html msg
main =
    let
        _ =
            Debug.log "unused" (unused 2)

        _ =
            Debug.log "inlined" (inlined 3)

        _ =
            Debug.log "shared" (shared 3 4)

        _ =
            Debug.log "copied" (copied 2)

        _ =
            Debug.log "split" (split ( 1, 2 ) 5 100)
    in
    Html.text ""
