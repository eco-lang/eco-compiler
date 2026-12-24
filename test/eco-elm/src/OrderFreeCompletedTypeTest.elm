module OrderFreeCompletedTypeTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is a top-level function value, `f`, that has no parameters of its own and picks a lambda
by a condition. It is applied to one of its two arguments beside `dec` in a list, so what is called
is one of two functions. `f` also calls itself, and calls the ordinary function `g` directly.

The program is meant to catch `f` being translated again, in some orders, from a stored type that
was widened when its specialization was completed. The direct calls of `g` would then become calls
of an unknown function.

-}

-- CHECK: b: [11,14]
-- CHECK: a: [5,5]

import Html exposing (text)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Applies `k` twice.
-}
g : (Int -> Int) -> Int -> Int
g k x =
    k (k x)


{-| Applies `k` twice, first taking 50 at a time from an `x` above 40.
-}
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


{-| Applies `f inc`, and a function chosen by `n > 2`, to `n`.
-}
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


{-| Applies `dec`, and a function chosen by `n > 3`, to twice `n`.
-}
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
