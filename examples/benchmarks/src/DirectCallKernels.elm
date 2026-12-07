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

{-| The kernels that call one Elm function many times within a single kernel call, one workload
per kernel family (plans/direct-call-more-kernels.md, W0): `String.map`/`filter`/`any`/`all`,
`Array.initialize`/`map`/`indexedMap`, `List.sortWith`, `List.sortBy` (Int, Float and String keys),
`List.map2` to `map5`, `Regex.replace`, and the `map5`/`map2` callbacks of `Json.Decode` decoders
under `list`, `array` and `dict`. Each function passed is a one-liner, so the work is calling it.

Every workload checks its result against a closed form or an independent recomputation that
does not use the kernel under test.

-}

import Array exposing (Array)
import Dict
import Json.Decode as D
import Regex



-- STRING


{-| A text of `size * 1000` characters: the letters `a` to `j` and a digit in turn.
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


{-| `Array.initialize`, `map` and `indexedMap` on `size` Ints; the sums have closed forms.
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


{-| The same with Floats.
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


type alias Point =
    { x : Int, y : Int }


{-| The same with records, built and read by the functions.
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


{-| `0 + 1 + ... + (n - 1)`, with the even factor halved first: `//` on the official compiler's
JavaScript truncates to 32 bits.
-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)



-- SORT


type alias Item =
    { key : Int, name : String, weight : Float }


{-| `size` items whose keys are a permutation of `0 .. size-1` (7919 is prime and `size` is never
a multiple of it at the default sizes).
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


benchSortWith : Int -> Bool
benchSortWith size =
    List.map .key (List.sortWith (\a b -> compare b.key a.key) (items size))
        == List.reverse (List.range 0 (size - 1))


benchSortByInt : Int -> Bool
benchSortByInt size =
    List.map .key (List.sortBy .key (items size)) == List.range 0 (size - 1)


benchSortByFloat : Int -> Bool
benchSortByFloat size =
    List.map .key (List.sortBy .weight (items size)) == List.range 0 (size - 1)


benchSortByString : Int -> Bool
benchSortByString size =
    List.map .key (List.sortBy .name (items size)) == List.range 0 (size - 1)



-- LIST.MAP2 TO MAP5


{-| `List.map2` to `map5` over `size` Ints each; every result is summed against a closed form.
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


{-| The same with Floats.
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


wordRe : Regex.Regex
wordRe =
    Regex.fromString "[a-z]+" |> Maybe.withDefault Regex.never


{-| `Regex.replace` over `size * 200` words, the replacer wrapping each match in brackets.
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


type alias Row =
    { id : Int, name : String, score : Float, active : Bool, tag : String }


rowCount : Int
rowCount =
    20000


{-| `rowCount` five-field objects as one JSON array, built once when the program starts.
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


rowDecoder : D.Decoder Row
rowDecoder =
    D.map5 Row
        (D.field "id" D.int)
        (D.field "name" D.string)
        (D.field "score" D.float)
        (D.field "active" D.bool)
        (D.field "tag" D.string)


{-| `size` decodes of `rowsJson` with `list (map5 Row ...)`; the id sum has a closed form.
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


pairsJson : String
pairsJson =
    "{"
        ++ String.join "," (List.map (\i -> "\"k" ++ String.fromInt i ++ "\":[" ++ String.fromInt i ++ "," ++ String.fromInt (2 * i) ++ "]") (List.range 0 (rowCount - 1)))
        ++ "}"


pairDecoder : D.Decoder Int
pairDecoder =
    D.map2 (+) (D.index 0 D.int) (D.index 1 D.int)


{-| The values of `pairsJson` as one JSON array of pairs.
-}
valuesJson : String
valuesJson =
    "[" ++ String.join "," (List.map (\i -> "[" ++ String.fromInt i ++ "," ++ String.fromInt (2 * i) ++ "]") (List.range 0 (rowCount - 1))) ++ "]"


{-| `size` decodes of `pairsJson` with `dict (map2 ...)`, and of `valuesJson` with
`array (map2 ...)`; both sums have closed forms.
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
