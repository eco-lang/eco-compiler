module OrderFreeCompletedTypeCycleSelfTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

As OrderFreeCompletedTypeCycleArgTest where one of them also partially applies itself.

-}

-- CHECK: b: 268704
-- CHECK: a: 10

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


f : (Int -> Int) -> Int -> Int
f =
    if String.length "abc" > 2 then
        \k x ->
            if x > 40 then
                List.sum
                    (List.map (\h -> h (x - 9))
                        (List.map
                            (\flg ->
                                if flg then
                                    g k

                                else
                                    dec
                            )
                            [ True, x > 60 ]
                        )
                    )

            else
                k (k x)

    else
        \k x -> k (x + 1)


g : (Int -> Int) -> Int -> Int
g =
    if String.length "abcd" > 2 then
        \k x ->
            if x > 30 then
                List.sum
                    (List.map (\h -> h (x - 9))
                        (List.map
                            (\flg ->
                                if flg then
                                    f k

                                else
                                    dec
                            )
                            [ True, x > 60 ]
                        )
                    )
                    + List.sum
                        (List.map (\h -> h (x - 19))
                            (List.map
                                (\flg ->
                                    if flg then
                                        g k

                                    else
                                        dec
                                )
                                [ True, x > 60 ]
                            )
                        )

            else
                k (k x)

    else
        \k x -> k (x + 2)


p1 n =
    List.sum
        (List.map (\h -> h n)
            (List.map
                (\flg ->
                    if flg then
                        f inc

                    else
                        dec
                )
                [ True, n > 2 ]
            )
        )


p2 n =
    List.sum
        (List.map (\h -> h (n * 2))
            (List.map
                (\flg ->
                    if flg then
                        f inc

                    else
                        dec
                )
                [ True, n > 3 ]
            )
        )


main =
    let
        a =
            Debug.log "a" (p1 (String.length "abc"))

        b =
            Debug.log "b" (p2 (String.length "abcdef" * 10))
    in
    text (Debug.toString ( a, b ))
