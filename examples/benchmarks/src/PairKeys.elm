module PairKeys exposing (benchCharPairs, benchFloatPairs)

{-| Times a `Dict` and a `Set` whose keys are pairs, so that comparing two keys means comparing two
tuples. The parts of the pairs are `Char`s and `Float`s, which eco's native backend holds _unboxed_
in a tuple, as raw values and not as pointers to them.

  - `benchCharPairs` (dict-char-pairs) counts the _bigrams_, the pairs of adjacent characters, of a
    generated text of `n` characters, in a `Dict ( Char, Char ) Int`.
  - `benchFloatPairs` (set-float-pairs) puts `n` points in a `Set ( Float, Float )`. For `n` from 4
    to 3,996,003, `n // 4` of them are distinct.

The bigram counts are checked one by one against counts kept in an `Array`. Of the set, the size and
the sum of each coordinate are checked, not the points themselves.

The checks hold for `n` from 1 to 3,996,003. Outside that range either workload can return `False`.

-}

import Array exposing (Array)
import Dict exposing (Dict)
import Set exposing (Set)


{-| Returns character `i` of the text as a number: 0 to 25 for 'a' to 'z', and 26 for a space.
-}
letterAt : Int -> Int
letterAt i =
    modBy 27 (i * 7 + modBy 11 (i * i))


{-| Returns the character that a number from `letterAt` stands for.
-}
toChar : Int -> Char
toChar k =
    if k == 26 then
        ' '

    else
        Char.fromCode (97 + k)


{-| Returns how often each bigram occurs in the first `n` characters of the text.
-}
bigrams : Int -> Dict ( Char, Char ) Int
bigrams n =
    let
        go : Int -> Char -> Dict ( Char, Char ) Int -> Dict ( Char, Char ) Int
        go i prev acc =
            if i >= n then
                acc

            else
                let
                    c =
                        toChar (letterAt i)
                in
                go (i + 1)
                    c
                    (Dict.update ( prev, c )
                        (\m -> Just (Maybe.withDefault 0 m + 1))
                        acc
                    )
    in
    go 1 (toChar (letterAt 0)) Dict.empty


{-| Returns the counts that `bigrams` must give, computed without a `Dict`. The bigram of the
characters numbered `a` and `b` is at index `a * 27 + b`, and one that does not occur has the
count 0.
-}
expectedBigrams : Int -> Array Int
expectedBigrams n =
    List.foldl
        (\i acc ->
            let
                k =
                    letterAt (i - 1) * 27 + letterAt i
            in
            Array.set k (Maybe.withDefault 0 (Array.get k acc) + 1) acc
        )
        (Array.repeat (27 * 27) 0)
        (List.range 1 (n - 1))


{-| Returns the number that `toChar` turns into `c`.
-}
indexOf : Char -> Int
indexOf c =
    if c == ' ' then
        26

    else
        Char.toCode c - 97


{-| Counts the bigrams of the first `n` characters of the text, and returns whether the `Dict` holds
exactly the bigrams that occur, each with the expected count.

A text of `n` characters has `n - 1` bigrams, and the counts must add up to that. With `n` below 1
there are no bigrams, and the result is `False`.

-}
benchCharPairs : Int -> Bool
benchCharPairs n =
    let
        counts =
            bigrams n

        want =
            expectedBigrams n

        countsMatch =
            Dict.foldl
                (\( a, b ) v ok -> ok && Array.get (indexOf a * 27 + indexOf b) want == Just v)
                True
                counts

        total =
            Dict.foldl (\_ v s -> s + v) 0 counts

        present =
            List.length (List.filter (\v -> v > 0) (Array.toList want))
    in
    countsMatch && total == n - 1 && Dict.size counts == present


{-| Returns point `i` of a sequence that repeats after `d` points.

The coordinates are `j mod 1000` and `j mod 999`, each divided by 4, where `j` is `i mod d`. 1000
and 999 are coprime, so the first `d` points are distinct as long as `d` is at most 999,000.

-}
pointAt : Int -> Int -> ( Float, Float )
pointAt d i =
    let
        j =
            modBy d i
    in
    ( toFloat (modBy 1000 j) / 4, toFloat (modBy 999 j) / 4 )


{-| Puts `n` points in a `Set`, and returns whether its size and the sum of each coordinate are
those of the distinct points.

For `n` from 1 to 3,996,003 there are `n // 4` distinct points, or one when that is 0. For a larger
`n` there are 999,000, fewer than the check expects, and the result is `False`.

-}
benchFloatPairs : Int -> Bool
benchFloatPairs n =
    let
        d =
            max 1 (n // 4)

        points =
            Set.fromList (List.map (pointAt d) (List.range 0 (n - 1)))

        distinct =
            min d n

        ( sx, sy ) =
            Set.foldl (\( x, y ) ( ax, ay ) -> ( ax + x, ay + y )) ( 0, 0 ) points

        ( ex, ey ) =
            List.foldl
                (\j ( ax, ay ) -> ( ax + toFloat (modBy 1000 j) / 4, ay + toFloat (modBy 999 j) / 4 ))
                ( 0, 0 )
                (List.range 0 (distinct - 1))
    in
    Set.size points == distinct && sx == ex && sy == ey
