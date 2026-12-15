module ListSpans exposing (benchAppend, benchPrependAppend, benchFilterMap, benchFoldr, benchIndexedMap, benchLength, benchMapCons, benchReverse, benchShort, benchTakeDrop)

{-| Workloads for plans/eco-span-05-list.md: the List functions that plan compiles to templates, each
over two equal-length inputs built in two ways, and many short lists.

  - `chunked` is `List.range 1 m`, which eco builds as dense chunks: natively through the scratch-stack
    rewrite of `rangeHelp`'s cons loop (EcoListTemplate Phase 1), on the JVM through the `List.range`
    producer (`eco.runtime.ChunkBuilder.range`, phase 6).
  - `cells` is `m .. 1` built by consing inside a `List.foldl` callback. Natively it is chunked too: the
    compiled foldl is a cons-accumulator loop, which EcoListTemplate Phase 1 rewrites into a
    scratch-stack build (research6 R3, R4 §A.6). On the JVM it is a spine of cons cells (eco-jvmc has
    no such rewrite).

Each workload runs `size` rounds and checks its total against a closed form, or against `Array`
functions, which are not under test here.

-}

import Array


m : Int
m =
    20000


chunked : List Int
chunked =
    List.range 1 m


cells : List Int
cells =
    List.foldl (\x acc -> x :: acc) [] (List.range 1 m)


rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| Pick one of the two inputs by round, so no round's work is the same as the one before. -}
input : Int -> List Int
input r =
    if modBy 2 r == 0 then
        chunked

    else
        cells


{-| `List.indexedMap (\i x -> i + x)`, summed: `m (m - 1) / 2 + m (m + 1) / 2 = m * m` for either input.
-}
benchIndexedMap : Int -> Bool
benchIndexedMap size =
    rounds size (\r -> List.sum (List.indexedMap (\i x -> i + x) (input r))) == size * m * m


{-| `List.filterMap` keeping a third of the elements, summed: `t (t + 1) / 2` with `t = m // 3`.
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


step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


{-| `List.foldr` with an order-dependent step, checked against `Array.foldr` over the same elements.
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


{-| `a ++ b` of the two inputs (in an order that alternates), summed: `m (m + 1)`.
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


{-| `size` rounds of `[ i ] ++ acc` and `[ i, i ] ++ acc` onto a list that starts as `cells`, summed. Each
append copies its left side only, so a round costs O(1) whatever the length of `acc`: a result this short is
cons cells, which do not need the length of `acc` (plans/native-perf-gaps-from-jvm-study.md P3.6, found there).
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


{-| `List.reverse`, its first element and its sum: the head is `m` for `chunked` and `1` for `cells`.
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


{-| `List.take` and `List.drop` of half: the first half of `chunked` and the second half of `cells` are
both `1 .. m / 2`, summing to `h (h + 1) / 2` each.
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


{-| `List.length` of either input, many times per round (a walk with no callback).
-}
benchLength : Int -> Bool
benchLength size =
    rounds size (\r -> List.length (input r) + List.length (input (r + 1))) == size * 2 * m


{-| `List.map` over the cons-cell spine only, to compare with `list-map`'s chunked input. -}
benchMapCons : Int -> Bool
benchMapCons size =
    rounds size (\_ -> List.sum (List.map (\x -> x * 2) cells)) == size * m * (m + 1)


{-| Many short lists, as real programs have: per round, 1,000 lists of 4 to 32 elements
`k + 1 .. k + n`, each mapped, filtered and folded. The sums are closed forms.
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
