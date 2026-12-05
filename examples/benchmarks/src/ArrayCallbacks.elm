module ArrayCallbacks exposing
    ( benchFoldlBoxedAcc
    , benchFoldlFloat
    , benchFoldrInt
    , benchMapCaptured
    , benchMapChar
    , benchMapString
    , benchMapUnknown
    )

{-| The `Array` operations whose kernels call back into Elm (`JsArray.map`, `indexedMap`,
`initialize`, `foldl`, `foldr`), each as the main work, one workload per kind of element, accumulator
or callback that `plans/eco-span-03-jsarray.md` treats differently (its phase PB):

  - `benchFoldrInt` (array-foldr-int): `Array.foldr` with a lambda and with `(+)`, and `Array.toList`.
  - `benchFoldlFloat` (array-foldl-float): `Array.foldl` with a `Float` accumulator.
  - `benchFoldlBoxedAcc` (array-foldl-boxed-acc): `Array.foldl` with a record accumulator.
  - `benchMapString` (array-map-string): `Array.map String.length`, a global function over `String`
    elements that allocates nothing.
  - `benchMapChar` (array-map-char): `Array.map` over an `Array Char` to `Char`.
  - `benchMapCaptured` (array-map-captured): `Array.map` and `indexedMap` with lambdas that capture.
  - `benchMapUnknown` (array-map-unknown): `Array.map` with a callback taken from a list of three
    functions, so no single function is known at the call.

Each builds its input once and then makes `passes` passes over it. A pass depends on its number (an
initial accumulator, a pushed element or an added constant), so no two passes compute the same thing.
Every result is checked exactly against a closed form or a recount over a `List`, which does not use
the kernel under test. Every value stays below 2^53, so the checks are exact in JavaScript too.

-}

import Array exposing (Array)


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


{-| `Array.foldr` over `size` Ints with a lambda and with `(+)`, and the sum of `Array.toList`.
-}
benchFoldrInt : Int -> Bool
benchFoldrInt size =
    let
        arr =
            Array.initialize size identity

        tri =
            triangle size

        passOk p =
            (Array.foldr (\x acc -> acc + x + p) 0 arr == tri + p * size)
                && (Array.foldr (+) p arr == tri + p)
                && (List.foldl (+) p (Array.toList arr) == tri + p)
    in
    List.all passOk passList


{-| `Array.foldl` over `size` Floats with a `Float` accumulator. Every value is a multiple of 0.5 below
2^53, so the sums are exact.
-}
benchFoldlFloat : Int -> Bool
benchFoldlFloat size =
    let
        arr =
            Array.initialize size toFloat

        half =
            toFloat (triangle size) * 0.5

        passOk p =
            Array.foldl (\x acc -> acc + x * 0.5) (toFloat p) arr == toFloat p + half
    in
    List.all passOk passList


{-| `Array.foldl` over `size` Ints with a record accumulator, a new record per element.
-}
benchFoldlBoxedAcc : Int -> Bool
benchFoldlBoxedAcc size =
    let
        arr =
            Array.initialize size identity

        tri =
            triangle size

        passOk p =
            let
                r =
                    Array.foldl (\x acc -> { n = acc.n + x, m = max acc.m (x + p) }) { n = p, m = 0 } arr
            in
            (r.n == p + tri) && (r.m == size - 1 + p)
    in
    List.all passOk passList


{-| The number of characters in the decimal form of `i`.
-}
digits : Int -> Int
digits i =
    String.length (String.fromInt i)


{-| `Array.map String.length` over `size` Strings, each pass with one more String pushed on, summed
with `Array.foldl (+)`. The expected sum is recounted over a `List`.
-}
benchMapString : Int -> Bool
benchMapString size =
    let
        arr =
            Array.initialize size String.fromInt

        total =
            List.foldl (\i acc -> acc + digits i) 0 (List.range 0 (size - 1))

        passOk p =
            Array.foldl (+) 0 (Array.map String.length (Array.push (String.fromInt (p * 1000)) arr))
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


{-| `Array.map upper` over an `Array Char` of `size` letters with one letter pushed on, then the
upper-case `Q`s counted with `Array.foldl`. The expected count is recounted over a `List`.
-}
benchMapChar : Int -> Bool
benchMapChar size =
    let
        arr =
            Array.initialize size letterAt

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
            Array.foldl
                (\c n ->
                    if c == 'Q' then
                        n + 1

                    else
                        n
                )
                0
                (Array.map upper (Array.push pushed arr))
                == qs
                + extra
    in
    List.all passOk passList


{-| `Array.map` and `Array.indexedMap` over `size` Ints with lambdas that capture `k`, `j` and the
pass number, summed with `Array.foldl (+)`.
-}
benchMapCaptured : Int -> Bool
benchMapCaptured size =
    let
        arr =
            Array.initialize size identity

        tri =
            triangle size

        k =
            modBy 7 size + 2

        j =
            modBy 5 size + 1

        passOk p =
            (Array.foldl (+) 0 (Array.map (\x -> x * k + j + p) arr) == k * tri + (j + p) * size)
                && (Array.foldl (+) 0 (Array.indexedMap (\i x -> x + i * k + p) arr) == tri + k * tri + p * size)
    in
    List.all passOk passList


{-| `Array.map` over `size` Ints with each of three functions from a list in turn, `passes` rounds.
The callback at the `Array.map` is any of the three, so no single one is known there. A round adds 2
to every element.
-}
benchMapUnknown : Int -> Bool
benchMapUnknown size =
    let
        arr =
            Array.initialize size identity

        fs =
            [ \x -> x + 3, \x -> x - 1, \x -> negate (negate x) ]

        round _ acc =
            List.foldl (\f a -> Array.map f a) acc fs

        result =
            List.foldl round arr passList
    in
    Array.foldl (+) 0 result == triangle size + 2 * passes * size
