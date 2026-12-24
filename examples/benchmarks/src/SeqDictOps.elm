module SeqDictOps exposing (benchChurn, benchEquality, benchIterate, benchSmall, benchUpdate)

{-| Times work on eco/system's `SeqDict` other than the inserts and lookups in one large dict that
`SeqDictKeys` times: removal, updates of keys already present, iteration, many small dicts and
equality.

A `SeqDict` reaches its entries through two structures. A hash trie finds the entry of a key, and
the order array holds the entries in insertion order. A removal leaves a hole in the order array,
and a later removal compacts the array when fewer than half of its slots hold an entry.

  - `benchChurn` (seqdict-churn): inserts and removals that keep a fixed number of the newest keys.
    Both structures change at each step, and with enough steps the order array is compacted.
  - `benchUpdate` (seqdict-update): `SeqDict.update` with few different keys.
  - `benchIterate` (seqdict-iterate): folds, conversions to lists, `map` and `filter` over one dict.
    The folds and the conversions read the order array; `map` and `filter` build a new dict.
  - `benchSmall` (seqdict-small): many dicts of 1 to 8 entries, each built and then probed.
  - `benchEquality` (seqdict-equality): `==`, which takes the insertion order into account, and
    `unorderedEquals`, which does not.

-}

import Array
import SeqDict exposing (SeqDict)



-- CHURN


{-| The number of keys `benchChurn` keeps in its dict once it has inserted that many.
-}
window : Int
window =
    1024


{-| Inserts the keys from 0 to `n - 1` in order, and returns whether the check passed. Each insert
is followed by the removal of the key `window` places back, if there is one, and by a lookup of the
key half a `window` back, which misses while there is none.

The check compares the number of lookups that hit with the expected one, and the final entries, in
order, with the last `window` keys inserted, or with all of them where `n` is smaller.

-}
benchChurn : Int -> Bool
benchChurn n =
    let
        step i ( d, hits ) =
            let
                inserted =
                    SeqDict.insert i i d

                trimmed =
                    if i >= window then
                        SeqDict.remove (i - window) inserted

                    else
                        inserted

                hit =
                    case SeqDict.get (i - window // 2) trimmed of
                        Just _ ->
                            1

                        Nothing ->
                            0
            in
            ( trimmed, hits + hit )

        ( final, totalHits ) =
            List.foldl step ( SeqDict.empty, 0 ) (List.range 0 (n - 1))

        live =
            List.range (max 0 (n - window)) (n - 1)
    in
    (totalHits == max 0 (n - window // 2))
        && (SeqDict.size final == List.length live)
        && (SeqDict.toList final == List.map (\k -> ( k, k )) live)



-- UPDATE


{-| Returns the pseudo-random number that follows `seed`. For a `seed` from 1 to 2147483646 the
result is in that range too.
-}
next : Int -> Int
next seed =
    modBy 2147483647 (seed * 16807)


{-| Returns `n` pseudo-random numbers from 0 to `range - 1`. The same arguments give the same list.
-}
draws : Int -> Int -> List Int
draws n range =
    let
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


{-| Counts how often each of `n` pseudo-random keys occurs, with one `SeqDict.update` per key, and
returns whether the check passed. There are at most `n // 16` different keys, or one where that is
0, so for an `n` of 16 or more at least 15 updates out of 16 find their key present.

The check compares each count and the number of keys with counts kept in an `Array`, and the sum of
the counts with `n`.

-}
benchUpdate : Int -> Bool
benchUpdate n =
    let
        range =
            max 1 (n // 16)

        counts =
            List.foldl
                (\v d -> SeqDict.update v (\m -> Just (1 + Maybe.withDefault 0 m)) d)
                SeqDict.empty
                (draws n range)

        reference =
            List.foldl (\v a -> Array.set v (1 + Maybe.withDefault 0 (Array.get v a)) a) (Array.repeat range 0) (draws n range)

        distinct =
            Array.foldl
                (\c k ->
                    if c > 0 then
                        k + 1

                    else
                        k
                )
                0
                reference
    in
    (SeqDict.size counts == distinct)
        && SeqDict.foldl (\k c ok -> ok && Array.get k reference == Just c) True counts
        && (SeqDict.foldl (\_ c s -> s + c) 0 counts == n)



-- ITERATE


{-| Goes ten times over a dict of `n` entries with each of `foldl`, `foldr`, `toList`, `keys`,
`values`, `map` and `filter`, and returns whether the check passed. The check compares the length of
the `toList` result, and sums of keys or values for the others, with closed forms. It does not look
at the order.
-}
benchIterate : Int -> Bool
benchIterate n =
    let
        d =
            SeqDict.fromList (List.map (\k -> ( k, 3 * k )) (List.range 0 (n - 1)))

        -- 0 + 1 + ... + (n - 1). The even factor is halved before multiplying: `//` gives a 32-bit
        -- result in JavaScript.
        triangle =
            if modBy 2 n == 0 then
                (n // 2) * (n - 1)

            else
                n * ((n - 1) // 2)

        -- the even keys below n: 0 + 2 + ... = 2 * (0 + 1 + ... + (evens - 1))
        evens =
            (n + 1) // 2

        evenSum =
            evens * (evens - 1)

        pass _ ok =
            ok
                && (SeqDict.foldl (\_ v s -> s + v) 0 d == 3 * triangle)
                && (SeqDict.foldr (\k _ s -> s + k) 0 d == triangle)
                && (List.length (SeqDict.toList d) == n)
                && (List.sum (SeqDict.keys d) == triangle)
                && (List.sum (SeqDict.values d) == 3 * triangle)
                && (SeqDict.foldl (\_ v s -> s + v) 0 (SeqDict.map (\_ v -> v + 1) d) == 3 * triangle + n)
                && (SeqDict.foldl (\k _ s -> s + k) 0 (SeqDict.filter (\k _ -> modBy 2 k == 0) d) == evenSum)
    in
    List.foldl pass True (List.range 1 10)



-- SMALL


{-| Builds `n` dicts of 1 to 8 entries with `fromList`, looks up every key of each and one key it
does not hold, and returns whether the check passed. The check compares the number of hits and the
sum of the values found with those that the sizes of the dicts give.
-}
benchSmall : Int -> Bool
benchSmall n =
    let
        probe i ( hits, sum ) =
            let
                m =
                    1 + modBy 8 i

                base =
                    i * 31

                d =
                    SeqDict.fromList (List.map (\j -> ( base + j, j )) (List.range 0 (m - 1)))
            in
            List.foldl
                (\j ( h, s ) ->
                    case SeqDict.get (base + j) d of
                        Just v ->
                            ( h + 1, s + v )

                        Nothing ->
                            ( h, s )
                )
                ( hits, sum )
                (List.range 0 m)

        expectedCounts i ( hits, sum ) =
            let
                m =
                    1 + modBy 8 i
            in
            ( hits + m, sum + m * (m - 1) // 2 )
    in
    List.foldl probe ( 0, 0 ) (List.range 0 (n - 1))
        == List.foldl expectedCounts ( 0, 0 ) (List.range 0 (n - 1))



-- EQUALITY


{-| Compares a dict of scattered keys, ten times over, with one built in the same order, one built
in reverse order and one that differs in a single entry, and returns whether each answer was the
expected one. The dicts have `n` entries, unless `n` is a multiple of 7919, where the keys repeat.
-}
benchEquality : Int -> Bool
benchEquality n =
    let
        -- 7919 is prime, so these are the numbers 0 .. n-1, each once, unless n is a multiple of it.
        keys =
            List.map (\i -> modBy n (i * 7919 + 13)) (List.range 0 (n - 1))

        pairs =
            List.map (\k -> ( k, 2 * k )) keys

        a =
            SeqDict.fromList pairs

        same =
            SeqDict.fromList pairs

        reversed =
            SeqDict.fromList (List.reverse pairs)

        -- Key 0 has the value 0 in `same`, or is absent when n is a multiple of 7919. Either way the
        -- insert makes a difference.
        changed =
            SeqDict.insert 0 -1 same

        pass _ ok =
            ok
                && (a == same)
                && ((a == reversed) == (SeqDict.size a < 2))
                && SeqDict.unorderedEquals a reversed
                && not (SeqDict.unorderedEquals a changed)
    in
    List.foldl pass True (List.range 1 10)
