module SeqLargeKeys exposing (benchBuiltKeys, benchCollide, benchIntern, benchLongKey, benchLongKeyReuse, benchMultiLookup, benchPrefixKey, benchPrefixKeyFresh, benchSetPrefixRounds)

{-| Times eco/system's `SeqDict` and `SeqSet` with keys that are large. Both find a key by its hash
and then compare it with `==`, so a large key costs time when it is hashed and when it is compared.
How much depends on whether a String or a tree is hashed again each time it is used, and the
workloads differ in how often the same key comes back and in whether it is the same object.

The first three have keys from `TypeKeys`, which are type trees or Strings that spell one out:

  - `benchLongKey` (seqdict-longkey): the work of `TypeKeys.benchDictLongKey`, with Strings of about
    190 characters that are built again for each lookup.
  - `benchLongKeyReuse` (seqdict-longkey-reuse): such Strings, built once and looked up several
    times.
  - `benchIntern` (seqdict-intern): the interning of `TypeKeys.benchInternCached`, with the type
    trees themselves as keys.

Four have Strings that share a long prefix, made by `StringCompare.prefixKey`:

  - `benchPrefixKey` (seqdict-prefixkey): keys of 2,000 characters, built once and looked up several
    times.
  - `benchPrefixKeyFresh` (seqdict-prefixkey-fresh): the same keys, built again for each lookup.
  - `benchCollide` (seqdict-collide): keys of 4,200 characters that differ only after the first
    4,100. A hash that read only the first 4,096 would be the same for all of them, and each lookup
    would then have to compare the key with many others.
  - `benchSetPrefixRounds` (seqset-prefixkey-rounds): keys of 500 characters in a `SeqSet`, built
    once and looked up many times.

The other two are about hashes that can be shared:

  - `benchMultiLookup` (seqdict-multi-lookup): several operations with the same key in one function,
    which need not hash the key, a type tree, more than once.
  - `benchBuiltKeys` (seqdict-built-keys): keys joined from long Strings that are themselves keys of
    a `SeqSet`. A runtime that keeps the hash of a String with it can work out the hash of such a
    key from those of its parts.

A workload takes a size and returns whether its check passed. The checks compare sizes, numbers of
hits and sums of values with figures computed by formula, except in `benchIntern`, which is checked
as `TypeKeys.internBenchWith` describes. The workloads whose keys come from `permutation` are meant
for sizes that are not a multiple of 7919.

-}

import Array
import SeqDict exposing (SeqDict)
import SeqSet
import StringCompare
import TypeKeys exposing (Ty)


{-| Builds a `SeqDict` of `n` entries keyed by Strings of about 190 characters, then does `n`
lookups, of which every second one misses. The String for a missing key differs from one that is
present only in the number at its end. The keys are built again for the lookups.

It checks the size, the number of hits and the sum of the values.

-}
benchLongKey : Int -> Bool
benchLongKey n =
    let
        codes =
            Array.fromList (TypeKeys.drawCodes 20 n)

        codeAt j =
            Maybe.withDefault 0 (Array.get j codes)

        d =
            List.foldl (\j acc -> SeqDict.insert (TypeKeys.longKey 20 (codeAt j) j) j acc) SeqDict.empty (List.range 0 (n - 1))

        hits =
            List.foldl
                (\j acc ->
                    let
                        tag =
                            if modBy 2 j == 0 then
                                j

                            else
                                j + n
                    in
                    case SeqDict.get (TypeKeys.longKey 20 (codeAt j) tag) d of
                        Just _ ->
                            acc + 1

                        Nothing ->
                            acc
                )
                0
                (List.range 0 (n - 1))
    in
    (SeqDict.size d == n)
        && (hits == (n + 1) // 2)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)


{-| How many times the workloads that repeat their lookups go over the keys, except
`benchSetPrefixRounds`.
-}
rounds : Int
rounds =
    4


{-| Builds `n` keys as `benchLongKey` does, and for each an absent one that differs only in the
number at its end. It then looks up all of them `rounds` times, using the same String objects each
time.

It checks the size, the number of hits and the sum of the values.

-}
benchLongKeyReuse : Int -> Bool
benchLongKeyReuse n =
    let
        codes =
            TypeKeys.drawCodes 20 n

        present =
            List.indexedMap (\j code -> TypeKeys.longKey 20 code j) codes

        absent =
            List.indexedMap (\j code -> TypeKeys.longKey 20 code (j + n)) codes

        d =
            List.foldl (\( j, key ) acc -> SeqDict.insert key j acc) SeqDict.empty (List.indexedMap Tuple.pair present)

        count keys =
            List.foldl
                (\key acc ->
                    if SeqDict.member key d then
                        acc + 1

                    else
                        acc
                )
                0
                keys

        hits =
            List.foldl (\_ acc -> acc + count present + count absent) 0 (List.range 1 rounds)
    in
    (SeqDict.size d == n)
        && (hits == rounds * n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)


{-| Looks `node` up in a table that maps each node to its canonical copy. Returns that copy, or
`node` itself after adding it to the table. The `Bool` says whether `node` was added.
-}
probe : Ty -> SeqDict Ty Ty -> ( Ty, Bool, SeqDict Ty Ty )
probe node d =
    case SeqDict.get node d of
        Just canon ->
            ( canon, False, d )

        Nothing ->
            ( node, True, SeqDict.insert node node d )


{-| Interns `n` generated types in a `SeqDict`, that is, keeps one canonical copy of each distinct
type tree. The result is checked as `TypeKeys.internBenchWith` describes.
-}
benchIntern : Int -> Bool
benchIntern n =
    TypeKeys.internBenchWith probe SeqDict.empty n


{-| Builds a dict of the keys that `StringCompare.prefixKey` makes from `prefix` and each of
`codes`, with the code as the value.
-}
prefixDict : String -> List Int -> SeqDict String Int
prefixDict prefix codes =
    List.foldl (\code acc -> SeqDict.insert (StringCompare.prefixKey prefix code) code acc) SeqDict.empty codes


{-| Returns the numbers from 0 to `n - 1` in a shuffled order. When `n` is a positive multiple of
7919, a prime, numbers are missing and others are repeated instead.
-}
permutation : Int -> List Int
permutation n =
    List.map (\i -> modBy n (i * 7919 + 13)) (List.range 0 (n - 1))


{-| Returns `acc` plus the number of `keys` that are in `d`.
-}
countMembers : SeqDict String Int -> List String -> Int -> Int
countMembers d keys acc =
    List.foldl
        (\key c ->
            if SeqDict.member key d then
                c + 1

            else
                c
        )
        acc
        keys


{-| Builds a `SeqDict` of `n` entries whose keys have 2,000 characters and differ in the last six,
and as many absent keys of the same form. It then looks up all of them `rounds` times, using the
same String objects each time.

It checks the size, the number of hits and the sum of the values.

-}
benchPrefixKey : Int -> Bool
benchPrefixKey n =
    let
        prefix =
            StringCompare.prefixOf 2000

        codes =
            permutation n

        present =
            List.map (StringCompare.prefixKey prefix) codes

        absent =
            List.map (\code -> StringCompare.prefixKey prefix (code + n)) codes

        d =
            List.foldl (\( code, key ) acc -> SeqDict.insert key code acc) SeqDict.empty (List.map2 Tuple.pair codes present)

        hits =
            List.foldl (\_ acc -> countMembers d absent (countMembers d present acc)) 0 (List.range 1 rounds)
    in
    (SeqDict.size d == n)
        && (hits == rounds * n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)


{-| Does the inserts of `benchPrefixKey` and then its lookups in another order, and builds the key
again for each lookup.

It checks the size, the number of hits and the sum of the values.

-}
benchPrefixKeyFresh : Int -> Bool
benchPrefixKeyFresh n =
    let
        prefix =
            StringCompare.prefixOf 2000

        codes =
            permutation n

        d =
            prefixDict prefix codes

        hits =
            List.foldl
                (\_ acc ->
                    List.foldl
                        (\code c ->
                            let
                                c1 =
                                    if SeqDict.member (StringCompare.prefixKey prefix code) d then
                                        c + 1

                                    else
                                        c
                            in
                            if SeqDict.member (StringCompare.prefixKey prefix (code + n)) d then
                                c1 + 1

                            else
                                c1
                        )
                        acc
                        codes
                )
                0
                (List.range 1 rounds)
    in
    (SeqDict.size d == n)
        && (hits == rounds * n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)


{-| Builds a `SeqDict` of `n` entries whose keys have 4,200 characters: a prefix of 4,100 that they
share, the part that differs, and 93 more that they share. It then looks up each key once, and as
many absent keys of the same form.

It checks the size, the number of hits and the sum of the values.

-}
benchCollide : Int -> Bool
benchCollide n =
    let
        prefix =
            StringCompare.prefixOf 4107

        tail code =
            StringCompare.prefixKey prefix code ++ String.repeat 93 "z"

        codes =
            permutation n

        d =
            List.foldl (\code acc -> SeqDict.insert (tail code) code acc) SeqDict.empty codes

        hits =
            countMembers d (List.map (\code -> tail (code + n)) codes) (countMembers d (List.map tail codes) 0)
    in
    (SeqDict.size d == n)
        && (hits == n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)


{-| Uses each of `n` distinct type trees as a key several times in one function.

Three dicts hold every second, third and fifth key. For each key the function asks with `member`
whether it is in all three, stopping at the first that lacks it. It then does a `get` in a fourth
dict, which starts as the first of the three, and an `insert` if the key is not there.

It checks the number of keys found in all three, and the size and the sum of the values of the
fourth dict, which ends up with every key.

-}
benchMultiLookup : Int -> Bool
benchMultiLookup n =
    let
        -- 64,000,000 is 20 ^ 6, which has no factor in common with 7919, so for `i` below it the codes
        -- are distinct, and so are the trees.
        keyOf i =
            TypeKeys.topOfCode 20 (modBy 64000000 (i * 7919 + 13))

        indexed =
            List.map (\i -> ( i, keyOf i )) (List.range 0 (n - 1))

        every m =
            List.foldl
                (\( i, k ) acc ->
                    if modBy m i == 0 then
                        SeqDict.insert k i acc

                    else
                        acc
                )
                SeqDict.empty
                indexed

        d1 =
            every 2

        d2 =
            every 3

        d3 =
            every 5

        ( hits, all ) =
            List.foldl
                (\( i, k ) ( h, d ) ->
                    ( if SeqDict.member k d1 && SeqDict.member k d2 && SeqDict.member k d3 then
                        h + 1

                      else
                        h
                    , case SeqDict.get k d of
                        Just _ ->
                            d

                        Nothing ->
                            SeqDict.insert k i d
                    )
                )
                ( 0, d1 )
                indexed
    in
    (hits == (n + 29) // 30)
        && (SeqDict.size all == n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 all == TypeKeys.triangle n)


{-| How many times `benchSetPrefixRounds` goes over its keys.
-}
setRounds : Int
setRounds =
    32


{-| Builds a `SeqSet` of `n` keys that have 500 characters and differ in the last six, and as many
absent keys of the same form. It then looks up all of them `setRounds` times, using the same String
objects each time.

It checks the size and the number of hits.

-}
benchSetPrefixRounds : Int -> Bool
benchSetPrefixRounds n =
    let
        prefix =
            StringCompare.prefixOf 500

        codes =
            permutation n

        present =
            List.map (StringCompare.prefixKey prefix) codes

        absent =
            List.map (\code -> StringCompare.prefixKey prefix (code + n)) codes

        set =
            List.foldl SeqSet.insert SeqSet.empty present

        count keys acc =
            List.foldl
                (\key c ->
                    if SeqSet.member key set then
                        c + 1

                    else
                        c
                )
                acc
                keys

        hits =
            List.foldl (\_ acc -> count absent (count present acc)) 0 (List.range 1 setRounds)
    in
    (SeqSet.size set == n) && (hits == setRounds * n)


{-| Builds a `SeqDict` of `n` entries whose keys are joined from a prefix of 993 characters, one of
16 middles of 400 characters, and a number. The prefix and the middles are also put in a `SeqSet`.
It then looks up each key, and as many absent ones of the same form, `rounds` times, joining the key
again for each lookup.

It checks the sizes of the set and the dict, the number of hits and the sum of the values.

-}
benchBuiltKeys : Int -> Bool
benchBuiltKeys n =
    let
        prefix =
            StringCompare.prefixOf 1000

        middles =
            Array.fromList (List.map (\m -> String.repeat 100 (String.fromInt (1000 + m))) (List.range 0 15))

        middleAt i =
            Maybe.withDefault "" (Array.get (modBy 16 i) middles)

        parts =
            Array.foldl SeqSet.insert (SeqSet.insert prefix SeqSet.empty) middles

        key i =
            prefix ++ middleAt i ++ String.fromInt i

        codes =
            permutation n

        d =
            List.foldl (\c acc -> SeqDict.insert (key c) c acc) SeqDict.empty codes

        hits =
            List.foldl
                (\_ acc ->
                    List.foldl
                        (\code c ->
                            let
                                c1 =
                                    if SeqDict.member (key code) d then
                                        c + 1

                                    else
                                        c
                            in
                            if SeqDict.member (key (code + n)) d then
                                c1 + 1

                            else
                                c1
                        )
                        acc
                        codes
                )
                0
                (List.range 1 rounds)
    in
    (SeqSet.size parts == 17)
        && (SeqDict.size d == n)
        && (hits == rounds * n)
        && (SeqDict.foldl (\_ v s -> s + v) 0 d == TypeKeys.triangle n)
