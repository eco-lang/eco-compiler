module SeqSetOps exposing (benchAlgebra, benchDistinct, benchUnionSmall)

{-| Times eco/system's `SeqSet`, a set that finds a member by its hash and keeps its members in
insertion order. The first two workloads mirror `SetDistinct` and `SetAlgebra`, which use `Set`, and
the third mirrors `SeqDictAlgebra.benchUnionSmall`, so each can be compared with its counterpart at
equal sizes.

  - `benchDistinct` (seqset-distinct): builds a set from a list with many duplicates.
  - `benchAlgebra` (seqset-algebra): `union`, `intersect`, `diff` and `filter` on large sets, the
    multiples of 2 and the multiples of 3 below `n`.
  - `benchUnionSmall` (seqset-union-small): `union` and `diff` of one large set and many small ones.

The checks use figures computed without a `SeqSet`. `benchDistinct` also checks the order of the
members; the other two do not. `benchAlgebra` and `benchUnionSmall` are meant for a positive `n`.

-}

import Array
import SeqSet exposing (SeqSet)



-- DISTINCT


{-| Returns the pseudo-random number that follows `seed`. For a `seed` from 1 to 2147483646 the
result is in that range too.
-}
next : Int -> Int
next seed =
    modBy 2147483647 (seed * 16807)


{-| Returns `n` pseudo-random numbers from 0 to `n // 3 - 1`, or `n` zeros where `n // 3` is 0. The
same `n` gives the same list.
-}
values : Int -> List Int
values n =
    let
        range =
            max 1 (n // 3)

        go i seed acc =
            if i <= 0 then
                List.reverse acc

            else
                let
                    s =
                        next seed
                in
                go (i - 1) s (modBy range s :: acc)
    in
    go n 1 []


{-| Builds a set from the `n` numbers of `values`, takes its size and its members, and returns
whether the check passed. For an `n` of 3 or more, at least two thirds of the inserts find the
member already present.

The check finds the position at which each number first occurs in the list, using an `Array` in
place of a set. From that it gets the number of distinct numbers and their sum, which must be those
of the set. The members must also come out in the order of their first occurrence.

-}
benchDistinct : Int -> Bool
benchDistinct n =
    let
        range =
            max 1 (n // 3)

        distinct =
            SeqSet.fromList (values n)

        -- each value's first position in the sequence, or -1
        firstSeen =
            List.foldl
                (\v ( i, a ) ->
                    if Array.get v a == Just -1 then
                        ( i + 1, Array.set v i a )

                    else
                        ( i + 1, a )
                )
                ( 0, Array.repeat range -1 )
                (values n)
                |> Tuple.second

        ( count, sum ) =
            Array.foldl
                (\first ( i, ( c, s ) ) ->
                    if first >= 0 then
                        ( i + 1, ( c + 1, s + i ) )

                    else
                        ( i + 1, ( c, s ) )
                )
                ( 0, ( 0, 0 ) )
                firstSeen
                |> Tuple.second

        members =
            SeqSet.toList distinct

        -- first positions must rise along the members
        ( _, ordered ) =
            List.foldl
                (\v ( prev, ok ) ->
                    let
                        first =
                            Maybe.withDefault -1 (Array.get v firstSeen)
                    in
                    ( first, ok && first > prev )
                )
                ( -1, True )
                members
    in
    (SeqSet.size distinct == count) && (List.sum members == sum) && ordered



-- ALGEBRA


{-| Returns the set of the multiples of `step` from 0 to `n - 1`, for a positive `n`.
-}
multiples : Int -> Int -> SeqSet Int
multiples step n =
    SeqSet.fromList (List.map (\i -> i * step) (List.range 0 ((n - 1) // step)))


{-| Returns the number of multiples of `step` from 0 to `n - 1`, and their sum, for a positive `n`.
-}
progression : Int -> Int -> ( Int, Int )
progression step n =
    let
        count =
            (n - 1) // step + 1

        sum =
            if modBy 2 count == 0 then
                step * (count // 2) * (count - 1)

            else
                step * count * ((count - 1) // 2)
    in
    ( count, sum )


{-| Returns the sum of the members of a set.
-}
total : SeqSet Int -> Int
total s =
    SeqSet.foldl (+) 0 s


{-| Combines the multiples of 2 and the multiples of 3 below `n` with `union`, `intersect` and
`diff`, keeps only the multiples of 4 of the first set with `filter`, and returns whether the
results have the expected sizes and sums. The second argument is not used.
-}
pass : Int -> Int -> Bool
pass n _ =
    let
        twos =
            multiples 2 n

        threes =
            multiples 3 n

        ( c2, s2 ) =
            progression 2 n

        ( c3, s3 ) =
            progression 3 n

        ( c6, s6 ) =
            progression 6 n

        ( c4, s4 ) =
            progression 4 n

        union =
            SeqSet.union twos threes

        inter =
            SeqSet.intersect twos threes

        diff =
            SeqSet.diff twos threes

        fours =
            SeqSet.filter (\x -> modBy 4 x == 0) twos
    in
    (SeqSet.size union == c2 + c3 - c6)
        && (total union == s2 + s3 - s6)
        && (SeqSet.size inter == c6)
        && (total inter == s6)
        && (SeqSet.size diff == c2 - c6)
        && (total diff == s2 - s6)
        && (SeqSet.size fours == c4)
        && (total fours == s4)


{-| Runs `union`, `intersect`, `diff` and `filter` on sets of multiples below `n`, three times with
the same members, and returns whether the check passed. The check compares the size and the sum of
each result with figures that follow from the number and the sum of the multiples of 2, 3, 4 and 6.
-}
benchAlgebra : Int -> Bool
benchAlgebra n =
    List.all (pass n) [ 1, 2, 3 ]



-- UNION SMALL


{-| Runs 64 rounds that each combine a large set of `n` members with small sets of `n // 64`
members, or of one member where that is 0, and returns whether the check passed. A round takes the
`union` of a small set and the large one, which have no member in common, and the `diff` of the
large set and a small one whose members it holds. Each round starts from the same large set, not
from the last round's result.

The check compares the size of each result with the expected one. It looks for the first member of
the small set and the last member of the large one in the union. In the difference it looks for the
first member removed and, where there is one, the member after the last one removed.

-}
benchUnionSmall : Int -> Bool
benchUnionSmall n =
    let
        m =
            max 1 (n // 64)

        big =
            SeqSet.fromList (List.range 0 (n - 1))

        round r ok =
            let
                lo =
                    modBy n (r * m)

                insideCount =
                    min m (n - lo)

                unioned =
                    SeqSet.union (SeqSet.fromList (List.range (n + r * m) (n + r * m + m - 1))) big

                diffed =
                    SeqSet.diff big (SeqSet.fromList (List.range lo (lo + m - 1)))
            in
            ok
                && (SeqSet.size unioned == n + m)
                && SeqSet.member (n + r * m) unioned
                && SeqSet.member (n - 1) unioned
                && (SeqSet.size diffed == n - insideCount)
                && not (SeqSet.member lo diffed)
                && (lo + m >= n || SeqSet.member (lo + m) diffed)
    in
    List.foldl round True (List.range 0 63)
