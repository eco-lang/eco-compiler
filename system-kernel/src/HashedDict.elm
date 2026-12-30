module HashedDict exposing
    ( HashedDict
    , empty, singleton, insert, update, updateIfExists, remove
    , get, lookup, isEmpty, member, size, unorderedEquals
    , union, intersect, diff, merge
    , toList, fromList, keys, values
    , foldl, foldr, map, filter, filterMap, partition
    )

{-| Each operation of a [`SeqDict`](SeqDict) that is given a key hashes it, which is slow when the
key is a large structure. This module is a `SeqDict` whose keys are [`Hashed`](Hash#Hashed): each
carries its hash, so using the same key again seldom has to walk it.

Finding a key also compares it with the stored one by `==`. That can walk both when they are equal
but separate copies, and does not when they are the same object. [`lookup`](#lookup) and
[`keys`](#keys) give the stored keys, and [`HashedSet.intern`](HashedSet#intern) can keep a program
to one copy of each key.

The entries are in insertion order, as in a `SeqDict`: a new key goes at the end, a key that is
present keeps its place, and a key that was removed and is inserted again goes at the end.

`==` on two `HashedDict`s compares their entries in that order; `unorderedEquals` ignores the order.
`Debug.toString` of a `HashedDict` shows its internal structure, which may change; print `toList`
instead.


# Dictionary

@docs HashedDict


# Build

@docs empty, singleton, insert, update, updateIfExists, remove


# Query

@docs get, lookup, isEmpty, member, size, unorderedEquals


# Combine

@docs union, intersect, diff, merge


# Lists

@docs toList, fromList, keys, values


# Transform

@docs foldl, foldr, map, filter, filterMap, partition

-}

import Hash exposing (Hashed)
import SeqDict exposing (SeqDict)


{-| A dictionary from `Hashed k` keys to `v` values, in which no two keys are equal by `==`, and
which keeps its entries in insertion order.
-}
type HashedDict k v
    = HashedDict (SeqDict (Hashed k) v)


{-| A dictionary with no entries.
-}
empty : HashedDict k v
empty =
    HashedDict SeqDict.empty


{-| Creates a dictionary of one key-value pair.
-}
singleton : Hashed k -> v -> HashedDict k v
singleton key v =
    HashedDict (SeqDict.singleton key v)


{-| Returns the dictionary with a key-value pair added at the end of the order. If an equal key is
present, both that key and its value are replaced, and the pair keeps its place in the order.
-}
insert : Hashed k -> v -> HashedDict k v -> HashedDict k v
insert key v (HashedDict dict) =
    HashedDict (SeqDict.insert key v dict)


{-| Returns the dictionary with the entry of `key` set by a function, which is given the current
value or `Nothing`. A `Just` is inserted, as [`insert`](#insert) does, and `Nothing` removes the
key.
-}
update : Hashed k -> (Maybe v -> Maybe v) -> HashedDict k v -> HashedDict k v
update key f (HashedDict dict) =
    HashedDict (SeqDict.update key f dict)


{-| Returns the dictionary with the value of `key` changed by a function, or an equal dictionary
when the key is absent. The stored key is replaced by `key`, and the entry keeps its place in the
order.
-}
updateIfExists : Hashed k -> (v -> v) -> HashedDict k v -> HashedDict k v
updateIfExists key f (HashedDict dict) =
    HashedDict (SeqDict.updateIfExists key f dict)


{-| Returns the dictionary without the given key, which need not be present.
-}
remove : Hashed k -> HashedDict k v -> HashedDict k v
remove key (HashedDict dict) =
    HashedDict (SeqDict.remove key dict)


{-| Returns the value of `key`, or `Nothing` when the key is absent.
-}
get : Hashed k -> HashedDict k v -> Maybe v
get key (HashedDict dict) =
    SeqDict.get key dict


{-| Returns the stored key that equals `key`, with its value, or `Nothing` when the key is absent.
The stored key may be a different object from `key`. Looking up with the stored one saves walking
the two to compare them.
-}
lookup : Hashed k -> HashedDict k v -> Maybe ( Hashed k, v )
lookup key (HashedDict dict) =
    SeqDict.lookup key dict


{-| Returns whether the dictionary has no entries.
-}
isEmpty : HashedDict k v -> Bool
isEmpty (HashedDict dict) =
    SeqDict.isEmpty dict


{-| Returns whether `key` is present.
-}
member : Hashed k -> HashedDict k v -> Bool
member key (HashedDict dict) =
    SeqDict.member key dict


{-| Returns the number of entries, without walking the dictionary.
-}
size : HashedDict k v -> Int
size (HashedDict dict) =
    SeqDict.size dict


{-| Returns whether two dictionaries have the same keys with equal values, whatever the insertion
order. `==` also compares the order.
-}
unorderedEquals : HashedDict k v -> HashedDict k v -> Bool
unorderedEquals (HashedDict a) (HashedDict b) =
    SeqDict.unorderedEquals a b


{-| Combines two dictionaries. For a key in both, the key and the value of the first are kept.

The entries of the second dictionary come first in the result, in their order, and then those whose
keys only the first has.

-}
union : HashedDict k v -> HashedDict k v -> HashedDict k v
union (HashedDict a) (HashedDict b) =
    HashedDict (SeqDict.union a b)


{-| Returns the key-value pairs of the first dictionary whose keys are also in the second, in the
order of the first.
-}
intersect : HashedDict k v -> HashedDict k v1 -> HashedDict k v
intersect (HashedDict a) (HashedDict b) =
    HashedDict (SeqDict.intersect a b)


{-| Returns the key-value pairs of the first dictionary whose keys are not in the second, in the
order of the first.
-}
diff : HashedDict k v -> HashedDict k v1 -> HashedDict k v
diff (HashedDict a) (HashedDict b) =
    HashedDict (SeqDict.diff a b)


{-| Folds over the keys of two dictionaries, with one function for a key that is only in the left
dictionary, one for a key in both, and one for a key only in the right.

The keys of the left dictionary come first, in its insertion order, and then the keys that only the
right one has, in its order. For a key in both, the function is given the left dictionary's key.

-}
merge :
    (Hashed k -> a -> result -> result)
    -> (Hashed k -> a -> b -> result -> result)
    -> (Hashed k -> b -> result -> result)
    -> HashedDict k a
    -> HashedDict k b
    -> result
    -> result
merge leftStep bothStep rightStep (HashedDict a) (HashedDict b) initialResult =
    SeqDict.merge leftStep bothStep rightStep a b initialResult


{-| Returns the key-value pairs in insertion order.
-}
toList : HashedDict k v -> List ( Hashed k, v )
toList (HashedDict dict) =
    SeqDict.toList dict


{-| Creates a dictionary from a list of key-value pairs, inserted in the order of the list. When a
key occurs more than once, it has the place of the first occurrence, and the last one's key and
value are kept.
-}
fromList : List ( Hashed k, v ) -> HashedDict k v
fromList pairs =
    HashedDict (SeqDict.fromList pairs)


{-| Returns the stored keys in insertion order.
-}
keys : HashedDict k v -> List (Hashed k)
keys (HashedDict dict) =
    SeqDict.keys dict


{-| Returns the values in the insertion order of their keys.
-}
values : HashedDict k v -> List v
values (HashedDict dict) =
    SeqDict.values dict


{-| Folds over the key-value pairs in insertion order.
-}
foldl : (Hashed k -> v -> b -> b) -> b -> HashedDict k v -> b
foldl f acc (HashedDict dict) =
    SeqDict.foldl f acc dict


{-| Folds over the key-value pairs in reverse insertion order, from the last to the first.
-}
foldr : (Hashed k -> v -> b -> b) -> b -> HashedDict k v -> b
foldr f acc (HashedDict dict) =
    SeqDict.foldr f acc dict


{-| Returns the dictionary with each value replaced by the result of a function of the key and the
value. The function is called once for each entry, in insertion order.
-}
map : (Hashed k -> a -> b) -> HashedDict k a -> HashedDict k b
map f (HashedDict dict) =
    HashedDict (SeqDict.map f dict)


{-| Returns the dictionary of the key-value pairs that satisfy a predicate, in the same order.
-}
filter : (Hashed k -> v -> Bool) -> HashedDict k v -> HashedDict k v
filter f (HashedDict dict) =
    HashedDict (SeqDict.filter f dict)


{-| Returns the dictionary of the keys for which a function gives a `Just`, with the values it
gives, in the same order.
-}
filterMap : (Hashed k -> v -> Maybe v2) -> HashedDict k v -> HashedDict k v2
filterMap f (HashedDict dict) =
    HashedDict (SeqDict.filterMap f dict)


{-| Splits a dictionary by a predicate: the first result has the key-value pairs that satisfy it and
the second has the rest, both in the same order as before.
-}
partition : (Hashed k -> v -> Bool) -> HashedDict k v -> ( HashedDict k v, HashedDict k v )
partition f (HashedDict dict) =
    let
        ( yes, no ) =
            SeqDict.partition f dict
    in
    ( HashedDict yes, HashedDict no )
