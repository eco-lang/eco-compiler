module FlatArrayCallbacks exposing
    ( benchFoldlBoxedAcc
    , benchFoldlFloat
    , benchFoldrInt
    , benchMapCaptured
    , benchMapChar
    , benchMapString
    , benchMapUnknown
    )

{-| `ArrayCallbacks`' work on eco/system's `FlatArray`: each workload does exactly what its `array-*`
twin does, at the same sizes and with the same checks, with `FlatArray.map`, `indexedMap`,
`initialize`, `foldl`, `foldr` and `toList` where the twin uses `Array`'s, so each pair's figures
compare directly. A `FlatArray` is one flat `JsArray`, so a fold or map is one loop over it where
`Array`'s walks the tree's leaves and then the tail:

  - `benchFoldrInt` (flatarray-foldr-int): `foldr` with a lambda and with `(+)`, and `toList`.
  - `benchFoldlFloat` (flatarray-foldl-float): `foldl` with a `Float` accumulator.
  - `benchFoldlBoxedAcc` (flatarray-foldl-boxed-acc): `foldl` with a record accumulator.
  - `benchMapString` (flatarray-map-string): `map String.length` over `String` elements.
  - `benchMapChar` (flatarray-map-char): `map` over a `FlatArray Char` to `Char`.
  - `benchMapCaptured` (flatarray-map-captured): `map` and `indexedMap` with lambdas that capture.
  - `benchMapUnknown` (flatarray-map-unknown): `map` with a callback taken from a list of three
    functions, so no single function is known at the call.

A `FlatArray` has no `push`: where the twin pushes one element on per pass, these append a
one-element array, which copies the whole array once more per pass (`push`). Every other step is the
twin's own.

Each builds its input once and then makes `passes` passes over it. A pass depends on its number (an
initial accumulator, a pushed element or an added constant), so no two passes compute the same thing.
Every result is checked exactly against a closed form or a recount over a `List`, which does not use
the kernel under test. Every value stays below 2^53, so the checks are exact in JavaScript too.

-}

import FlatArray exposing (FlatArray)


passes : Int
passes =
    10


{-| 0 + 1 + ... + (n - 1).
-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)


{-| The pass numbers 1 to `passes`.
-}
passList : List Int
passList =
    List.range 1 passes


{-| `FlatArray.foldr` over `size` Ints with a lambda and with `(+)`, and the sum of `FlatArray.toList`.
-}
benchFoldrInt : Int -> Bool
benchFoldrInt size =
    let
        arr =
            FlatArray.initialize size identity

        tri =
            triangle size

        passOk p =
            (FlatArray.foldr (\x acc -> acc + x + p) 0 arr == tri + p * size)
                && (FlatArray.foldr (+) p arr == tri + p)
                && (List.foldl (+) p (FlatArray.toList arr) == tri + p)
    in
    List.all passOk passList


{-| `FlatArray.foldl` over `size` Floats with a `Float` accumulator. Every value is a multiple of 0.5 below
2^53, so the sums are exact.
-}
benchFoldlFloat : Int -> Bool
benchFoldlFloat size =
    let
        arr =
            FlatArray.initialize size toFloat

        half =
            toFloat (triangle size) * 0.5

        passOk p =
            FlatArray.foldl (\x acc -> acc + x * 0.5) (toFloat p) arr == toFloat p + half
    in
    List.all passOk passList


{-| `FlatArray.foldl` over `size` Ints with a record accumulator, a new record per element.
-}
benchFoldlBoxedAcc : Int -> Bool
benchFoldlBoxedAcc size =
    let
        arr =
            FlatArray.initialize size identity

        tri =
            triangle size

        passOk p =
            let
                r =
                    FlatArray.foldl (\x acc -> { n = acc.n + x, m = max acc.m (x + p) }) { n = p, m = 0 } arr
            in
            (r.n == p + tri) && (r.m == size - 1 + p)
    in
    List.all passOk passList


{-| `arr` with `x` added at the end: `Array.push`'s result, by copying.
-}
push : a -> FlatArray a -> FlatArray a
push x arr =
    FlatArray.append arr (FlatArray.repeat 1 x)


{-| The number of characters in the decimal form of `i`.
-}
digits : Int -> Int
digits i =
    String.length (String.fromInt i)


{-| `FlatArray.map String.length` over `size` Strings, each pass with one more String pushed on, summed
with `FlatArray.foldl (+)`. The expected sum is recounted over a `List`.
-}
benchMapString : Int -> Bool
benchMapString size =
    let
        arr =
            FlatArray.initialize size String.fromInt

        total =
            List.foldl (\i acc -> acc + digits i) 0 (List.range 0 (size - 1))

        passOk p =
            FlatArray.foldl (+) 0 (FlatArray.map String.length (push (String.fromInt (p * 1000)) arr))
                == total
                + digits (p * 1000)
    in
    List.all passOk passList


{-| The upper-case form of a lower-case ASCII letter.
-}
upper : Char -> Char
upper c =
    Char.fromCode (Char.toCode c - 32)


{-| The lower-case letter at position `i` of the cycle `a` to `z`.
-}
letterAt : Int -> Char
letterAt i =
    Char.fromCode (97 + modBy 26 i)


{-| `FlatArray.map upper` over a `FlatArray Char` of `size` letters with one letter pushed on, then the
upper-case `Q`s counted with `FlatArray.foldl`. The expected count is recounted over a `List`.
-}
benchMapChar : Int -> Bool
benchMapChar size =
    let
        arr =
            FlatArray.initialize size letterAt

        qs =
            List.length (List.filter (\i -> letterAt i == 'q') (List.range 0 (size - 1)))

        passOk p =
            let
                pushed =
                    letterAt p

                extra =
                    if pushed == 'q' then
                        1

                    else
                        0
            in
            FlatArray.foldl
                (\c n ->
                    if c == 'Q' then
                        n + 1

                    else
                        n
                )
                0
                (FlatArray.map upper (push pushed arr))
                == qs
                + extra
    in
    List.all passOk passList


{-| `FlatArray.map` and `FlatArray.indexedMap` over `size` Ints with lambdas that capture `k`, `j` and the
pass number, summed with `FlatArray.foldl (+)`.
-}
benchMapCaptured : Int -> Bool
benchMapCaptured size =
    let
        arr =
            FlatArray.initialize size identity

        tri =
            triangle size

        k =
            modBy 7 size + 2

        j =
            modBy 5 size + 1

        passOk p =
            (FlatArray.foldl (+) 0 (FlatArray.map (\x -> x * k + j + p) arr) == k * tri + (j + p) * size)
                && (FlatArray.foldl (+) 0 (FlatArray.indexedMap (\i x -> x + i * k + p) arr) == tri + k * tri + p * size)
    in
    List.all passOk passList


{-| `FlatArray.map` over `size` Ints with each of three functions from a list in turn, `passes` rounds.
The callback at the `FlatArray.map` is any of the three, so no single one is known there. A round adds 2
to every element.
-}
benchMapUnknown : Int -> Bool
benchMapUnknown size =
    let
        arr =
            FlatArray.initialize size identity

        fs =
            [ \x -> x + 3, \x -> x - 1, \x -> negate (negate x) ]

        round _ acc =
            List.foldl (\f a -> FlatArray.map f a) acc fs

        result =
            List.foldl round arr passList
    in
    FlatArray.foldl (+) 0 result == triangle size + 2 * passes * size
