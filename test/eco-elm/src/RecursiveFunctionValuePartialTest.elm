module RecursiveFunctionValuePartialTest exposing (main)

{-| A recursive top-level function value applied partially beside another function. `f` has no
parameters of its own: its body chooses a lambda. Inside `f`, the branches of the `if` give the list
`f k` and `dec`, so `h` is one of two functions. `h (x - 9)` was compiled as a direct call of `dec`
and the program printed 100: the call of `f` in its own body did not apply `f`'s lambda-set
signature, so the function it returns was missing from the set of `h` (LSS\_045).
See plans/incremental-front-end-05-skip-global-phase.md, "Correctness fixes as landed".

-}

-- CHECK: b: 158

import Html exposing (text)


inc x =
    x + 1


dec x =
    x - 1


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
