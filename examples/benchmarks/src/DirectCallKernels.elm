module DirectCallKernels exposing
    ( benchArrayMapBoxed
    , benchArrayMapFloat
    , benchArrayMapInt
    , benchJsonArrayDict
    , benchJsonListMap5
    , benchListMapN
    , benchListMapNFloat
    , benchRegexReplace
    , benchSortByFloat
    , benchSortByInt
    , benchSortByString
    , benchSortWith
    , benchStringMapFilter
    , rowCount
    , rowDecoder
    , rowsJson
    , triangle
    )

{-| Times library functions that call an Elm function many times. In the sources of elm/core,
elm/json and elm/regex those calls are made by kernels, which are functions implemented outside Elm.
The functions passed are small, to keep their own work low beside the calls.

The workloads cover `String.map`, `filter`, `any` and `all`; `Array.initialize`, `map` and
`indexedMap`; `List.sortWith` and `sortBy`; `List.map2` to `map5`; `Regex.replace`; and the
functions given to `Json.Decode.map5` and `map2`, in decoders under `list`, `array` and `dict`.

A workload takes a size and returns whether its check passed. Most checks compare a sum or a length
with a figure computed by formula. The sort workloads compare the whole sequence of keys, and they
are meant for sizes that are not a multiple of 7919, the prime that shuffles their input.

-}

import Array exposing (Array)
import Dict
import Json.Decode as D
import Regex



-- STRING


{-| Runs `String.map`, `filter`, `any` and `all` over a text of `size * 1000` characters, in which
letters from `a` to `j` alternate with digits.

It checks the lengths of the mapped and the filtered text, the first four mapped characters and the
two answers. It is meant for a positive `size`.

-}
benchStringMapFilter : Int -> Bool
benchStringMapFilter size =
    let
        unit =
            "a1b2c3d4e5f6g7h8i9j0"

        text =
            String.repeat (size * 50) unit

        len =
            size * 1000

        shifted =
            String.map
                (\c ->
                    if Char.isDigit c then
                        'x'

                    else
                        c
                )
                text

        letters =
            String.filter Char.isAlpha text

        noDigitLeft =
            not (String.any Char.isDigit shifted)

        allLower =
            String.all (\c -> Char.isLower c || Char.isDigit c) text
    in
    (String.length shifted == len)
        && (String.length letters == len // 2)
        && noDigitLeft
        && allLower
        && (String.left 4 shifted == "axbx")



-- ARRAY


{-| Runs `Array.initialize`, `map` and `indexedMap` on `size` Ints, and checks the sum of each
resulting array against a formula.
-}
benchArrayMapInt : Int -> Bool
benchArrayMapInt size =
    let
        arr =
            Array.initialize size (\i -> 3 * i)

        mapped =
            Array.map (\x -> x + 1) arr

        indexed =
            Array.indexedMap (\i x -> x - 3 * i) mapped

        sumOf a =
            List.foldl (+) 0 (Array.toList a)

        tri =
            triangle size
    in
    (sumOf arr == 3 * tri)
        && (sumOf mapped == 3 * tri + size)
        && (sumOf indexed == size)


{-| Runs `Array.initialize`, `map` and `indexedMap` on `size` Floats, and checks the sum of each
resulting array against a formula.
-}
benchArrayMapFloat : Int -> Bool
benchArrayMapFloat size =
    let
        arr =
            Array.initialize size (\i -> toFloat i * 0.5)

        mapped =
            Array.map (\x -> x * 2) arr

        indexed =
            Array.indexedMap (\i x -> x - toFloat i) mapped

        sumOf a =
            List.foldl (+) 0 (Array.toList a)
    in
    (sumOf mapped == toFloat (triangle size))
        && (sumOf indexed == 0)
        && (sumOf arr * 2 == toFloat (triangle size))


{-| The array element of `benchArrayMapBoxed`.
-}
type alias Point =
    { x : Int, y : Int }


{-| Runs `Array.initialize`, `map` and `indexedMap` on `size` records, and checks the sum of `y`
after the `map` and the sum of `x` after the `indexedMap`.
-}
benchArrayMapBoxed : Int -> Bool
benchArrayMapBoxed size =
    let
        arr =
            Array.initialize size (\i -> { x = i, y = 2 * i })

        mapped =
            Array.map (\p -> { p | y = p.y + p.x }) arr

        indexed =
            Array.indexedMap (\i p -> { x = p.x - i, y = p.y }) mapped

        ys =
            List.foldl (\p acc -> acc + p.y) 0 (Array.toList mapped)

        xs =
            List.foldl (\p acc -> acc + p.x) 0 (Array.toList indexed)
    in
    (ys == 3 * triangle size) && (xs == 0)


{-| Returns `0 + 1 + ... + (n - 1)`, for an `n` of at least 0.

The even factor is halved before the multiplication, because `//` truncates its result to 32 bits
in JavaScript.

-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)



-- SORT


{-| One element of the lists that the sort workloads sort. `name` and `weight` are both made from
`key`.
-}
type alias Item =
    { key : Int, name : String, weight : Float }


{-| Returns `size` items whose keys are the numbers from 0 to `size - 1` in a shuffled order,
unless `size` is a multiple of 7919.

The shuffle multiplies by 7919, which is prime, modulo `size`; at a positive multiple of 7919 keys
repeat. Sorting by `weight` gives the order of the keys. So does sorting by `name`, which pads the
key with zeros to seven digits, for a `size` of up to 10,000,000.

-}
items : Int -> List Item
items size =
    List.map
        (\i ->
            let
                k =
                    modBy size (i * 7919 + 13)
            in
            { key = k, name = "n" ++ String.padLeft 7 '0' (String.fromInt k), weight = toFloat k * 0.25 }
        )
        (List.range 0 (size - 1))


{-| Sorts `size` records by an Int field, largest first, with `List.sortWith`, and checks the order
of the keys.
-}
benchSortWith : Int -> Bool
benchSortWith size =
    List.map .key (List.sortWith (\a b -> compare b.key a.key) (items size))
        == List.reverse (List.range 0 (size - 1))


{-| Sorts `size` records by an Int field with `List.sortBy`, and checks the order of the keys.
-}
benchSortByInt : Int -> Bool
benchSortByInt size =
    List.map .key (List.sortBy .key (items size)) == List.range 0 (size - 1)


{-| Sorts `size` records by a Float field with `List.sortBy`, and checks the order of the keys.
-}
benchSortByFloat : Int -> Bool
benchSortByFloat size =
    List.map .key (List.sortBy .weight (items size)) == List.range 0 (size - 1)


{-| Sorts `size` records by a String field with `List.sortBy`, and checks the order of the keys. The
Strings sort as the keys do for a `size` of up to 10,000,000.
-}
benchSortByString : Int -> Bool
benchSortByString size =
    List.map .key (List.sortBy .name (items size)) == List.range 0 (size - 1)



-- LIST.MAP2 TO MAP5


{-| Runs `List.map2`, `map3`, `map4` and `map5` over lists of `size` Ints, and checks the sum of
each result against a formula.
-}
benchListMapN : Int -> Bool
benchListMapN size =
    let
        xs =
            List.range 0 (size - 1)

        sum =
            List.foldl (+) 0

        tri =
            triangle size
    in
    (sum (List.map2 (\a b -> a + b) xs xs) == 2 * tri)
        && (sum (List.map3 (\a b c -> a + b - c) xs xs xs) == tri)
        && (sum (List.map4 (\a b c d -> a - b + c - d + 1) xs xs xs xs) == size)
        && (sum (List.map5 (\a b c d e -> a + b + c + d + e) xs xs xs xs xs) == 5 * tri)


{-| Runs `List.map2`, `map3` and `map5` over lists of `size` Floats, and checks the sum of each
result against a formula.
-}
benchListMapNFloat : Int -> Bool
benchListMapNFloat size =
    let
        xs =
            List.map toFloat (List.range 0 (size - 1))

        sum =
            List.foldl (+) 0

        tri =
            toFloat (triangle size)
    in
    (sum (List.map2 (\a b -> a + b) xs xs) == 2 * tri)
        && (sum (List.map3 (\a b c -> a + b - c) xs xs xs) == tri)
        && (sum (List.map5 (\a b c d e -> a + b + c + d + e) xs xs xs xs xs) == 5 * tri)



-- REGEX


{-| A pattern that matches a run of the letters `a` to `z`.
-}
wordRe : Regex.Regex
wordRe =
    Regex.fromString "[a-z]+" |> Maybe.withDefault Regex.never


{-| Runs `Regex.replace` over a text with `size * 200` matches, putting each match in brackets.

It checks the length of the result and its first nine characters. It is meant for a positive `size`.

-}
benchRegexReplace : Int -> Bool
benchRegexReplace size =
    let
        words =
            size * 200

        text =
            String.repeat words "abc12 "

        replaced =
            Regex.replace wordRe (\m -> "[" ++ m.match ++ "]") text
    in
    (String.length replaced == String.length text + 2 * words)
        && (String.left 9 replaced == "[abc]12 [")



-- JSON


{-| One decoded element of `rowsJson`.
-}
type alias Row =
    { id : Int, name : String, score : Float, active : Bool, tag : String }


{-| The number of rows in `rowsJson`, and of pairs in each text that `benchJsonArrayDict` decodes.
-}
rowCount : Int
rowCount =
    20000


{-| A JSON array of `rowCount` objects with five fields each. The `id` of an object is its position
in the array, counted from 0.
-}
rowsJson : String
rowsJson =
    "["
        ++ String.join ","
            (List.map
                (\i ->
                    "{\"id\":"
                        ++ String.fromInt i
                        ++ ",\"name\":\"r"
                        ++ String.fromInt i
                        ++ "\",\"score\":"
                        ++ String.fromInt (modBy 100 i)
                        ++ ".5,\"active\":"
                        ++ (if modBy 2 i == 0 then
                                "true"

                            else
                                "false"
                           )
                        ++ ",\"tag\":\"t\"}"
                )
                (List.range 0 (rowCount - 1))
            )
        ++ "]"


{-| A decoder for one element of `rowsJson`.
-}
rowDecoder : D.Decoder Row
rowDecoder =
    D.map5 Row
        (D.field "id" D.int)
        (D.field "name" D.string)
        (D.field "score" D.float)
        (D.field "active" D.bool)
        (D.field "tag" D.string)


{-| Decodes `rowsJson` `size` times as a list of records built by `Json.Decode.map5`, and checks the
sum of the ids each time. It stops decoding after a failed check.
-}
benchJsonListMap5 : Int -> Bool
benchJsonListMap5 size =
    List.foldl
        (\_ ok ->
            ok
                && (case D.decodeString (D.list rowDecoder) rowsJson of
                        Ok rows ->
                            List.foldl (\r acc -> acc + r.id) 0 rows == triangle rowCount

                        Err _ ->
                            False
                   )
        )
        True
        (List.range 1 size)


{-| A JSON object with `rowCount` fields. Field `k<i>` holds the array `[i, 2 * i]`, for `i` from 0.
-}
pairsJson : String
pairsJson =
    "{"
        ++ String.join "," (List.map (\i -> "\"k" ++ String.fromInt i ++ "\":[" ++ String.fromInt i ++ "," ++ String.fromInt (2 * i) ++ "]") (List.range 0 (rowCount - 1)))
        ++ "}"


{-| A decoder that adds the first two elements of a JSON array of Ints.
-}
pairDecoder : D.Decoder Int
pairDecoder =
    D.map2 (+) (D.index 0 D.int) (D.index 1 D.int)


{-| A JSON array of the field values of `pairsJson`, in the order of `i`.
-}
valuesJson : String
valuesJson =
    "[" ++ String.join "," (List.map (\i -> "[" ++ String.fromInt i ++ "," ++ String.fromInt (2 * i) ++ "]") (List.range 0 (rowCount - 1))) ++ "]"


{-| Decodes a JSON object of `rowCount` pairs as a `Dict` and a JSON array of the same pairs as an
`Array`, `size` times. `Json.Decode.map2` adds the two numbers of a pair.

It checks the sum of the values of each `Dict` and `Array`, and stops after a failed check.

-}
benchJsonArrayDict : Int -> Bool
benchJsonArrayDict size =
    let
        want =
            3 * triangle rowCount

        once () =
            (case D.decodeString (D.dict pairDecoder) pairsJson of
                Ok d ->
                    Dict.foldl (\_ v acc -> acc + v) 0 d == want

                Err _ ->
                    False
            )
                && (case D.decodeString (D.array pairDecoder) valuesJson of
                        Ok a ->
                            Array.foldl (+) 0 a == want

                        Err _ ->
                            False
                   )
    in
    List.all (\_ -> once ()) (List.range 1 size)
