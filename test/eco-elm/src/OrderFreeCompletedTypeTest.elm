module OrderFreeCompletedTypeTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

`f` is a top-level function value chosen by a condition, applied partially beside `dec`. Completing
its specialization widens its stored type; before the fix a later demand at the same key then had it
translated again from that wider type, and direct calls to `g` became unknown calls, in some work
orders.

-}

-- CHECK: b: [11,14]
-- CHECK: a: [5,5]

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


g : (Int -> Int) -> Int -> Int
g k x =
    k (k x)


f : (Int -> Int) -> Int -> Int
f =
    if String.length "abc" > 2 then
        \k x ->
            if x > 40 then
                f k (x - 50)

            else
                g k x

    else
        \k x -> g k (x + 1)


p1 n =
    List.map (\h -> h n)
        (List.map
            (\flg ->
                if flg then
                    f inc

                else
                    dec
            )
            [ True, n > 2 ]
        )


p2 n =
    List.map (\h -> h (n * 2))
        (List.map
            (\flg ->
                if flg then
                    f inc

                else
                    dec
            )
            [ False, n > 3 ]
        )


main =
    let
        q s =
            String.length s

        a =
            Debug.log "a" (p1 (q "abc"))

        b =
            Debug.log "b" (p2 (q "abcdef"))
    in
    text (Debug.toString ( a, b ))
