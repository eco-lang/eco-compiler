module FlatArrayRead exposing
    ( benchBsearch1m
    , benchGet1k
    , benchGet1m
    , benchGet1mBoxed
    , benchGet1mFloat
    , benchGet32
    , benchGetSeq1m
    )

{-| `ArrayRead`'s work on eco/system's `FlatArray`: every workload reads a `FlatArray` with
`FlatArray.get` exactly where its `array-*` twin reads an `Array` with `Array.get`, at the same
lengths, strides and checks, so each pair's figures compare directly. A `FlatArray` is one flat heap
array (an Int or Float one unboxed), so a read is a bounds check and one load at every length, where
`Array.get` walks one tree level per five bits of the index:

  - `benchGet32` (flatarray-get-32): 32 Ints (array-get-32's, all in `Array`'s tail).
  - `benchGet1k` (flatarray-get-1k): 1,024 Ints.
  - `benchGet1m` (flatarray-get-1m): 1,000,000 Ints, scattered.
  - `benchGet1mFloat` (flatarray-get-1m-float): the same over Floats.
  - `benchGet1mBoxed` (flatarray-get-1m-boxed): the same over records.
  - `benchGetSeq1m` (flatarray-get-seq-1m): 1,000,000 Ints read in index order.
  - `benchBsearch1m` (flatarray-bsearch-1m): binary search of 1,000,000 sorted Ints.

`size` is the number of reads, rounded down to whole passes (at least one). A pass reads every
element once, stepping by a stride coprime to the length (about 0.618 of it, so consecutive reads
land far apart), from a start that moves with the pass number, so no two passes are the same. Element
`i` holds `3 * i + 1` (as a Float, or as fields `i` and `2 * i + 1` of a record), so every pass sums
to a closed form, which is the check. The binary search looks up every value below twice the length
once per pass, half of them present, and checks the number found and their indexes the same way.
Every value stays below 2^53, so the checks are exact in JavaScript too.

-}

import FlatArray exposing (FlatArray)


{-| 0 + 1 + ... + (n - 1).
-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)


gcd : Int -> Int -> Int
gcd a b =
    if b == 0 then
        a

    else
        gcd b (modBy b a)


{-| The largest step at or below 0.618 of `len` that is coprime to it, so that stepping by it from
any start visits every index below `len` once before coming back.
-}
coprimeStride : Int -> Int
coprimeStride len =
    let
        find s =
            if s <= 1 then
                1

            else if gcd len s == 1 then
                s

            else
                find (s - 1)
    in
    find ((len * 618) // 1000)


{-| The number of whole passes over `len` elements in `size` reads, at least one.
-}
passCount : Int -> Int -> Int
passCount len size =
    max 1 (size // len)


{-| The next index after `i` with step `stride`, below `len`.
-}
step : Int -> Int -> Int -> Int
step len stride i =
    let
        j =
            i + stride
    in
    if j >= len then
        j - len

    else
        j


{-| What `passes` passes over elements `3 * i + 1` sum to.
-}
expectedSum : Int -> Int -> Int
expectedSum len passes =
    passes * (3 * triangle len + len)


{-| Sum `left` elements of a `FlatArray Int` of length `len`, from index `i` by `stride`.
-}
sumInts : FlatArray Int -> Int -> Int -> Int -> Int -> Int -> Int
sumInts arr len stride left i acc =
    if left == 0 then
        acc

    else
        case FlatArray.get i arr of
            Just v ->
                sumInts arr len stride (left - 1) (step len stride i) (acc + v)

            Nothing ->
                acc


{-| `passes` passes of `sumInts`, pass `p` starting at index `p mod len`.
-}
passesInts : FlatArray Int -> Int -> Int -> Int -> Int -> Int -> Int
passesInts arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesInts arr len stride passes (p + 1) (sumInts arr len stride len (modBy len p) acc)


{-| Read a `FlatArray Int` of `len` elements `size` times by `stride`, and check the sum.
-}
readInts : Int -> Int -> Int -> Bool
readInts len stride size =
    let
        passes =
            passCount len size
    in
    passesInts (FlatArray.initialize len (\i -> 3 * i + 1)) len stride passes 0 0 == expectedSum len passes


{-| `size` reads of a `FlatArray Int` of 32 elements (the length of `array-get-32`).
-}
benchGet32 : Int -> Bool
benchGet32 size =
    readInts 32 (coprimeStride 32) size


{-| `size` reads of a `FlatArray Int` of 1,024 elements.
-}
benchGet1k : Int -> Bool
benchGet1k size =
    readInts 1024 (coprimeStride 1024) size


{-| `size` reads of a `FlatArray Int` of 1,000,000 elements, scattered.
-}
benchGet1m : Int -> Bool
benchGet1m size =
    readInts 1000000 (coprimeStride 1000000) size


{-| `size` reads of a `FlatArray Int` of 1,000,000 elements, in index order.
-}
benchGetSeq1m : Int -> Bool
benchGetSeq1m size =
    readInts 1000000 1 size


{-| Sum `left` elements of a `FlatArray Float` of length `len`, from index `i` by `stride`.
-}
sumFloats : FlatArray Float -> Int -> Int -> Int -> Int -> Float -> Float
sumFloats arr len stride left i acc =
    if left == 0 then
        acc

    else
        case FlatArray.get i arr of
            Just v ->
                sumFloats arr len stride (left - 1) (step len stride i) (acc + v)

            Nothing ->
                acc


passesFloats : FlatArray Float -> Int -> Int -> Int -> Int -> Float -> Float
passesFloats arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesFloats arr len stride passes (p + 1) (sumFloats arr len stride len (modBy len p) acc)


{-| `size` reads of a `FlatArray Float` of 1,000,000 elements, scattered. Every partial sum is a whole
number below 2^53, so the Float sum is exact.
-}
benchGet1mFloat : Int -> Bool
benchGet1mFloat size =
    let
        len =
            1000000

        passes =
            passCount len size

        arr =
            FlatArray.initialize len (\i -> toFloat (3 * i + 1))
    in
    passesFloats arr len (coprimeStride len) passes 0 0 == toFloat (expectedSum len passes)


type alias Pair =
    { lo : Int, hi : Int }


sumPairs : FlatArray Pair -> Int -> Int -> Int -> Int -> Int -> Int
sumPairs arr len stride left i acc =
    if left == 0 then
        acc

    else
        case FlatArray.get i arr of
            Just r ->
                sumPairs arr len stride (left - 1) (step len stride i) (acc + r.lo + r.hi)

            Nothing ->
                acc


passesPairs : FlatArray Pair -> Int -> Int -> Int -> Int -> Int -> Int
passesPairs arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesPairs arr len stride passes (p + 1) (sumPairs arr len stride len (modBy len p) acc)


{-| `size` reads of a `FlatArray` of 1,000,000 records `{ lo = i, hi = 2 * i + 1 }`, scattered.
-}
benchGet1mBoxed : Int -> Bool
benchGet1mBoxed size =
    let
        len =
            1000000

        passes =
            passCount len size

        arr =
            FlatArray.initialize len (\i -> { lo = i, hi = 2 * i + 1 })
    in
    passesPairs arr len (coprimeStride len) passes 0 0 == expectedSum len passes


{-| The index of `target` in the sorted `arr` between `lo` (included) and `hi` (excluded), or -1.
-}
search : FlatArray Int -> Int -> Int -> Int -> Int
search arr target lo hi =
    if lo >= hi then
        -1

    else
        let
            mid =
                (lo + hi) // 2
        in
        case FlatArray.get mid arr of
            Just v ->
                if v == target then
                    mid

                else if v < target then
                    search arr target (mid + 1) hi

                else
                    search arr target lo mid

            Nothing ->
                -1


{-| Look up `left` targets below `range` from `q` by `stride`, adding `index + 1` for each one found.
-}
searchAll : FlatArray Int -> Int -> Int -> Int -> Int -> Int -> Int -> Int
searchAll arr len range stride left q acc =
    if left == 0 then
        acc

    else
        let
            found =
                search arr q 0 len
        in
        searchAll arr len range stride (left - 1) (step range stride q) (acc + found + 1)


passesSearch : FlatArray Int -> Int -> Int -> Int -> Int -> Int -> Int
passesSearch arr len stride passes p acc =
    let
        range =
            2 * len
    in
    if p == passes then
        acc

    else
        passesSearch arr len stride passes (p + 1) (searchAll arr len range stride range (modBy range p) acc)


{-| `size` binary-search lookups in a `FlatArray` of 1,000,000 sorted odd Ints `2 * i + 1`. A pass looks
up every value below 2,000,000 once: the odd ones are found at `(v - 1) / 2`, the even ones are not
(adding `-1 + 1`), so a pass adds `triangle len + len`.
-}
benchBsearch1m : Int -> Bool
benchBsearch1m size =
    let
        len =
            1000000

        passes =
            passCount (2 * len) size

        arr =
            FlatArray.initialize len (\i -> 2 * i + 1)
    in
    passesSearch arr len (coprimeStride (2 * len)) passes 0 0 == passes * (triangle len + len)
