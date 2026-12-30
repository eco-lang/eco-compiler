module HashedSet exposing
    ( HashedSet
    , empty, singleton, insert, remove
    , isEmpty, member, size, unorderedEquals, find, intern
    , union, intersect, diff
    , toList, fromList
    , map, foldl, foldr, filter, partition
    )

{-| A program that builds many equal structures can save memory and time by keeping one copy of
each, which is called hash-consing. This module is a set that can serve as the table of the copies:
`find` and `intern` give back the element stored in the set.

To use it so, build each value from parts that came out of the set, `intern` it, and keep what comes
back. Equal structures then share one object, so `==` finds them equal without walking them. The
parts are [`Hashed`](Hash#Hashed) values, so hashing a structure seldom has to walk them again.

    type Ty
        = TInt
        | TList (Hashed Ty)

    tList : Hashed Ty -> HashedSet Ty -> ( Hashed Ty, HashedSet Ty )
    tList elem set =
        HashedSet.intern (Hash.hashed (TList elem)) set

Otherwise it is a [`SeqSet`](SeqSet) whose elements are `Hashed`, with the same insertion order: a
new element goes at the end, and an equal one takes the place of the one that is present.
[`Interned`](Interned) also keeps one copy of each value, and gives each a number.


# Sets

@docs HashedSet


# Build

@docs empty, singleton, insert, remove


# Query

@docs isEmpty, member, size, unorderedEquals, find, intern


# Combine

@docs union, intersect, diff


# Lists

@docs toList, fromList


# Transform

@docs map, foldl, foldr, filter, partition

-}

import Hash exposing (Hashed)
import SeqDict exposing (SeqDict)


{-| A set of `Hashed a` values, in which no two are equal by `==`, and which keeps them in insertion
order.
-}
type HashedSet a
    = HashedSet (SeqDict (Hashed a) ())


{-| A set with no elements.
-}
empty : HashedSet a
empty =
    HashedSet SeqDict.empty


{-| Creates a set of one element.
-}
singleton : Hashed a -> HashedSet a
singleton x =
    HashedSet (SeqDict.singleton x ())


{-| Returns the set with an element added at the end of the order. If an equal element is present,
it is replaced by the given one, which takes its place in the order; [`intern`](#intern) keeps the
stored one instead.
-}
insert : Hashed a -> HashedSet a -> HashedSet a
insert x (HashedSet dict) =
    HashedSet (SeqDict.insert x () dict)


{-| Returns the set without the given element, which need not be present.
-}
remove : Hashed a -> HashedSet a -> HashedSet a
remove x (HashedSet dict) =
    HashedSet (SeqDict.remove x dict)


{-| Returns whether the set has no elements.
-}
isEmpty : HashedSet a -> Bool
isEmpty (HashedSet dict) =
    SeqDict.isEmpty dict


{-| Returns whether an element equal to the given one is present.
-}
member : Hashed a -> HashedSet a -> Bool
member x (HashedSet dict) =
    SeqDict.member x dict


{-| Returns the number of elements, without walking the set.
-}
size : HashedSet a -> Int
size (HashedSet dict) =
    SeqDict.size dict


{-| Returns whether two sets have the same elements, whatever the insertion order. `==` also
compares the order.
-}
unorderedEquals : HashedSet a -> HashedSet a -> Bool
unorderedEquals (HashedSet a) (HashedSet b) =
    SeqDict.unorderedEquals a b


{-| Returns the element stored in the set that equals `x`, or `Nothing` when there is none. The
stored element may be a different object from `x`.
-}
find : Hashed a -> HashedSet a -> Maybe (Hashed a)
find x (HashedSet dict) =
    Maybe.map Tuple.first (SeqDict.lookup x dict)


{-| Returns the element stored in the set that equals `x`, with the set unchanged. When there is
none, it returns `x` itself, with the set that has `x` added at the end.

Interning an equal value in the set returned gives the same copy again. [`insert`](#insert), unlike
`intern`, replaces the stored copy.

-}
intern : Hashed a -> HashedSet a -> ( Hashed a, HashedSet a )
intern x ((HashedSet dict) as set) =
    case SeqDict.lookup x dict of
        Just ( stored, _ ) ->
            ( stored, set )

        Nothing ->
            ( x, HashedSet (SeqDict.insert x () dict) )


{-| Combines two sets. For an element in both, the first set's copy is kept.

The elements of the second set come first in the result, in their order, and then those that only
the first has.

-}
union : HashedSet a -> HashedSet a -> HashedSet a
union (HashedSet a) (HashedSet b) =
    HashedSet (SeqDict.union a b)


{-| Returns the elements of the first set that are also in the second, in the order of the first.
-}
intersect : HashedSet a -> HashedSet a -> HashedSet a
intersect (HashedSet a) (HashedSet b) =
    HashedSet (SeqDict.intersect a b)


{-| Returns the elements of the first set that are not in the second, in the order of the first.
-}
diff : HashedSet a -> HashedSet a -> HashedSet a
diff (HashedSet a) (HashedSet b) =
    HashedSet (SeqDict.diff a b)


{-| Returns the stored elements in insertion order.
-}
toList : HashedSet a -> List (Hashed a)
toList (HashedSet dict) =
    SeqDict.keys dict


{-| Creates a set from a list of elements, inserted in the order of the list. Of equal elements, the
last is kept, in the place of the first.
-}
fromList : List (Hashed a) -> HashedSet a
fromList xs =
    HashedSet (SeqDict.fromList (List.map (\x -> ( x, () )) xs))


{-| Returns the set of the results of a function, which is called once for each element, in
insertion order. The results are inserted in that order, so the set is smaller when some of them are
equal.
-}
map : (Hashed a -> Hashed b) -> HashedSet a -> HashedSet b
map f (HashedSet dict) =
    HashedSet (SeqDict.foldl (\x _ acc -> SeqDict.insert (f x) () acc) SeqDict.empty dict)


{-| Folds over the elements in insertion order.
-}
foldl : (Hashed a -> b -> b) -> b -> HashedSet a -> b
foldl f acc (HashedSet dict) =
    SeqDict.foldl (\x _ b -> f x b) acc dict


{-| Folds over the elements in reverse insertion order, from the last to the first.
-}
foldr : (Hashed a -> b -> b) -> b -> HashedSet a -> b
foldr f acc (HashedSet dict) =
    SeqDict.foldr (\x _ b -> f x b) acc dict


{-| Returns the set of the elements that satisfy a predicate, in the same order.
-}
filter : (Hashed a -> Bool) -> HashedSet a -> HashedSet a
filter p (HashedSet dict) =
    HashedSet (SeqDict.filter (\x _ -> p x) dict)


{-| Splits a set by a predicate: the first result has the elements that satisfy it and the second
has the rest, both in the same order as before.
-}
partition : (Hashed a -> Bool) -> HashedSet a -> ( HashedSet a, HashedSet a )
partition p (HashedSet dict) =
    let
        ( yes, no ) =
            SeqDict.partition (\x _ -> p x) dict
    in
    ( HashedSet yes, HashedSet no )
