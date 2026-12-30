module ListSpans exposing (benchAppend, benchPrependAppend, benchFilterMap, benchFoldr, benchIndexedMap, benchLength, benchMapCons, benchReverse, benchShort, benchTakeDrop)

{-| These workloads time `List` functions over long lists built in two ways, and over many short
lists. Each takes a number of rounds, or of appends in `benchPrependAppend`, and returns whether its
total was right.

How a list was built can decide how it is laid out in memory, as dense chunks or as a chain of cons
cells, and so how fast it is to walk. There are therefore two long inputs with the same elements in
opposite orders: `chunked` is a `List.range`, and `cells` is built by consing inside a `List.foldl`.
The names do not promise that the two are laid out differently.

Some workloads use `chunked` in even rounds and `cells` in odd ones. `benchAppend` and `benchLength`
use both in every round. `benchMapCons` maps only `cells`, `benchPrependAppend` extends it, and
`benchShort` makes lists of its own.

The expected totals are closed forms, except in `benchFoldr`, which compares with `Array.foldr`.

-}

import Array


{-| The number of elements in each long input. It is even, so that an input has two equal halves.
-}
m : Int
m =
    20000


{-| The Ints from 1 up to `m`, built by `List.range`.
-}
chunked : List Int
chunked =
    List.range 1 m


{-| The Ints from `m` down to 1, built by consing.
-}
cells : List Int
cells =
    List.foldl (\x acc -> x :: acc) [] (List.range 1 m)


{-| Returns the sum of `f r` for each round `r` from 1 to `size`.
-}
rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| Returns the long input for round `r`: `chunked` when `r` is even, `cells` when it is odd.
-}
input : Int -> List Int
input r =
    if modBy 2 r == 0 then
        chunked

    else
        cells


{-| Adds each element's index to it with `List.indexedMap`, and sums the result. The sum is
`m (m - 1) / 2 + m (m + 1) / 2 = m * m` for either input.
-}
benchIndexedMap : Int -> Bool
benchIndexedMap size =
    rounds size (\r -> List.sum (List.indexedMap (\i x -> i + x) (input r))) == size * m * m


{-| Keeps the multiples of 3 with `List.filterMap`, each divided by 3, and sums them. The sum is
`t (t + 1) / 2` with `t = m // 3`.
-}
benchFilterMap : Int -> Bool
benchFilterMap size =
    let
        t =
            m // 3
    in
    rounds size
        (\r ->
            List.sum
                (List.filterMap
                    (\x ->
                        if modBy 3 x == 0 then
                            Just (x // 3)

                        else
                            Nothing
                    )
                    (input r)
                )
        )
        == size * (t * (t + 1) // 2)


{-| Combines `x` with `acc` in a way that depends on the order in which elements are folded.
-}
step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


{-| Folds an input with `List.foldr` and an order-dependent step, and checks that the differences
from `Array.foldr` over the same elements add up to 0.
-}
benchFoldr : Int -> Bool
benchFoldr size =
    let
        want r =
            Array.foldr step 7 (Array.fromList (input r))

        wantEven =
            want 0

        wantOdd =
            want 1
    in
    rounds size
        (\r ->
            List.foldr step 7 (input r)
                - (if modBy 2 r == 0 then
                    wantEven

                   else
                    wantOdd
                  )
        )
        == 0


{-| Appends the two inputs with `++`, in an order that alternates, and sums the result. The sum is
`m (m + 1)`.
-}
benchAppend : Int -> Bool
benchAppend size =
    rounds size
        (\r ->
            if modBy 2 r == 0 then
                List.sum (chunked ++ cells)

            else
                List.sum (cells ++ chunked)
        )
        == size * m * (m + 1)


{-| Extends `cells` at the front `size` times with `++`, by `[ i ]` when `i` is even and by
`[ i, i ]` when it is odd, and sums the final list. In each append the left operand is short and the
right one long.
-}
benchPrependAppend : Int -> Bool
benchPrependAppend size =
    let
        go i acc =
            if i > size then
                acc

            else if modBy 2 i == 0 then
                go (i + 1) ([ i ] ++ acc)

            else
                go (i + 1) ([ i, i ] ++ acc)

        odd =
            (size + 1) // 2

        even =
            size // 2
    in
    List.sum (go 1 cells)
        == (m * (m + 1) // 2) + even * (even + 1) + 2 * odd * odd


{-| Reverses an input with `List.reverse` and sums the result.
-}
benchReverse : Int -> Bool
benchReverse size =
    rounds size
        (\r ->
            case List.reverse (input r) of
                x :: rest ->
                    x + List.sum rest

                [] ->
                    0
        )
        == size * (m * (m + 1) // 2)


{-| Takes the first half of `chunked` with `List.take`, or drops the first half of `cells` with
`List.drop`, in alternate rounds, and sums the result. Either way it holds the Ints from
1 to `m / 2`.
-}
benchTakeDrop : Int -> Bool
benchTakeDrop size =
    let
        h =
            m // 2
    in
    rounds size
        (\r ->
            if modBy 2 r == 0 then
                List.sum (List.take h chunked)

            else
                List.sum (List.drop h cells)
        )
        == size * (h * (h + 1) // 2)


{-| Measures both inputs with `List.length` in each round.
-}
benchLength : Int -> Bool
benchLength size =
    rounds size (\r -> List.length (input r) + List.length (input (r + 1))) == size * 2 * m


{-| Doubles the elements of `cells` with `List.map` and sums the result.
-}
benchMapCons : Int -> Bool
benchMapCons size =
    rounds size (\_ -> List.sum (List.map (\x -> x * 2) cells)) == size * m * (m + 1)


{-| Maps, filters and folds 1,000 short lists in each round. A list holds 4 to 32 consecutive Ints.
The expected results are closed forms.
-}
benchShort : Int -> Bool
benchShort size =
    let
        one k =
            let
                a =
                    k + 1

                b =
                    k + 4 + modBy 29 k

                l =
                    List.range a b

                n =
                    b - a + 1
            in
            List.sum (List.map (\x -> x * 2) l)
                + List.length (List.filter (\x -> modBy 2 x == 0) l)
                + List.foldl (\x acc -> acc + x) 0 l
                - (2 * (n * a + n * (n - 1) // 2) + (b // 2 - (a - 1) // 2) + (n * a + n * (n - 1) // 2))
    in
    rounds size (\r -> List.foldl (\k acc -> acc + one (k + r)) 0 (List.range 0 999)) == 0
