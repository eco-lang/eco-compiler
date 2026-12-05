module KernelInline exposing (benchCharCase, benchCompareList, benchStartsWith, benchStringCase, benchStringCons, benchStringToInt)

{-| Workloads for the extension of plans/eco-span-06-eta-expand.md: kernels whose work eco moves from a C++
call into MLIR, one workload per kernel, each calling it directly (not as a callback).

  - `benchCompareList` (ki-compare-list): a `Dict (List Int) Int`, every comparison `compare` on two lists.
  - `benchStartsWith` (ki-starts-with): `String.startsWith` and `String.endsWith` on ASCII and UTF-16 Strings.
  - `benchCharCase` (ki-char-case): `Char.toUpper` and `Char.toLower` on ASCII letters.
  - `benchStringCase` (ki-string-case): `String.toLower` on short ASCII words.
  - `benchStringToInt` (ki-string-to-int): `String.toInt` on decimal Strings and words.
  - `benchStringCons` (ki-string-cons): `String.cons` and `String.fromChar` on short ASCII Strings.

Each runs `size` rounds or items and checks its result against a closed form or against values computed
once without the kernel under test.

-}

import Dict


m : Int
m =
    20000


rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| `size` updates of a Dict keyed by `[ i mod 7, i mod 11, i mod 13 ]`: the keys of `1 .. 1001` are
distinct (7, 11 and 13 are coprime), so the Dict holds `min size 1001` keys whose counts add to `size`.
-}
benchCompareList : Int -> Bool
benchCompareList size =
    let
        key i =
            [ modBy 7 i, modBy 11 i, modBy 13 i ]

        counts =
            List.foldl
                (\i acc -> Dict.update (key i) (\v -> Just (Maybe.withDefault 0 v + 1)) acc)
                Dict.empty
                (List.range 1 size)
    in
    Dict.size counts == min size 1001 && List.sum (Dict.values counts) == size


{-| `m` names, every third ending in a non-ASCII letter (so a UTF-16 String): per round, the names that start
with the round's prefix count 1 and the others that end with "-é" count 2.
-}
benchStartsWith : Int -> Bool
benchStartsWith size =
    let
        names =
            List.map
                (\i ->
                    "item-"
                        ++ String.fromInt i
                        ++ (if modBy 3 i == 0 then
                                "-é"

                            else
                                "-e"
                           )
                )
                (List.range 1 m)

        prefix r =
            "item-" ++ String.fromInt (modBy 9 r + 1)

        score p name =
            if String.startsWith p name then
                1

            else if String.endsWith "-é" name then
                2

            else
                0

        expected p =
            List.foldl
                (\name acc ->
                    acc
                        + (if String.left (String.length p) name == p then
                            1

                           else if String.right 2 name == "-é" then
                            2

                           else
                            0
                          )
                )
                0
                names

        expectedByDigit =
            List.map (\d -> expected ("item-" ++ String.fromInt d)) (List.range 1 9)
    in
    rounds size (\r -> List.foldl (\name acc -> acc + score (prefix r) name) 0 names)
        == rounds size (\r -> List.foldl (+) 0 (List.take 1 (List.drop (modBy 9 r) expectedByDigit)))


{-| `m` ASCII letters, both cases, per round: the code points of each letter's upper and lower case added up.
Every letter's two cases add to `2 * code - 32` for a lower-case letter and `2 * code + 32` for an upper-case
one.
-}
benchCharCase : Int -> Bool
benchCharCase size =
    let
        codes =
            List.map (\i -> if modBy 2 i == 0 then 97 + modBy 26 i else 65 + modBy 26 i) (List.range 1 m)

        chars =
            List.map Char.fromCode codes

        perRound =
            List.foldl (\c acc -> acc + (if c >= 97 then 2 * c - 32 else 2 * c + 32)) 0 codes
    in
    rounds size
        (\_ -> List.foldl (\c acc -> acc + Char.toCode (Char.toUpper c) + Char.toCode (Char.toLower c)) 0 chars)
        == size * perRound


{-| `m` short ASCII words in mixed case, per round: the number of words whose lower case is the expected one,
which is all of them.
-}
benchStringCase : Int -> Bool
benchStringCase size =
    let
        stems =
            [ "Content-Type", "ACCEPT", "x-Request-Id", "Host", "user-AGENT", "Cache-Control" ]

        words =
            List.concatMap (\i -> List.map (\s -> s ++ String.fromInt (modBy 100 i)) stems) (List.range 1 (m // 6))

        lowered =
            List.map (\w -> String.fromList (List.map Char.toLower (String.toList w))) words

        pairs =
            List.map2 Tuple.pair words lowered
    in
    rounds size
        (\_ ->
            List.foldl
                (\( w, lw ) acc ->
                    if String.toLower w == lw then
                        acc + 1

                    else
                        acc
                )
                0
                pairs
        )
        == size * List.length pairs


{-| `m` Strings, decimal numbers (some signed) and some words, per round: the sum of those that are Ints.
-}
benchStringToInt : Int -> Bool
benchStringToInt size =
    let
        strs =
            List.map
                (\i ->
                    if modBy 5 i == 0 then
                        "n" ++ String.fromInt i

                    else if modBy 5 i == 1 then
                        "-" ++ String.fromInt i

                    else
                        String.fromInt (i * 1000003)
                )
                (List.range 1 m)

        perRound =
            List.foldl
                (\i acc ->
                    if modBy 5 i == 0 then
                        acc

                    else if modBy 5 i == 1 then
                        acc - i

                    else
                        acc + i * 1000003
                )
                0
                (List.range 1 m)
    in
    rounds size (\_ -> List.foldl (\s acc -> acc + Maybe.withDefault 0 (String.toInt s)) 0 strs)
        == size * perRound


{-| `m` short ASCII Strings, per round: `String.cons` of a letter onto each and `String.fromChar` of it, the
lengths added up.
-}
benchStringCons : Int -> Bool
benchStringCons size =
    let
        tails =
            List.map (\i -> String.fromInt (modBy 1000 i)) (List.range 1 m)

        letters =
            List.map (\i -> Char.fromCode (97 + modBy 26 i)) (List.range 1 m)

        pairs =
            List.map2 Tuple.pair letters tails

        perRound =
            List.foldl (\t acc -> acc + String.length t + 2) 0 tails
    in
    rounds size
        (\_ ->
            List.foldl
                (\( c, t ) acc -> acc + String.length (String.cons c t) + String.length (String.fromChar c))
                0
                pairs
        )
        == size * perRound
