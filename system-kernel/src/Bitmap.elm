module Bitmap exposing (index, popCount32)

{-| A table of 32 slots, most of them empty, can be stored without the empty ones: an array holds
the occupied slots in order, and a bitmap, an `Int` with one bit for each slot, says which those
are. The place of a slot in the array is then the number of occupied slots before it. This module
counts the bits that give that number.

A bitmap is the low 32 bits of an `Int`, with slot 0 at the lowest bit.

@docs index, popCount32

-}

import Eco.Kernel.Bitmap


{-| Returns the number of set bits of `bitmap` below bit `i`: the position of slot `i` in the array
of occupied slots, or the position to insert it at if its bit is not set.

`i` is taken modulo 32, and the bits of `bitmap` above the low 32 are ignored.

    index 13 3 == 2

-}
index : Int -> Int -> Int
index =
    Eco.Kernel.Bitmap.index


{-| Returns the number of set bits among the low 32 bits of an `Int` from -2^53 to 2^53.
-}
popCount32 : Int -> Int
popCount32 =
    Eco.Kernel.Bitmap.popCount32
