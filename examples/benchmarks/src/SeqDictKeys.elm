module SeqDictKeys exposing (benchCustom, benchInt, benchString, benchTuple)

{-| Times eco/system's `SeqDict`, a dictionary that finds a key by its hash and keeps its entries in
insertion order, with four types of key. `DictKeys` does the same work on `Dict` with the first three,
so the two can be compared at equal sizes.

The work is `n` inserts, `n` lookups, every other one of a key that is present, and a fold over the
values. The keys stand for the same numbers in each workload:

  - `benchInt` (seqdict-int): the `Int`s themselves.
  - `benchString` (seqdict-string): their decimal `String`s.
  - `benchTuple` (seqdict-tuple): `( Int, Int )` pairs.
  - `benchCustom` (seqdict-custom): a custom type, which `Dict` cannot take as a key.

The check compares the sum of the values and the number of lookups that hit with figures computed
without a `SeqDict`. It also compares the order in which the fold meets the values with the order of
insertion, unless `n` is a multiple of 7919. The numbers then repeat, as `keyAt` describes, and the
order is not checked.

-}

import SeqDict exposing (SeqDict)


{-| Returns the number behind the `i`-th key inserted.

7919 is prime, so for `i` from 0 to `n - 1` the results are the numbers from 0 to `n - 1`, each once,
unless `n` is a multiple of 7919. In that case there are only `n / 7919` different results.

-}
keyAt : Int -> Int -> Int
keyAt n i =
    modBy n (i * 7919 + 13)


{-| Returns the value stored under the key for `k`. Different keys can have the same value.
-}
valueOf : Int -> Int
valueOf k =
    modBy 9973 (k * 31)


{-| Returns the number behind the `i`-th key looked up. For an even `i` it is one that was inserted, and
for an odd `i` it is above `n`, so the lookup misses.
-}
lookupAt : Int -> Int -> Int
lookupAt n i =
    if modBy 2 i == 0 then
        keyAt n i

    else
        n + i


{-| Does the work with the keys that `toKey` makes, and returns the sum of the values, the number of
lookups that hit, and whether the fold met the values in insertion order. The last is always `True`
when `n` is a multiple of 7919.
-}
run : (Int -> k) -> Int -> ( Int, Int, Bool )
run toKey n =
    let
        d =
            List.foldl (\i acc -> SeqDict.insert (toKey (keyAt n i)) (valueOf (keyAt n i)) acc) SeqDict.empty (List.range 0 (n - 1))

        hits =
            List.foldl
                (\i acc ->
                    case SeqDict.get (toKey (lookupAt n i)) d of
                        Just _ ->
                            acc + 1

                        Nothing ->
                            acc
                )
                0
                (List.range 0 (n - 1))

        ( sum, _, ordered ) =
            SeqDict.foldl (\_ v ( s, i, ok ) -> ( s + v, i + 1, ok && v == valueOf (keyAt n i) )) ( 0, 0, True ) d
    in
    ( sum, hits, ordered || modBy 7919 n == 0 )


{-| Returns what `run` must return, computed without a `SeqDict`.

The numbers inserted are those from 0 to `n - 1`, unless `n` is a multiple of 7919. In that case they
are generated, sorted and stripped of duplicates. The hits are the lookups with an even `i`.

-}
expected : Int -> ( Int, Int, Bool )
expected n =
    let
        keys =
            if modBy 7919 n /= 0 then
                List.range 0 (n - 1)

            else
                dedupe (List.sort (List.map (keyAt n) (List.range 0 (n - 1))))
    in
    ( List.foldl (\k s -> s + valueOf k) 0 keys, (n + 1) // 2, True )


{-| Returns a sorted list with each number kept once.
-}
dedupe : List Int -> List Int
dedupe sorted =
    case sorted of
        a :: b :: rest ->
            if a == b then
                dedupe (b :: rest)

            else
                a :: dedupe (b :: rest)

        _ ->
            sorted


{-| A key that is not `comparable`, in two shapes. `customKey` decides which numbers get which.

`Cell` holds a number split into its thousands and the rest.

`Label` holds a number's decimal digits.

-}
type Key
    = Cell Int Int
    | Label String


{-| Returns the key for `k`: a `Cell` when `k` is even and a `Label` when it is odd.
-}
customKey : Int -> Key
customKey k =
    if modBy 2 k == 0 then
        Cell (k // 1000) (modBy 1000 k)

    else
        Label (String.fromInt k)


{-| Does `n` inserts and `n` lookups with `Int` keys, and returns whether the check passed.
-}
benchInt : Int -> Bool
benchInt n =
    run identity n == expected n


{-| Does `n` inserts and `n` lookups with decimal `String` keys, and returns whether the check passed.
-}
benchString : Int -> Bool
benchString n =
    run String.fromInt n == expected n


{-| Does `n` inserts and `n` lookups with pairs as keys, each a number split into its thousands and
the rest, and returns whether the check passed.
-}
benchTuple : Int -> Bool
benchTuple n =
    run (\k -> ( k // 1000, modBy 1000 k )) n == expected n


{-| Does `n` inserts and `n` lookups with keys of a custom type, each holding either two `Int`s or a
`String`, and returns whether the check passed.
-}
benchCustom : Int -> Bool
benchCustom n =
    run customKey n == expected n
