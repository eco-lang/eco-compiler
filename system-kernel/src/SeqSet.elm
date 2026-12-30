module SeqSet exposing
    ( SeqSet
    , empty, singleton, insert, remove
    , isEmpty, member, size, unorderedEquals
    , union, intersect, diff
    , toList, fromList
    , map, foldl, foldr, filter, partition
    )

{-| Some sets are read back in the order they were filled, or have elements that elm/core's `Set`
does not take because they are not `comparable`. This module is a set for both: an element can be
any value that `==` can compare, and `foldl` and `toList` give the elements in insertion order.

It is the set that goes with [`SeqDict`](SeqDict), and has the same order. A new element goes at the
end. Inserting an element that is present keeps its place, and an element that was removed and is
inserted again goes at the end.

An element is found by its hash, as a key of a `SeqDict` is, and hashing walks into the element.
[`HashedSet`](HashedSet) keeps each element together with its hash, so that a large element need not
be walked at each operation. It can also give back the stored element that equals a given one.

`==` on two `SeqSet`s compares their elements in insertion order; `unorderedEquals` ignores the
order.


# Sets

@docs SeqSet


# Build

@docs empty, singleton, insert, remove


# Query

@docs isEmpty, member, size, unorderedEquals


# Combine

@docs union, intersect, diff


# Lists

@docs toList, fromList


# Transform

@docs map, foldl, foldr, filter, partition


-}

import SeqDict as Dict exposing (SeqDict)


{-| A set of values, in which no two are equal by `==`, and which keeps them in insertion order.
`SeqSet String` is a set of strings.
-}
type SeqSet a
    = SeqSet_elm_builtin (SeqDict a Bool)


{-| A set with no elements.
-}
empty : SeqSet a
empty =
    SeqSet_elm_builtin Dict.empty


{-| Creates a set of one element.
-}
singleton : a -> SeqSet a
singleton k =
    SeqSet_elm_builtin (Dict.singleton k True)


{-| Returns the set with an element added at the end of the order. If an equal element is present,
it is replaced by the given one, which takes its place in the order.
-}
insert : a -> SeqSet a -> SeqSet a
insert k (SeqSet_elm_builtin dict) =
    SeqSet_elm_builtin (Dict.insert k True dict)


{-| Returns the set without the given element, which need not be present.
-}
remove : a -> SeqSet a -> SeqSet a
remove k (SeqSet_elm_builtin dict) =
    SeqSet_elm_builtin (Dict.remove k dict)


{-| Returns whether the set has no elements.
-}
isEmpty : SeqSet a -> Bool
isEmpty (SeqSet_elm_builtin dict) =
    Dict.isEmpty dict


{-| Returns whether an element equal to the given one is present.
-}
member : a -> SeqSet a -> Bool
member k (SeqSet_elm_builtin dict) =
    Dict.member k dict


{-| Returns the number of elements, without walking the set.
-}
size : SeqSet a -> Int
size (SeqSet_elm_builtin dict) =
    Dict.size dict


{-| Combines two sets. For an element in both, the first set's copy is kept.

The elements of the second set come first in the result, in their order, and then those that only
the first has.

-}
union : SeqSet a -> SeqSet a -> SeqSet a
union (SeqSet_elm_builtin d1) (SeqSet_elm_builtin d2) =
    SeqSet_elm_builtin (Dict.union d1 d2)


{-| Returns the elements of the first set that are also in the second, in the order of the first.
-}
intersect : SeqSet a -> SeqSet a -> SeqSet a
intersect (SeqSet_elm_builtin d1) (SeqSet_elm_builtin d2) =
    SeqSet_elm_builtin (Dict.intersect d1 d2)


{-| Returns the elements of the first set that are not in the second, in the order of the first.
-}
diff : SeqSet a -> SeqSet a -> SeqSet a
diff (SeqSet_elm_builtin d1) (SeqSet_elm_builtin d2) =
    SeqSet_elm_builtin (Dict.diff d1 d2)


{-| Returns the elements in insertion order.
-}
toList : SeqSet a -> List a
toList (SeqSet_elm_builtin dict) =
    Dict.keys dict


{-| Creates a set from a list of elements, inserted in the order of the list. Of equal elements, the
last is kept, in the place of the first.
-}
fromList : List a -> SeqSet a
fromList xs =
    List.foldl insert empty xs


{-| Folds over the elements in insertion order.
-}
foldl : (a -> b -> b) -> b -> SeqSet a -> b
foldl f b (SeqSet_elm_builtin dict) =
    Dict.foldl (\k _ b2 -> f k b2) b dict


{-| Folds over the elements in reverse insertion order, from the last to the first.
-}
foldr : (a -> b -> b) -> b -> SeqSet a -> b
foldr f b (SeqSet_elm_builtin dict) =
    Dict.foldr (\k _ b2 -> f k b2) b dict


{-| Returns the set of the results of a function, which is called once for each element, in
insertion order. The results are inserted in that order, so the set is smaller when some of them are
equal.
-}
map : (a -> b) -> SeqSet a -> SeqSet b
map fn (SeqSet_elm_builtin dict) =
    SeqSet_elm_builtin (Dict.foldl (\k _ b2 -> Dict.insert (fn k) True b2) Dict.empty dict)


{-| Returns the set of the elements that satisfy a predicate, in the same order.
-}
filter : (a -> Bool) -> SeqSet a -> SeqSet a
filter p (SeqSet_elm_builtin dict) =
    SeqSet_elm_builtin (Dict.filter (\k _ -> p k) dict)


{-| Splits a set by a predicate: the first result has the elements that satisfy it and the second
has the rest, both in the same order as before.
-}
partition : (a -> Bool) -> SeqSet a -> ( SeqSet a, SeqSet a )
partition p (SeqSet_elm_builtin dict) =
    let
        ( trues, falses ) =
            Dict.partition (\k _ -> p k) dict
    in
    ( SeqSet_elm_builtin trues, SeqSet_elm_builtin falses )


{-| Returns whether two sets have equal elements in the same order.
-}
orderedEquals : SeqSet k -> SeqSet k -> Bool
orderedEquals set1 set2 =
    if size set1 == size set2 then
        toList set1 == toList set2

    else
        False


{-| Returns whether two sets have the same elements, whatever the insertion order. `==` also
compares the order.

    set1 = SeqSet.fromList [ ( "A", 1 ), ( "B", 2 ) ]
    set2 = SeqSet.fromList [ ( "B", 2 ), ( "A", 1 ) ]

    SeqSet.unorderedEquals set1 set2 -- True
    set1 == set2 -- False

-}
unorderedEquals : SeqSet k -> SeqSet k -> Bool
unorderedEquals (SeqSet_elm_builtin dict1) (SeqSet_elm_builtin dict2) =
    Dict.unorderedEquals dict1 dict2
