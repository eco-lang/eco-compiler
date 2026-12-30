module KernelCallbacks exposing (bench)

{-| Times library functions that call a function given to them: `List.sortBy` on a record field,
`Array.initialize`, `Array.map`, `Array.foldl` and `List.map2`. The functions given do one small
operation each or none, so that the cost of calling them shows.
-}

import Array


{-| An element of the list to sort. `key` is what it is sorted by, and `payload` is its position
before the sort, which no check reads.
-}
type alias Item =
    { key : Int, payload : Int }


{-| Runs each of these library functions over `n` elements and returns whether every check passed.

The sorted keys must be `0 .. n-1`. They start as a permutation of those numbers unless `n` is a
multiple of 7919, so at a positive multiple the check fails. The two array sums must be
`n(n-1)/2` and twice that. The sum of the `List.map2` products must equal the same sum made with
`List.foldl` alone.

-}
bench : Int -> Bool
bench n =
    let
        items : List Item
        items =
            List.map (\i -> { key = modBy n (i * 7919 + 13), payload = i }) (List.range 0 (n - 1))

        sorted =
            List.sortBy .key items

        sortedOk =
            List.map .key sorted == List.range 0 (n - 1)

        arr =
            Array.initialize n (\i -> i)

        sum1 =
            Array.foldl (\x acc -> x + acc) 0 arr

        sum2 =
            Array.foldl (\x acc -> x + acc) 0 (Array.map (\x -> x * 2) arr)

        xs =
            List.range 0 (n - 1)

        squares =
            List.sum (List.map2 (\a b -> a * b) xs xs)

        -- The even factor is halved first: `//` truncates its result to 32 bits in JavaScript.
        pairs =
            if modBy 2 n == 0 then
                (n // 2) * (n - 1)

            else
                n * ((n - 1) // 2)
    in
    sortedOk
        && (sum1 == pairs)
        && (sum2 == 2 * pairs)
        && (squares == List.foldl (\x acc -> acc + x * x) 0 xs)
