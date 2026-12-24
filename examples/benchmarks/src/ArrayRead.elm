module ArrayRead exposing
    ( benchBsearch1m
    , benchGet1k
    , benchGet1m
    , benchGet1mBoxed
    , benchGet1mFloat
    , benchGet32
    , benchGetSeq1m
    )

{-| Times reading an `Array` by index with `Array.get`, whose cost depends on the array's length.
`FlatArrayRead` does the same work on eco/system's `FlatArray`, to compare with.

An `Array` is a tree whose nodes have up to 32 children and whose leaves hold 32 elements each. The
elements after the last multiple of 32 are kept outside the tree, in the _tail_, but every length used
here is a multiple of 32, so the tail is empty and every read walks the tree from its root to a leaf:

  - `benchGet32` (array-get-32): 32 Ints, one node above the leaf.
  - `benchGet1k` (array-get-1k): 1,024 Ints, also one node above the leaf.
  - `benchGet1m` (array-get-1m): 1,000,000 Ints, scattered, three nodes above the leaf.
  - `benchGet1mFloat` (array-get-1m-float): the same over Floats.
  - `benchGet1mBoxed` (array-get-1m-boxed): the same over records.
  - `benchGetSeq1m` (array-get-seq-1m): 1,000,000 Ints read in index order.
  - `benchBsearch1m` (array-bsearch-1m): binary search of a sorted array of 1,000,000 Ints, where
    each read decides where the next one goes.

`size` is the number of reads (of lookups, in the binary search), rounded down to whole passes, but
at least one pass. Every read workload but `benchGetSeq1m` steps by a stride coprime to the length
and about 0.618 of it, so that consecutive reads land far apart. A pass starts one index further on
than the pass before, wrapping at the end.

Outside the binary search, a pass reads every element once, and element `i` adds `3 * i + 1` to the
sum, whether it is an Int, a Float or a record. The sum of a pass therefore has a closed form, which
is the check. The binary search looks up every value below twice the length once per pass. Half of
them are present, and the check is the sum of `index + 1` over those. For a `size` of up to
1,000,000,000 the sums stay below 2^53, so the checks are exact in JavaScript too.

-}

import Array exposing (Array)


{-| Returns 0 + 1 + ... + (n - 1).

The even factor is halved before the multiplication, because `//` works on 32 bits in JavaScript and
the product can be larger than that.

-}
triangle : Int -> Int
triangle n =
    if modBy 2 n == 0 then
        (n // 2) * (n - 1)

    else
        n * ((n - 1) // 2)


{-| Returns the greatest common divisor of two numbers that are not negative.
-}
gcd : Int -> Int -> Int
gcd a b =
    if b == 0 then
        a

    else
        gcd b (modBy b a)


{-| Returns the largest step at or below 0.618 of `len` that is coprime to it, or 1 when there is none.
Stepping by it from any start, wrapping at `len`, visits every index below `len` once before coming
back.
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


{-| Returns the number of whole passes over `len` elements in `size` reads, at least one.
-}
passCount : Int -> Int -> Int
passCount len size =
    max 1 (size // len)


{-| Returns the index `stride` after `i`, wrapping at `len`. Both `i` and `stride` must be below `len`.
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


{-| Returns the sum that `passes` passes over `len` elements give when element `i` adds `3 * i + 1`.
-}
expectedSum : Int -> Int -> Int
expectedSum len passes =
    passes * (3 * triangle len + len)


{-| Returns `acc` plus `left` elements of `arr`, read from index `i` on by `stride`, wrapping at `len`,
the array's length.
-}
sumInts : Array Int -> Int -> Int -> Int -> Int -> Int -> Int
sumInts arr len stride left i acc =
    if left == 0 then
        acc

    else
        case Array.get i arr of
            Just v ->
                sumInts arr len stride (left - 1) (step len stride i) (acc + v)

            Nothing ->
                acc


{-| Returns `acc` plus the sums of passes `p` to `passes - 1`. A pass reads `len` elements, and pass `p`
starts at index `p mod len`.
-}
passesInts : Array Int -> Int -> Int -> Int -> Int -> Int -> Int
passesInts arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesInts arr len stride passes (p + 1) (sumInts arr len stride len (modBy len p) acc)


{-| Reads an `Array Int` of `len` elements in `passCount len size` passes, stepping by `stride`, and
returns whether the sum is right.
-}
readInts : Int -> Int -> Int -> Bool
readInts len stride size =
    let
        passes =
            passCount len size
    in
    passesInts (Array.initialize len (\i -> 3 * i + 1)) len stride passes 0 0 == expectedSum len passes


{-| Reads an `Array Int` of 32 elements, scattered, in as many whole passes as fit in `size` reads
but at least one, and checks the sum.
-}
benchGet32 : Int -> Bool
benchGet32 size =
    readInts 32 (coprimeStride 32) size


{-| Reads an `Array Int` of 1,024 elements, scattered, in as many whole passes as fit in `size`
reads but at least one, and checks the sum.
-}
benchGet1k : Int -> Bool
benchGet1k size =
    readInts 1024 (coprimeStride 1024) size


{-| Reads an `Array Int` of 1,000,000 elements, scattered, in as many whole passes as fit in `size`
reads but at least one, and checks the sum.
-}
benchGet1m : Int -> Bool
benchGet1m size =
    readInts 1000000 (coprimeStride 1000000) size


{-| Reads an `Array Int` of 1,000,000 elements, in index order, in as many whole passes as fit in
`size` reads but at least one, and checks the sum.
-}
benchGetSeq1m : Int -> Bool
benchGetSeq1m size =
    readInts 1000000 1 size


{-| Does for Floats what `sumInts` does for Ints.
-}
sumFloats : Array Float -> Int -> Int -> Int -> Int -> Float -> Float
sumFloats arr len stride left i acc =
    if left == 0 then
        acc

    else
        case Array.get i arr of
            Just v ->
                sumFloats arr len stride (left - 1) (step len stride i) (acc + v)

            Nothing ->
                acc


{-| Does for Floats what `passesInts` does for Ints.
-}
passesFloats : Array Float -> Int -> Int -> Int -> Int -> Float -> Float
passesFloats arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesFloats arr len stride passes (p + 1) (sumFloats arr len stride len (modBy len p) acc)


{-| Reads an `Array Float` of 1,000,000 elements, scattered, in as many whole passes as fit in
`size` reads but at least one, and checks the sum.

The elements are whole numbers, so the Float sum is exact while it stays below 2^53.

-}
benchGet1mFloat : Int -> Bool
benchGet1mFloat size =
    let
        len =
            1000000

        passes =
            passCount len size

        arr =
            Array.initialize len (\i -> toFloat (3 * i + 1))
    in
    passesFloats arr len (coprimeStride len) passes 0 0 == toFloat (expectedSum len passes)


{-| An element of the array of records. Element `i` has `lo = i` and `hi = 2 * i + 1`, which add up to
`3 * i + 1`, so `expectedSum` holds for records too.
-}
type alias Pair =
    { lo : Int, hi : Int }


{-| Does for records what `sumInts` does for Ints, adding both fields of each.
-}
sumPairs : Array Pair -> Int -> Int -> Int -> Int -> Int -> Int
sumPairs arr len stride left i acc =
    if left == 0 then
        acc

    else
        case Array.get i arr of
            Just r ->
                sumPairs arr len stride (left - 1) (step len stride i) (acc + r.lo + r.hi)

            Nothing ->
                acc


{-| Does for records what `passesInts` does for Ints.
-}
passesPairs : Array Pair -> Int -> Int -> Int -> Int -> Int -> Int
passesPairs arr len stride passes p acc =
    if p == passes then
        acc

    else
        passesPairs arr len stride passes (p + 1) (sumPairs arr len stride len (modBy len p) acc)


{-| Reads an `Array` of 1,000,000 records, scattered, in as many whole passes as fit in `size` reads
but at least one, and checks the sum of the fields.
-}
benchGet1mBoxed : Int -> Bool
benchGet1mBoxed size =
    let
        len =
            1000000

        passes =
            passCount len size

        arr =
            Array.initialize len (\i -> { lo = i, hi = 2 * i + 1 })
    in
    passesPairs arr len (coprimeStride len) passes 0 0 == expectedSum len passes


{-| Returns the index of `target` in `arr`, sorted in ascending order, between `lo` (included) and `hi`
(excluded), or -1 when it is not there.
-}
search : Array Int -> Int -> Int -> Int -> Int
search arr target lo hi =
    if lo >= hi then
        -1

    else
        let
            mid =
                (lo + hi) // 2
        in
        case Array.get mid arr of
            Just v ->
                if v == target then
                    mid

                else if v < target then
                    search arr target (mid + 1) hi

                else
                    search arr target lo mid

            Nothing ->
                -1


{-| Returns `acc` plus `index + 1` for each target found, over `left` targets from `q` on by `stride`,
wrapping at `range`.
-}
searchAll : Array Int -> Int -> Int -> Int -> Int -> Int -> Int -> Int
searchAll arr len range stride left q acc =
    if left == 0 then
        acc

    else
        let
            found =
                search arr q 0 len
        in
        searchAll arr len range stride (left - 1) (step range stride q) (acc + found + 1)


{-| Returns `acc` plus what passes `p` to `passes - 1` of `searchAll` add. A pass looks up `2 * len`
targets, and pass `p` starts at target `p mod (2 * len)`.
-}
passesSearch : Array Int -> Int -> Int -> Int -> Int -> Int -> Int
passesSearch arr len stride passes p acc =
    let
        range =
            2 * len
    in
    if p == passes then
        acc

    else
        passesSearch arr len stride passes (p + 1) (searchAll arr len range stride range (modBy range p) acc)


{-| Looks up values by binary search in an `Array` of the first 1,000,000 odd numbers, in as many
whole passes as fit in `size` lookups but at least one, and checks the sum of `index + 1` over the
values found.

A pass looks up every value below 2,000,000 once. An odd `v` is found at `(v - 1) / 2`. An even one is
not found and adds nothing. So a pass adds `triangle len + len`.

-}
benchBsearch1m : Int -> Bool
benchBsearch1m size =
    let
        len =
            1000000

        passes =
            passCount (2 * len) size

        arr =
            Array.initialize len (\i -> 2 * i + 1)
    in
    passesSearch arr len (coprimeStride (2 * len)) passes 0 0 == passes * (triangle len + len)
