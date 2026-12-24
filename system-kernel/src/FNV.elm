module FNV exposing (hash)

{-| A hash table needs a number computed from each key, and Elm code that does not know the type of
a key has no way to compute one. This module gives access to a kernel function that hashes a value
of any type.

The hash follows `==`, so it can stand in for the first step of a comparison: values with different
hashes are different, and values with the same hash still have to be compared.

@docs hash

-}

import Eco.Kernel.FNV


{-| Returns the hash of a value, a number from 0 to 2^32 - 1.

Two values that are equal by `==` have the same hash. Different values can share one, and large
values that differ only in a part the hash does not read do. The `Hash` module says more about that.

The number for a value depends on the kernel that computes it, so it is of use only within one run
of a program, not to be stored or sent elsewhere.

-}
hash : a -> Int
hash =
    Eco.Kernel.FNV.hash
