module CallbackShapes exposing (benchArrayFilterKernel, benchBytesMapLambda, benchListAccessor, benchListAnyKernel, benchListFilterPap, benchListMap2Kernel, benchStringFilterCharPap, benchStringMapKernel)

{-| These workloads time functions that take a callback, with callbacks of several shapes, so that a
shape that is slow to call shows up. A callback's shape is how it is written: an accessor, a partial
application, a lambda that captures, or a kernel function, which is a function implemented outside
Elm. Each workload takes a number of rounds and returns whether its total was right.

  - `benchListAccessor` (cb-list-accessor): `List.map .v`, an accessor.
  - `benchListAnyKernel` (cb-list-any-kernel): `List.any isNaN`, a kernel function.
  - `benchListFilterPap` (cb-list-filter-pap): `List.filter (String.startsWith p)`, a partial
    application of a kernel function.
  - `benchListMap2Kernel` (cb-list-map2-kernel): `List.map2 (+)`, a kernel function written as an
    operator.
  - `benchArrayFilterKernel` (cb-array-filter-kernel): `Array.filter isInfinite`, a kernel function
    that `Array.filter` calls from a lambda of its own.
  - `benchStringMapKernel` (cb-string-map-kernel): `String.map Char.toUpper`, a kernel function.
  - `benchStringFilterCharPap` (cb-string-filter-char): `String.filter ((/=) sep)`, a partial
    application holding a `Char`.
  - `benchBytesMapLambda` (cb-bytes-map-lambda): `Bytes.Decode.map` with lambdas that capture an
    `Int`.

The List inputs alternate between a list built by consing and the same elements passed twice through
`List.reverse`, because how a list was built can decide how it is laid out in memory.

The expected totals are closed forms, except in `benchStringMapKernel`, which compares with
upper-case text.

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E


{-| The number of elements in the List and Array inputs, and of characters in the String ones. It is
a multiple of 10, the length of the text that the String inputs repeat. Some of the expected counts
are literals worked out for this value.
-}
m : Int
m =
    20000


{-| Returns the sum of `f r` for each round `r` from 1 to `size`.
-}
rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| Returns how many of the rounds from 1 to `size` are odd, and how many are even.
-}
oddEven : Int -> ( Int, Int )
oddEven size =
    ( size - size // 2, size // 2 )


{-| Returns a function from a round to that round's input: `cells` itself in odd rounds, and in even
ones the same elements after two calls of `List.reverse`.
-}
alternate : List a -> (Int -> List a)
alternate cells =
    let
        chunked =
            List.reverse (List.reverse cells)
    in
    \r ->
        if modBy 2 r == 0 then
            chunked

        else
            cells


{-| Returns a list equal to `xs`, built by consing inside a `List.foldl`.
-}
consed : List a -> List a
consed xs =
    List.foldl (\x acc -> x :: acc) [] (List.reverse xs)


{-| Reads the field `v` of `m` records with `List.map .v` and sums the result. The field runs from 1
to `m`, so the sum is `m (m + 1) / 2`.
-}
benchListAccessor : Int -> Bool
benchListAccessor size =
    let
        input =
            alternate (consed (List.map (\i -> { v = i, w = 2 * i }) (List.range 1 m)))
    in
    rounds size (\r -> List.sum (List.map .v (input r))) == size * ((m // 2) * (m + 1))


{-| Looks for a NaN among `m` Floats with `List.any isNaN`. There is none, so the search reads the
whole list.
-}
benchListAnyKernel : Int -> Bool
benchListAnyKernel size =
    let
        input =
            alternate (consed (List.map toFloat (List.range 1 m)))
    in
    rounds size
        (\r ->
            if List.any isNaN (input r) then
                0

            else
                1
        )
        == size


{-| Filters the decimal forms of 1 to `m` with `List.filter (String.startsWith p)` and counts the
result. In odd rounds `p` is "1", which starts 11,111 of them, and in even rounds "2", which starts
1,112.
-}
benchListFilterPap : Int -> Bool
benchListFilterPap size =
    let
        input =
            alternate (consed (List.map String.fromInt (List.range 1 m)))

        ( odd, even ) =
            oddEven size
    in
    rounds size
        (\r ->
            let
                p =
                    if modBy 2 r == 0 then
                        "2"

                    else
                        "1"
            in
            List.length (List.filter (String.startsWith p) (input r))
        )
        == odd * 11111 + even * 1112


{-| Adds the lists `1 .. m` and `m .. 1` element by element with `List.map2 (+)` and sums the
result. Each pair adds up to `m + 1`. In a round, one of the two lists is the consed one and the
other the reversed.
-}
benchListMap2Kernel : Int -> Bool
benchListMap2Kernel size =
    let
        up =
            alternate (consed (List.range 1 m))

        down =
            alternate (consed (List.reverse (List.range 1 m)))
    in
    rounds size (\r -> List.sum (List.map2 (+) (up r) (down (r + 1)))) == size * m * (m + 1)


{-| Filters `m` Floats with `Array.filter isInfinite` and counts the result. In odd rounds none of
them is infinite, and in even rounds one in ten is.
-}
benchArrayFilterKernel : Int -> Bool
benchArrayFilterKernel size =
    let
        finite =
            Array.initialize m toFloat

        someInfinite =
            Array.initialize m
                (\i ->
                    if modBy 10 i == 0 then
                        1 / 0

                    else
                        toFloat i
                )

        ( _, even ) =
            oddEven size
    in
    rounds size
        (\r ->
            Array.length
                (Array.filter isInfinite
                    (if modBy 2 r == 0 then
                        someInfinite

                     else
                        finite
                    )
                )
        )
        == even * (m // 10)


{-| Maps `m` lower-case letters with `String.map Char.toUpper` and compares the result with the same
text written in upper case.
-}
benchStringMapKernel : Int -> Bool
benchStringMapKernel size =
    let
        lowerA =
            String.repeat (m // 10) "abcdefghij"

        lowerB =
            String.repeat (m // 10) "klmnopqrst"

        upperA =
            String.repeat (m // 10) "ABCDEFGHIJ"

        upperB =
            String.repeat (m // 10) "KLMNOPQRST"
    in
    rounds size
        (\r ->
            let
                ( lower, upper ) =
                    if modBy 2 r == 0 then
                        ( lowerB, upperB )

                    else
                        ( lowerA, upperA )
            in
            if String.map Char.toUpper lower == upper then
                1

            else
                0
        )
        == size


{-| Filters `m` characters with `String.filter ((/=) sep)` and counts the result. Two in ten are
spaces and one is a comma. `sep` is a comma in odd rounds, which keeps 18,000, and a space in even
ones, which keeps 16,000.
-}
benchStringFilterCharPap : Int -> Bool
benchStringFilterCharPap size =
    let
        s =
            String.repeat (m // 10) "ab cd,ef g"

        ( odd, even ) =
            oddEven size
    in
    rounds size
        (\r ->
            let
                sep =
                    if modBy 2 r == 0 then
                        ' '

                    else
                        ','
            in
            String.length (String.filter ((/=) sep) s)
        )
        == odd * 18000 + even * 16000


{-| Decodes one byte, whose value is 1, twice in each round `k`, with `Bytes.Decode.map` and lambdas
that capture `k`. The results are `1 * k` and `1 + k`, so the total is `size (size + 1) + size`.
-}
benchBytesMapLambda : Int -> Bool
benchBytesMapLambda size =
    let
        bytes =
            E.encode (E.sequence (List.map E.unsignedInt8 [ 1, 2, 3, 4, 5 ]))

        triangle =
            if modBy 2 size == 0 then
                (size // 2) * (size + 1)

            else
                size * ((size + 1) // 2)
    in
    decodeRounds bytes size 0 == 2 * triangle + size


{-| Adds to `acc` the results of the two decodes for each round from `k` down to 1. It is a loop
because `rounds` would build a list of all the round numbers first.
-}
decodeRounds : Bytes -> Int -> Int -> Int
decodeRounds bytes k acc =
    if k <= 0 then
        acc

    else
        decodeRounds bytes
            (k - 1)
            (acc
                + Maybe.withDefault 0 (D.decode (D.map (\x -> x * k) D.unsignedInt8) bytes)
                + Maybe.withDefault 0 (D.decode (D.map (\x -> x + k) D.unsignedInt8) bytes)
            )
