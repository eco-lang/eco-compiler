module FlatArrayCallbacks exposing
    ( benchFoldlBoxedAcc
    , benchFoldlFloat
    , benchFoldrInt
    , benchMapCaptured
    , benchMapChar
    , benchMapString
    , benchMapUnknown
    )

{-| These workloads do the work of `ArrayCallbacks` on eco/system's `FlatArray`, to show what a flat
layout changes. Each takes a size and returns whether its results were right.

A `FlatArray` keeps its elements in one block, so a fold or a map is one loop over it, where an
`Array` is a tree of small blocks. Each workload here has a twin of the same name in
`ArrayCallbacks`, and apart from `push` it uses the `FlatArray` function of the same name wherever
the twin uses an `Array` one:

  - `benchFoldrInt` (flatarray-foldr-int): `foldr` with a lambda and with `(+)`, and `toList`.
  - `benchFoldlFloat` (flatarray-foldl-float): `foldl` with a `Float` accumulator.
  - `benchFoldlBoxedAcc` (flatarray-foldl-boxed-acc): `foldl` with a record accumulator.
  - `benchMapString` (flatarray-map-string): `map String.length` over `String` elements.
  - `benchMapChar` (flatarray-map-char): `map` over a `FlatArray Char` to `Char`.
  - `benchMapCaptured` (flatarray-map-captured): `map` and `indexedMap` with lambdas that capture.
  - `benchMapUnknown` (flatarray-map-unknown): `map` with a callback taken from a list of three
    functions.

`FlatArray` has no `push`. Where a twin pushes an element, in `benchMapString` and `benchMapChar`,
the workload here appends a one-element array, which copies the whole input once more per pass.

A workload builds its input once and then runs `passes` passes. The pass number enters each pass, as
an initial accumulator, an appended element or an added constant. `benchMapUnknown` is the
exception: each of its rounds maps the result of the round before.

The expected results come from closed forms, or from a recount over a `List`. The checks are meant
for sizes from 1 to 10,000,000, where the numbers stay below 2^53 and so are exact in JavaScript
too.

-}

import FlatArray exposing (FlatArray)


{-| The number of passes a workload makes, or of rounds in `benchMapUnknown`.
-}
passes : Int
passes =
    10


{-| Returns 0 + 1 + ... + (n - 1).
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


{-| Sums `size` Ints with `FlatArray.foldr`, once with a lambda and once with `(+)`, and again by
folding the list that `FlatArray.toList` gives.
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


{-| Sums the halves of `size` Floats with `FlatArray.foldl` and a `Float` accumulator. The halves
are multiples of 0.5, so the sums are exact.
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


{-| Finds the sum and the largest of `size` Ints in one `FlatArray.foldl` whose accumulator is a
record. The pass number is added to both.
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


{-| Returns `arr` with `x` added at the end.
-}
push : a -> FlatArray a -> FlatArray a
push x arr =
    FlatArray.append arr (FlatArray.repeat 1 x)


{-| Returns the number of characters in the decimal form of `i`.
-}
digits : Int -> Int
digits i =
    String.length (String.fromInt i)


{-| Maps `String.length` over `size` decimal Strings and sums the lengths, each pass first appending
one more String to the same input. The expected sum is recounted over a `List`.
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


{-| Returns the upper-case form of a lower-case ASCII letter.
-}
upper : Char -> Char
upper c =
    Char.fromCode (Char.toCode c - 32)


{-| Returns the lower-case letter at position `i` of the alphabet, repeated without end.
-}
letterAt : Int -> Char
letterAt i =
    Char.fromCode (97 + modBy 26 i)


{-| Maps `upper` over `size` letters and counts the `Q`s, each pass first appending one more letter
to the same input. The expected count is recounted over a `List`.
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


{-| Maps `size` Ints with `FlatArray.map` and with `FlatArray.indexedMap`, and sums each result.
The lambdas capture the pass number and one or two numbers worked out from `size`.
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


{-| Maps `size` Ints with each of three functions in turn, in `passes` rounds. One `FlatArray.map`
serves all three, taking its callback from a list. A round adds 2 to every element.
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
