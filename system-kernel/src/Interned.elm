module Interned exposing
    ( Interned, Interner
    , empty, intern, value, hashed, id, size, byId
    )

{-| Values interned into a table that numbers them: hash-consing with dense ids.

An `Interner a` holds one canonical copy of each distinct value interned into it, as a `Hashed a`, and
numbers them 0 upward in interning order. `intern` is the only way to make an `Interned a`, so two
`Interned` values from one interner have equal ids exactly when their values are equal: a side table
keyed by `id` is an `Array`, and an interned value built from interned parts (by their ids) is
hash-consed bottom-up.

`intern` probes with the value's hash (eco's value hash: a key built from `Int`s, `String`s and other
small fields hashes in time proportional to its own fields) and makes the `Hashed` copy only on a miss.


# Types

@docs Interned, Interner


# Interning

@docs empty, intern, value, hashed, id, size, byId

-}

import Array exposing (Array)
import Hash exposing (Hashed)
import Kv exposing (Kv)


{-| A value interned by an `Interner`: its id and its canonical copy.
-}
type Interned a
    = Interned Int (Hashed a)


{-| A table of canonical values: each distinct value interned, by value and by id.
-}
type Interner a
    = Interner (Kv a (Interned a)) (Array (Interned a))


{-| The interner with nothing in it.
-}
empty : Interner a
empty =
    Interner Kv.empty Array.empty


{-| Returns the canonical `Interned` of `x`, adding it with the next id if it is new.
-}
intern : a -> Interner a -> ( Interned a, Interner a )
intern x ((Interner byValue byIndex) as interner) =
    case Kv.get x byValue of
        Just i ->
            ( i, interner )

        Nothing ->
            let
                i : Interned a
                i =
                    Interned (Array.length byIndex) (Hash.hashed x)
            in
            ( i, Interner (Kv.insert x i byValue) (Array.push i byIndex) )


{-| The interned value.
-}
value : Interned a -> a
value (Interned _ h) =
    Hash.value h


{-| The interned value's canonical `Hashed` copy, the one the interner holds: a node of a hash-consed
structure can keep its children as these, and each child is then one shared object that hashes by its
stored hash.
-}
hashed : Interned a -> Hashed a
hashed (Interned _ h) =
    h


{-| The id: 0 upward in interning order, unique to the value within its interner.
-}
id : Interned a -> Int
id (Interned i _) =
    i


{-| The number of distinct values interned.
-}
size : Interner a -> Int
size (Interner _ byIndex) =
    Array.length byIndex


{-| The interned value with id `i`, if there is one.
-}
byId : Int -> Interner a -> Maybe (Interned a)
byId i (Interner _ byIndex) =
    Array.get i byIndex
