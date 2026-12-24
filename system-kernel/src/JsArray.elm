module JsArray exposing
    ( JsArray
    , empty, singleton, initialize
    , length, unsafeGet, unsafeSet, unsafeInsert, removeIndex, push
    , foldl, foldr, map, slice
    , appendN, indexedMap, initializeFromList
    )

{-| elm/core's `Array` is a tree of small flat arrays, and elm/core does not expose the module for
those. This module offers them to eco/system: immutable arrays that hold their elements in one
block.

Reading an element is a single step. A function that returns a changed array copies the elements, so
adding to a large array one element at a time is slow. For general use, take `Array` instead.

Indexes start at 0. The functions that take the index of one element require it to be in range, and
what happens when it is not depends on the kernel: it can be a wrong result or the end of the
program.

The kernel is elm/core's, `Elm.Kernel.JsArray`. elm/core's own JavaScript has no `unsafeInsert` or
`removeIndex`; `compiler/kernel-overrides/JsArrayEdit.js` adds them.


# Arrays

@docs JsArray


# Creation

@docs empty, singleton, initialize


# Basics

@docs length, unsafeGet, unsafeSet, unsafeInsert, removeIndex, push


# Transformation

@docs foldl, foldr, map, slice


# Working on a part of a sequence

These take a count or an offset, for a caller that keeps a long sequence in several arrays.

@docs appendN, indexedMap, initializeFromList

-}

import Elm.Kernel.JsArray


{-| An immutable sequence of elements in one block, made with `empty`, `singleton`, `initialize` or
`initializeFromList`.
-}
type JsArray a
    = JsArray a


{-| An array with no elements.
-}
empty : JsArray a
empty =
    Elm.Kernel.JsArray.empty


{-| Returns an array with the given value as its only element.
-}
singleton : a -> JsArray a
singleton =
    Elm.Kernel.JsArray.singleton


{-| Returns the number of elements.
-}
length : JsArray a -> Int
length =
    Elm.Kernel.JsArray.length


{-| Creates an array from a length, an offset and a function: `initialize n offset f` has `n`
elements, and the one at index `i` is `f (offset + i)`. `n` must not be negative.

`initialize 3 5 identity` holds 5, 6 and 7. With the offset, a caller that fills one part of a
larger sequence can pass `f` as it is, without wrapping it in a function that shifts the index.

-}
initialize : Int -> Int -> (Int -> a) -> JsArray a
initialize =
    Elm.Kernel.JsArray.initialize


{-| Creates an array of the first `n` elements of a list, or of all of them if there are fewer, and
returns it with the rest of the list. `n` must not be negative.

Room for `n` elements can be set aside before the list is read, so `n` should not be much larger
than the list is long.

-}
initializeFromList : Int -> List a -> ( JsArray a, List a )
initializeFromList =
    Elm.Kernel.JsArray.initializeFromList


{-| Returns the element at an index, which must be in range.
-}
unsafeGet : Int -> JsArray a -> a
unsafeGet =
    Elm.Kernel.JsArray.unsafeGet


{-| Returns a copy of the array with the element at an index replaced. The index must be in range.
-}
unsafeSet : Int -> a -> JsArray a -> JsArray a
unsafeSet =
    Elm.Kernel.JsArray.unsafeSet


{-| Returns a copy of the array with an element inserted at an index, moving the elements from there
on up by one. The index must be from 0 to the length of the array, where the length adds at the end.
-}
unsafeInsert : Int -> a -> JsArray a -> JsArray a
unsafeInsert =
    Elm.Kernel.JsArray.unsafeInsert


{-| Returns a copy of the array without the element at an index, which must be in range.
-}
removeIndex : Int -> JsArray a -> JsArray a
removeIndex =
    Elm.Kernel.JsArray.removeIndex


{-| Returns a copy of the array with an element added at the end.
-}
push : a -> JsArray a -> JsArray a
push =
    Elm.Kernel.JsArray.push


{-| Reduces the array to one value, taking the elements from first to last.
-}
foldl : (a -> b -> b) -> b -> JsArray a -> b
foldl =
    Elm.Kernel.JsArray.foldl


{-| Reduces the array to one value, taking the elements from last to first.
-}
foldr : (a -> b -> b) -> b -> JsArray a -> b
foldr =
    Elm.Kernel.JsArray.foldr


{-| Returns the array of the results of applying a function to each element.
-}
map : (a -> b) -> JsArray a -> JsArray b
map =
    Elm.Kernel.JsArray.map


{-| Returns the array of the results of applying a function to each element and its index plus an
offset: `indexedMap f offset array` has `f (offset + i) x` where `array` has `x` at index `i`.
-}
indexedMap : (Int -> a -> b) -> Int -> JsArray a -> JsArray b
indexedMap =
    Elm.Kernel.JsArray.indexedMap


{-| Returns the elements from index `start` up to, but not including, index `end`.

A negative `start` or `end` counts from the end of the array, so `slice 0 -1 array` leaves out the
last element. Either may be out of range: the slice is cut to the array, and is empty if nothing is
left.

-}
slice : Int -> Int -> JsArray a -> JsArray a
slice =
    Elm.Kernel.JsArray.slice


{-| Appends elements from the start of `b` to `a` until there are `n` in all or `b` runs out, for
`appendN n a b`.

`n` is the length to fill up to, not the number of elements to add. If `a` already has `n` elements
or more, the result has just the elements of `a`. `n` must not be negative.

-}
appendN : Int -> JsArray a -> JsArray a -> JsArray a
appendN =
    Elm.Kernel.JsArray.appendN
