module RecursiveFunctionValuePartialTest exposing (main)

{-| A top-level function value that partially applies itself must not lose a function that it can
return.

`f` has no parameters of its own: its body returns a lambda. Inside that lambda, `h` is one of two
functions, `f k` or `dec`, taken from a list. If the compiler overlooks the function that `f`
returns to itself, it takes `h` to be `dec` alone and calls that directly, and the program prints
100, not 158.

-}

-- CHECK: b: 158

import Html exposing (text)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Applies `k` twice to an `x` of 40 or less; for one above 40 sums what `f k` and a function
chosen by `x > 60` give for `x - 9`.
-}
f : (Int -> Int) -> Int -> Int
f =
    let
        y =
            String.length "abc"
    in
    \k x ->
        if x > 40 then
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

        else
            k (k x)


main =
    text (Debug.toString (Debug.log "b" (f inc (String.length "abcdef" * 10))))
