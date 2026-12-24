module Hash exposing (Hashed, hashed, value)

{-| Looking a value up in a `SeqDict` or a `Kv` hashes it, and hashing a large value takes time.
This module pairs a value with its hash, so that hashing the pair again, alone or as a part of a
larger value, seldom has to walk the value again.

It helps most with recursive structures. When the parts of a structure are kept as `Hashed`, hashing
a node uses the hash of each part, and seldom has to walk the part again. That makes hash-consing
cheap: keeping one copy of each distinct structure, which `HashedSet.intern` does. The module gives
no way to read the hash; `==` uses it, and so do `HashedSet`, `HashedDict`, `SeqDict`, `SeqSet` and
`Kv`.

In native code the pair often needs no object of its own. For a long `String`, or a constructor
written directly as the argument of `hashed`, the hash is usually kept in the value's own object.

The hash reads a `String` or `Bytes` whole, but only a part of a large structure. Of a list, for
example, it reads at most the first 256 elements. It reads nothing nested more than 16 levels deep.
Large values that differ only in what is left out have the same hash. They are still told apart by
`==`, only more slowly. A `Hashed` part counts as its own hash, so the limits start afresh inside
it.

@docs Hashed, hashed, value

-}

import Eco.Kernel.FNV


{-| A value paired with the hash of that value, made with `hashed`.

Two `Hashed` values are equal when their values are. The hashes are compared first, so different
values are usually told apart without comparing them. `Debug.toString` shows the value alone.

-}
type Hashed a
    = Hashed a



-- The constructor above is never applied or matched: the kernel functions below build and read a
-- representation of their own, which differs between hosts. It still has to be declared with its
-- one field: the native `Debug.toString` takes the type of the value from it.


{-| Returns a value paired with its hash.
-}
hashed : a -> Hashed a
hashed =
    Eco.Kernel.FNV.hashed


{-| Returns the value that was given to `hashed`.
-}
value : Hashed a -> a
value =
    Eco.Kernel.FNV.value
