module Interned exposing
    ( Interned, Interner
    , empty, intern, value, hashed, id, size, byId
    )

{-| Comparing large values, or using them as keys, is slow when it is done often. This module gives
each distinct value a small number, its _id_, which can be compared or used as a key instead.

An [`Interner`](#Interner) is a table of values. To _intern_ a value is to look it up there, adding
it if no equal value is present. The first copy interned is the _canonical_ one, which later equal
values are answered with. Ids count up from 0 in the order the values were added, so data about
interned values can be kept in an `Array` indexed by id. A structure whose nodes name their parts by
id can be interned from the bottom up.

An interner is immutable, so adding a value gives a new one. Ids can be compared when they come from
one line of interners, each made from the one before. Two different values added to the same
interner separately, giving two new interners, get the same id, and nothing in an
[`Interned`](#Interned) tells which interner it came from.


# Types

@docs Interned, Interner


# Interning

@docs empty, intern, value, hashed, id, size, byId

-}

import Array exposing (Array)
import Hash exposing (Hashed)
import Kv exposing (Kv)


{-| A value that has been interned, with its id. [`intern`](#intern) makes one, and
[`byId`](#byId) finds one again.

Within one line of interners, two of these whose values are equal by `==` have the same id, and two
with the same id hold the same copy.

-}
type Interned a
    = Interned Int (Hashed a)


{-| A table of distinct values, numbered from 0 in the order they were added. No two of its values
are equal by `==`. It starts as [`empty`](#empty) and grows by [`intern`](#intern); values are never
removed.
-}
type Interner a
    = Interner (Kv a (Interned a)) (Array (Interned a))


{-| The interner with nothing in it.
-}
empty : Interner a
empty =
    Interner Kv.empty Array.empty


{-| Returns the interned form of `x`, and the interner that holds it. If a value equal to `x` is
present, that one is returned and the interner is unchanged. Otherwise `x` is added with the next
id.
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


{-| Returns the canonical copy of the value.
-}
value : Interned a -> a
value (Interned _ h) =
    Hash.value h


{-| Returns the canonical copy of the value, paired with its hash. A larger structure can keep its
parts as these, so that hashing it seldom has to walk a part again, as [`Hash`](Hash) describes.
-}
hashed : Interned a -> Hashed a
hashed (Interned _ h) =
    h


{-| Returns the id, which is the number of values that were in the interner when this one was added.
-}
id : Interned a -> Int
id (Interned i _) =
    i


{-| Returns the number of values in the interner, which is also the next id.
-}
size : Interner a -> Int
size (Interner _ byIndex) =
    Array.length byIndex


{-| Returns the interned value with id `i`, or `Nothing` if the interner has none.
-}
byId : Int -> Interner a -> Maybe (Interned a)
byId i (Interner _ byIndex) =
    Array.get i byIndex
