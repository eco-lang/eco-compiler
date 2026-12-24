module KernelInline exposing (benchCharCase, benchCompareList, benchStartsWith, benchStringCase, benchStringCons, benchStringToInt)

{-| Times small elm/core functions whose work is done by a _kernel_, a function implemented outside
Elm. Each does so little that the cost of the call itself can matter, which is what a compiler saves
by putting the work in line. They are called directly here, not passed to another function as a
callback.

  - `benchCompareList` (ki-compare-list): `compare` on lists of three Ints, as the keys of a `Dict`.
  - `benchStartsWith` (ki-starts-with): `String.startsWith` and `String.endsWith`.
  - `benchCharCase` (ki-char-case): `Char.toUpper` and `Char.toLower`.
  - `benchStringCase` (ki-string-case): `String.toLower` on short words.
  - `benchStringToInt` (ki-string-to-int): `String.toInt` on Strings that are Ints and some that are
    not.
  - `benchStringCons` (ki-string-cons): `String.cons` and `String.fromChar`.

`benchCompareList` makes `size` updates. The others make `size` rounds over a fixed list of inputs,
and check the total against one computed without the functions being timed.

-}

import Dict


{-| The number of inputs in a round. `benchStringCase` rounds it down to a multiple of 6.
-}
m : Int
m =
    20000


{-| Returns the sum of `f` applied to each round number from 1 to `size`.
-}
rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| Makes `size` updates of a `Dict` keyed by `[ i mod 7, i mod 11, i mod 13 ]`, each counting one
use of its key. Because 7, 11 and 13 are coprime the keys repeat only after 1,001 updates. Checks
the number of keys and the sum of the counts.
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


{-| Scores `m` names in each round: 1 for a name that starts with the round's prefix, 2 for any
other that ends in `-é`, and 0 for the rest. Every third name ends in `-é`, and the others are
ASCII. Checks the total against scores computed with `String.left` and `String.right`.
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


{-| Adds up the code points of the upper and the lower case of `m` ASCII letters in each round.
Checks the total against one computed from the letters' codes, in which the two cases of a letter
differ by 32.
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


{-| Lowers ASCII words that have capitals with `String.toLower` in each round, and counts those that
come out as expected. The expected words are made one character at a time with `Char.toLower`. Checks
that every word was counted.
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


{-| Reads `m` Strings with `String.toInt` in each round and adds up the Ints. One String in five is
not an Int, and one in five is negative. Checks the total against the numbers the Strings were made
from.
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


{-| Puts a letter in front of each of `m` short Strings with `String.cons`, and makes a String of
the letter alone with `String.fromChar`, in each round. Checks the sum of the results' lengths.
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
