module CallbackShapes exposing (benchArrayFilterKernel, benchBytesMapLambda, benchListAccessor, benchListAnyKernel, benchListFilterPap, benchListMap2Kernel, benchStringFilterCharPap, benchStringMapKernel)

{-| Workloads for plans/eco-span-06-eta-expand.md: callbacks of shapes that eco applies through a closure
today rather than calling directly, one workload per shape.

  - `benchListAccessor` (cb-list-accessor): `List.map .v`, an accessor.
  - `benchListAnyKernel` (cb-list-any-kernel): `List.any isNaN`, a kernel called inside elm/core's own
    `any` loop (an ordinary call site, not a template).
  - `benchListFilterPap` (cb-list-filter-pap): `List.filter (String.startsWith p)`, a partial application.
  - `benchListMap2Kernel` (cb-list-map2-kernel): `List.map2 (+)`, a kernel given to a call-site template.
  - `benchArrayFilterKernel` (cb-array-filter-kernel): `Array.filter isInfinite`, a kernel called inside the
    lambda `Array.filter` gives `foldr`.
  - `benchStringMapKernel` (cb-string-map-kernel): `String.map Char.toUpper`, a kernel.
  - `benchStringFilterCharPap` (cb-string-filter-char): `String.filter ((/=) sep)`, a partial application
    holding a `Char`.
  - `benchBytesMapLambda` (cb-bytes-map-lambda): `Bytes.Decode.map` with lambdas that capture, in
    decoders eco fuses.

Each runs `size` rounds and checks its total against a closed form or against values built without the
callback under test. The List inputs alternate between a list consed in a `List.foldl` callback and its
double `List.reverse`. Natively both are chunked (EcoListTemplate Phase 1 rewrites the foldl cons loop, as
for ListSpans' `cells`); on the JVM the first is a spine of cons cells and the second a chunk (`List.reverse`
is a chunk producer since phase 6).

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E


m : Int
m =
    20000


rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


{-| The number of odd and of even rounds among `1 .. size`. -}
oddEven : Int -> ( Int, Int )
oddEven size =
    ( size - size // 2, size // 2 )


{-| A list as given on odd rounds and as the same elements through `List.reverse` twice on even rounds: on
the JVM, cons cells and a chunk; natively, both chunked (see the module comment). -}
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


consed : List a -> List a
consed xs =
    List.foldl (\x acc -> x :: acc) [] (List.reverse xs)


{-| `List.map .v` over records whose `v` runs `1 .. m`, summed: `m (m + 1) / 2` each round. -}
benchListAccessor : Int -> Bool
benchListAccessor size =
    let
        input =
            alternate (consed (List.map (\i -> { v = i, w = 2 * i }) (List.range 1 m)))
    in
    rounds size (\r -> List.sum (List.map .v (input r))) == size * ((m // 2) * (m + 1))


{-| `List.any isNaN` over `m` Floats none of which is NaN, so every element is tested. -}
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


{-| `List.filter (String.startsWith p)` over the decimal forms of `1 .. m`, `p` "1" on odd rounds (11,111
numbers start with 1) and "2" on even ones (1,112 start with 2). -}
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


{-| `List.map2 (+)` of `1 .. m` and `m .. 1`, in both orders, summed: every pair adds to `m + 1`. -}
benchListMap2Kernel : Int -> Bool
benchListMap2Kernel size =
    let
        up =
            alternate (consed (List.range 1 m))

        down =
            alternate (consed (List.reverse (List.range 1 m)))
    in
    rounds size (\r -> List.sum (List.map2 (+) (up r) (down (r + 1)))) == size * m * (m + 1)


{-| `Array.filter isInfinite` over `m` Floats: none infinite on odd rounds, every tenth on even ones. -}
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


{-| `String.map Char.toUpper` over 20,000 lower-case letters, checked against upper-case literals. -}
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


{-| `String.filter ((/=) sep)` over 20,000 characters, two spaces and one comma in every ten: `sep` is a
space on even rounds (16,000 kept) and a comma on odd ones (18,000 kept). -}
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


{-| Two fused decodes per round of the bytes `1 .. 5`, each a `map` whose lambda captures the round number
`k` (eco's fused decoder applies such a lambda through the closure): `1 * k` and `1 + k`, summed over the
rounds: `2 size (size + 1) / 2 + size`. -}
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


{-| A loop rather than `rounds`, whose list of `size` round numbers would be millions long here. -}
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
