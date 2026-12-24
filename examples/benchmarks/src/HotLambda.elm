module HotLambda exposing (bench)

{-| Times a function that is called often and passes on functions that capture nothing, meaning
that they use no variable of the function they are written in. Such a function is the same at every
call, so its value need not be made again each time.

The workload calls a small function `n` times. Each call passes three such functions to
`List.map`, `List.filter` and `List.foldl`, in a pipeline that starts from a list of three
elements. The total is checked against a closed form.

-}


{-| Returns the sum of `3x` for the `x` in `i .. i+2` that are not multiples of 5.
-}
small : Int -> Int
small i =
    [ i, i + 1, i + 2 ]
        |> List.map (\x -> x * 3)
        |> List.filter (\x -> modBy 5 x /= 0)
        |> List.foldl (\x acc -> x + acc) 0


{-| Returns the sum of `small i` for `i` in `0 .. n-1`, computed by formula. `n` must not be
negative.
-}
expected : Int -> Int
expected n =
    let
        sumThrees : Int -> Int
        sumThrees k =
            -- The sum of 3x over 0 <= x < k with x not a multiple of 5.
            let
                all =
                    3 * pairs k

                fives =
                    (k + 4) // 5

                multiples =
                    15 * pairs fives
            in
            all - multiples
    in
    -- Every x in 0 .. n+1 is first counted three times, for the calls i = x-2, x-1 and x. The calls
    -- outside 0 .. n-1 are then taken off: two for x = 0 and x = n+1, one for x = 1 and x = n.
    3 * sumThrees (n + 2)
        - 2 * term 0
        - term 1
        - term n
        - 2 * term (n + 1)


{-| Returns `k(k-1)/2`, the sum of `0 .. k-1`.

The even factor is halved before the multiplication, because `//` truncates its result to 32 bits
in JavaScript.

-}
pairs : Int -> Int
pairs k =
    if modBy 2 k == 0 then
        (k // 2) * (k - 1)

    else
        k * ((k - 1) // 2)


{-| Returns what `x` adds to each call of `small` that includes it: `3x`, or 0 for a multiple of 5.
-}
term : Int -> Int
term x =
    if modBy 5 x == 0 then
        0

    else
        3 * x


{-| Adds up `small i` for `i` in `0 .. n-1` and returns whether the total is the expected one.
-}
bench : Int -> Bool
bench n =
    let
        go : Int -> Int -> Int
        go i acc =
            if i >= n then
                acc

            else
                go (i + 1) (acc + small i)
    in
    go 0 0 == expected n
