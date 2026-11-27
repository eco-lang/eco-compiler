module Hash exposing (Hashed, hashed, value)

{-| Values that carry their hash.

A `Hashed` value carries its hash with it, so that hashing it again, or hashing anything built from
it, costs no walk of the value. Keep the parts of a recursive structure as `Hashed` and each node
hashes in time proportional to its own number of fields: the basis of hash-consing (sharing one
copy of each distinct structure, with `HashedSet.intern`). The hash itself is never shown: `==`,
`HashedSet`, `HashedDict`, `SeqDict`, `SeqSet` and `Kv` use it.

In native code `hashed (Ctor ...)` of a constructor built in place allocates nothing more than the
constructor's own object, which then carries its hash, and so does `hashed` of a long `String`.

The hash reads every unit of a `String` and every byte of `Bytes`, but only a bounded part of a large
structure (256 elements, entries or fields in all, and 16 levels of nesting); a `Hashed` part counts as
its stored hash, so a structure built from `Hashed` parts is told apart by them however deep it is.

@docs Hashed, hashed, value

-}

import Eco.Kernel.FNV


{-| A value paired with its hash.

`==` on two `Hashed` values is `==` on their values (the hashes are compared first, so two
different values are usually told apart without looking at them), and `Debug.toString` prints the
value alone. Hashing a value that contains a `Hashed` reads its stored hash instead of walking it.

-}
type Hashed a
    = Hashed a


{-| Pair a value with its hash, computing the hash once.
-}
hashed : a -> Hashed a
hashed =
    Eco.Kernel.FNV.hashed


{-| The value, the same one given to `hashed`.
-}
value : Hashed a -> a
value =
    Eco.Kernel.FNV.value
