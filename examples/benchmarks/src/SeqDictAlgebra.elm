module SeqDictAlgebra exposing (bench, benchUnionSmall)

{-| Times the operations of eco/system's `SeqDict` that combine two dicts. `DictAlgebra` does the
same work on `Dict`, so the two can be compared at equal sizes.

A `SeqDict` finds a key by its hash and keeps its entries in insertion order. `union` inserts the
entries of its first argument into the second one at a time. `intersect` goes through the entries of
its first argument and rebuilds the dict from those it keeps. `diff` does the same, unless its
second argument is at most an eighth of the size of the first, in which case it removes the keys one
at a time. What `merge` builds is up to the functions given to it, which here insert one entry at a
time.

  - `bench` (seqdict-algebra): `union`, `intersect`, `diff` and `merge` on two large dicts, whose
    keys are the multiples of 2 and the multiples of 3 below `n`. The two share the multiples of 6.
    Here `diff` rebuilds.
  - `benchUnionSmall` (seqdict-union-small): `union` and `diff` of one large dict and many small
    ones. Here `diff` removes keys one at a time, for an `n` of 8 or more.

The checks use figures computed without a `SeqDict`. For `bench` these are the size and the sum of
the values of each result, which follow from the number and the sum of the multiples of 2, 3 and 6.
The order of the entries is not checked. Both workloads are meant for a positive `n`.

-}

import SeqDict exposing (SeqDict)


{-| Returns a dict whose keys are the multiples of `step` from 0 to `n - 1`, for a positive `n`. The
value of each key is the key times `shift`.
-}
multiples : Int -> Int -> Int -> SeqDict Int Int
multiples step shift n =
    SeqDict.fromList (List.map (\k -> ( k, k * shift )) (List.range 0 ((n - 1) // step) |> List.map (\i -> i * step)))


{-| Returns the number of multiples of `step` from 0 to `n - 1`, and their sum, for a positive `n`.
-}
progression : Int -> Int -> ( Int, Int )
progression step n =
    let
        count =
            (n - 1) // step + 1

        -- The even factor is halved before multiplying: `//` gives a 32-bit result in JavaScript.
        sum =
            if modBy 2 count == 0 then
                step * (count // 2) * (count - 1)

            else
                step * count * ((count - 1) // 2)
    in
    ( count, sum )


{-| Returns the sum of the values of a dict.
-}
valueSum : SeqDict Int Int -> Int
valueSum d =
    SeqDict.foldl (\_ v s -> s + v) 0 d


{-| Combines the multiples of 2 and the multiples of 3 below `n` with each of the four operations,
and returns whether the results have the expected sizes and value sums.

A multiple of 2 has itself times `shift` as its value, and a multiple of 3 itself times `shift + 1`.
The expected sums count a multiple of 6 with the first dict's value after `union` and `intersect`,
and with the sum of the two values after `merge`.

-}
pass : Int -> Int -> Bool
pass n shift =
    let
        twos =
            multiples 2 shift n

        threes =
            multiples 3 (shift + 1) n

        ( c2, s2 ) =
            progression 2 n

        ( c3, s3 ) =
            progression 3 n

        ( c6, s6 ) =
            progression 6 n

        union =
            SeqDict.union twos threes

        inter =
            SeqDict.intersect twos threes

        diff =
            SeqDict.diff twos threes

        merged =
            SeqDict.merge
                (\k v acc -> SeqDict.insert k v acc)
                (\k a b acc -> SeqDict.insert k (a + b) acc)
                (\k v acc -> SeqDict.insert k v acc)
                twos
                threes
                SeqDict.empty
    in
    (SeqDict.size union == c2 + c3 - c6)
        && (valueSum union == shift * s2 + (shift + 1) * (s3 - s6))
        && (SeqDict.size inter == c6)
        && (valueSum inter == shift * s6)
        && (SeqDict.size diff == c2 - c6)
        && (valueSum diff == shift * (s2 - s6))
        && (SeqDict.size merged == c2 + c3 - c6)
        && (valueSum merged == shift * s2 + (shift + 1) * s3)


{-| Runs `union`, `intersect`, `diff` and `merge` on two overlapping dicts, for three sets of
values, and returns whether the check passed. The size `n` is the bound below which the keys lie.
-}
bench : Int -> Bool
bench n =
    List.all (pass n) [ 1, 2, 3 ]


{-| Runs 64 rounds that each combine a large dict of `n` keys with small dicts of `n // 64` keys, or
of one key where that is 0, and returns whether the check passed. A round takes the `union` of a
small dict and the large one, which have no key in common, and the `diff` of the large dict and a
small one whose keys it holds. Each round starts from the same large dict, not from the last round's
result.

The check compares the size of each result with the expected one. It looks up the first and last key
of the small dict and the last key of the large one in the union. In the difference it looks up the
first key removed and, where there is one, the key after the last one removed.

-}
benchUnionSmall : Int -> Bool
benchUnionSmall n =
    let
        m =
            max 1 (n // 64)

        big =
            SeqDict.fromList (List.map (\k -> ( k, k )) (List.range 0 (n - 1)))

        round r ok =
            let
                outside =
                    SeqDict.fromList (List.map (\k -> ( k, 2 * k )) (List.range (n + r * m) (n + r * m + m - 1)))

                inside =
                    SeqDict.fromList (List.map (\k -> ( k, 2 * k )) (List.range (modBy n (r * m)) (modBy n (r * m) + m - 1)))

                unioned =
                    SeqDict.union outside big

                diffed =
                    SeqDict.diff big inside

                lo =
                    modBy n (r * m)

                insideCount =
                    min m (n - lo)
            in
            ok
                && (SeqDict.size unioned == n + m)
                && (SeqDict.get (n + r * m) unioned == Just (2 * (n + r * m)))
                && (SeqDict.get (n + r * m + m - 1) unioned == Just (2 * (n + r * m + m - 1)))
                && (SeqDict.get (n - 1) unioned == Just (n - 1))
                && (SeqDict.size diffed == n - insideCount)
                && (SeqDict.get lo diffed == Nothing)
                && (lo + m >= n || SeqDict.get (lo + m) diffed == Just (lo + m))
    in
    List.foldl round True (List.range 0 63)
