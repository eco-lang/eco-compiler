module StringCompare exposing (benchComparePrefix, benchEqPrefix, benchEqSame, prefixKey, prefixOf)

{-| Times `==` and `compare` on long Strings that are equal or differ only near their ends, where a
comparison that reads from the front has the most to read before it can answer.

The Strings are _keys_: a long prefix that all the keys of a workload share, then a number in six
digits.

  - `benchEqPrefix` (string-eq-prefix) takes 2,000 distinct keys of 4,000 characters and compares
    each but the last with the next, `size` times over. Every answer is `False`. Eco's native and
    JVM runtimes store a hash in such a key when `++` builds it, and `==` answers `False` from two
    stored hashes that differ, without reading the characters.
  - `benchEqSame` (string-eq-same) compares each of the same keys with an equal copy built
    separately, `size` times over. Every answer is `True`, which equal hashes would not prove, so
    the characters have to be read.
  - `benchComparePrefix` (string-compare-prefix) sorts `size` keys of 2,000 characters. A hash says
    nothing about order, so `compare` has to read the prefix. The check fails when `size` is a
    positive multiple of 7,919, because the keys are then not distinct.

The two equality workloads check the number of pairs that gave the expected answer, and the sort is
checked against the same keys built in order.

-}


{-| Returns the prefix that makes keys of `len` characters with `prefixKey`. For a `len` of 7 or
more it is seven characters shorter than `len`, which leaves room for what `prefixKey` adds.
-}
prefixOf : Int -> String
prefixOf len =
    String.left (len - 7) (String.repeat (len // 10 + 1) "abcdefghij")


{-| Returns the key numbered `code`: `prefix`, then `#` and `code` in six digits. Keys with the same
prefix order as their codes do, for codes from 0 to 999,999.
-}
prefixKey : String -> Int -> String
prefixKey prefix code =
    prefix ++ "#" ++ String.padLeft 6 '0' (String.fromInt code)


{-| Returns the code at position `i` of a shuffled order. Over `i` from 0 to `n - 1` the codes are a
permutation of those numbers, unless `n` is a multiple of 7,919, a prime.
-}
codeAt : Int -> Int -> Int
codeAt n i =
    modBy n (i * 7919 + 13)


{-| The number of keys in each of the two equality workloads.
-}
keyCount : Int
keyCount =
    2000


{-| Returns how many times comparing a pair with `==` gave `want`, going over `pairs` `rounds` times.
-}
countPairs : Bool -> Int -> List ( String, String ) -> Int
countPairs want rounds pairs =
    List.foldl
        (\_ acc ->
            List.foldl
                (\( a, b ) c ->
                    if (a == b) == want then
                        c + 1

                    else
                        c
                )
                acc
                pairs
        )
        0
        (List.range 1 rounds)


{-| Compares each of the distinct keys but the last with the next, `rounds` times over, and returns
whether every answer was `False`.
-}
benchEqPrefix : Int -> Bool
benchEqPrefix rounds =
    let
        prefix =
            prefixOf 4000

        keys =
            List.map (\i -> prefixKey prefix (codeAt keyCount i)) (List.range 0 (keyCount - 1))
    in
    countPairs False rounds (List.map2 Tuple.pair keys (List.drop 1 keys)) == rounds * (keyCount - 1)


{-| Compares each key with an equal copy built separately, `rounds` times over, and returns whether
every answer was `True`.
-}
benchEqSame : Int -> Bool
benchEqSame rounds =
    let
        prefix =
            prefixOf 4000

        codes =
            List.map (codeAt keyCount) (List.range 0 (keyCount - 1))

        keys =
            List.map (prefixKey prefix) codes

        copies =
            List.map (prefixKey (prefixOf 4000)) codes
    in
    countPairs True rounds (List.map2 Tuple.pair keys copies) == rounds * keyCount


{-| Sorts `n` keys given in a shuffled order, and returns whether they came out in the order of their
codes. The result is `False` when `n` is a positive multiple of 7,919, because the codes then
repeat.
-}
benchComparePrefix : Int -> Bool
benchComparePrefix n =
    let
        prefix =
            prefixOf 2000
    in
    List.sort (List.map (\i -> prefixKey prefix (codeAt n i)) (List.range 0 (n - 1)))
        == List.map (prefixKey prefix) (List.range 0 (n - 1))
