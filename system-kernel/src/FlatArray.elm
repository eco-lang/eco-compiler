module FlatArray exposing
    ( FlatArray
    , empty, initialize, repeat, fromList, fromArray
    , isEmpty, length, get
    , append, slice
    , toList, toIndexedList, toArray, toIndexedArray
    , map, indexedMap, foldl, foldr
    )

{-| Data that is built once and then read many times is best kept in one block, where reading an
element is a single step. elm/core's `Array` is a tree of small blocks, which makes it cheap to
change one element but means that a read may have to walk the tree. This module offers the one-block
kind, an immutable `FlatArray`.

The price is that there is no cheap way to change one: a `FlatArray` that differs in a single
element is a new block with all the elements copied. The module therefore has no `set` or `push`.
Build a `FlatArray` at once, with `fromList`, `initialize` or `map`, and then read from it; for an
array that changes, use `Array`.


# FlatArrays

@docs FlatArray


# Creation

@docs empty, initialize, repeat, fromList, fromArray


# Query

@docs isEmpty, length, get


# Combining

@docs append, slice


# Lists and Arrays

@docs toList, toIndexedList, toArray, toIndexedArray


# Transform

@docs map, indexedMap, foldl, foldr

-}

import Array exposing (Array)
import JsArray exposing (JsArray)


{-| An immutable array of values of type `a`, in which reading any element is a single step.

Its length is fixed when it is made.

-}
type FlatArray a
    = FlatArray (JsArray a)


{-| An array with no elements.
-}
empty : FlatArray a
empty =
    FlatArray JsArray.empty


{-| Creates an array from a length and a function: `initialize n f` has `n` elements, and the one at
index `i` is `f i`. A negative `n` gives the empty array.

    initialize 4 identity == fromList [ 0, 1, 2, 3 ]

    initialize 4 (\n -> n * n) == fromList [ 0, 1, 4, 9 ]

-}
initialize : Int -> (Int -> a) -> FlatArray a
initialize n f =
    if n <= 0 then
        empty

    else
        FlatArray (JsArray.initialize n 0 f)


{-| Creates an array of `n` elements that are all `x`, for `repeat n x`. A negative `n` gives the
empty array.

    repeat 3 0 == fromList [ 0, 0, 0 ]

-}
repeat : Int -> a -> FlatArray a
repeat n x =
    initialize n (\_ -> x)


{-| Creates an array of the elements of a list, in order.
-}
fromList : List a -> FlatArray a
fromList list =
    case list of
        [] ->
            empty

        _ ->
            FlatArray (Tuple.first (JsArray.initializeFromList (List.length list) list))


{-| Creates a `FlatArray` of the elements of an elm/core `Array`, in order.
-}
fromArray : Array a -> FlatArray a
fromArray array =
    let
        n =
            Array.length array
    in
    if n == 0 then
        empty

    else
        FlatArray (Tuple.first (JsArray.initializeFromList n (Array.toList array)))


{-| Returns whether the array has no elements.
-}
isEmpty : FlatArray a -> Bool
isEmpty (FlatArray array) =
    JsArray.length array == 0


{-| Returns the number of elements.
-}
length : FlatArray a -> Int
length (FlatArray array) =
    JsArray.length array


{-| Returns the element at an index, or `Nothing` when the index is out of range.

    get 0 (fromList [ 'a', 'b' ]) == Just 'a'

    get 2 (fromList [ 'a', 'b' ]) == Nothing

    get -1 (fromList [ 'a', 'b' ]) == Nothing

-}
get : Int -> FlatArray a -> Maybe a
get index (FlatArray array) =
    if index >= 0 && index < JsArray.length array then
        Just (JsArray.unsafeGet index array)

    else
        Nothing


{-| Returns the elements of the first array followed by those of the second. If one of them is empty
the result is the other, and nothing is copied.
-}
append : FlatArray a -> FlatArray a -> FlatArray a
append (FlatArray first) (FlatArray second) =
    if JsArray.length second == 0 then
        FlatArray first

    else if JsArray.length first == 0 then
        FlatArray second

    else
        FlatArray (JsArray.appendN (JsArray.length first + JsArray.length second) first second)


{-| Returns the elements from index `start` up to, but not including, index `end`, for
`slice start end array`. A negative index counts from the end, as in `Array.slice`, and the range is
cut to the array.

    slice 1 3 (fromList [ 0, 1, 2, 3, 4 ]) == fromList [ 1, 2 ]

    slice 1 -1 (fromList [ 0, 1, 2, 3, 4 ]) == fromList [ 1, 2, 3 ]

-}
slice : Int -> Int -> FlatArray a -> FlatArray a
slice start end (FlatArray array) =
    let
        len =
            JsArray.length array

        from =
            clampIndex len start

        to =
            clampIndex len end
    in
    if from == 0 && to == len then
        FlatArray array

    else if from >= to then
        empty

    else
        FlatArray (JsArray.slice from to array)


{-| Returns the position from 0 to `len` that an index given to `slice` stands for in an array of
length `len`: a negative index counts from the end, and one out of range moves to the nearer end.
-}
clampIndex : Int -> Int -> Int
clampIndex len index =
    if index < 0 then
        max 0 (len + index)

    else
        min len index


{-| Returns the elements as a list, in order.
-}
toList : FlatArray a -> List a
toList (FlatArray array) =
    JsArray.foldr (::) [] array


{-| Returns a list of the elements paired with their indexes, in order.

    toIndexedList (fromList [ 'a', 'b' ]) == [ ( 0, 'a' ), ( 1, 'b' ) ]

-}
toIndexedList : FlatArray a -> List ( Int, a )
toIndexedList (FlatArray array) =
    JsArray.foldr
        (\x ( i, list ) -> ( i - 1, ( i, x ) :: list ))
        ( JsArray.length array - 1, [] )
        array
        |> Tuple.second


{-| Returns the elements as an elm/core `Array`, in order.
-}
toArray : FlatArray a -> Array a
toArray (FlatArray array) =
    Array.initialize (JsArray.length array) (\i -> JsArray.unsafeGet i array)


{-| Returns an elm/core `Array` of the elements paired with their indexes, in order.
-}
toIndexedArray : FlatArray a -> Array ( Int, a )
toIndexedArray (FlatArray array) =
    Array.initialize (JsArray.length array) (\i -> ( i, JsArray.unsafeGet i array ))


{-| Returns the array of the results of applying a function to each element.
-}
map : (a -> b) -> FlatArray a -> FlatArray b
map f (FlatArray array) =
    FlatArray (JsArray.map f array)


{-| Returns the array of the results of applying a function to each index and its element.

    indexedMap (\i x -> i * x) (fromList [ 5, 5, 5 ]) == fromList [ 0, 5, 10 ]

-}
indexedMap : (Int -> a -> b) -> FlatArray a -> FlatArray b
indexedMap f (FlatArray array) =
    FlatArray (JsArray.indexedMap f 0 array)


{-| Reduces the array to one value, taking the elements from first to last.
-}
foldl : (a -> b -> b) -> b -> FlatArray a -> b
foldl f acc (FlatArray array) =
    JsArray.foldl f acc array


{-| Reduces the array to one value, taking the elements from last to first.

    foldr (::) [] (fromList [ 1, 2, 3 ]) == [ 1, 2, 3 ]

-}
foldr : (a -> b -> b) -> b -> FlatArray a -> b
foldr f acc (FlatArray array) =
    JsArray.foldr f acc array
