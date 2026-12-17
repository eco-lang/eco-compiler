module Tensor exposing
    ( Tensor, DType(..)
    , fromList, fromIntList, fromFloatList, zeros, fill, range
    , shape, dtype, size, get, toList, toIntList
    , add, sub, mul, div, map, cast
    , reshape, transpose, slice, concat
    , sum, mean, max, argmax
    , matmul, dot, outer, inverse
    , toBytes, fromBytes
    )

{-| An immutable n-dimensional array of numbers: a shape (a list of dimensions,
row-major), an element type, and the elements. At most 8 dimensions and
2,147,483,639 elements. Shapes and element types are run-time values.

Functions whose result depends on a shape you pass return a `Maybe`.
Element-wise arithmetic on shapes that do not broadcast, on different element
types or on Boolean tensors, and `matmul`, `dot` and `outer` on mismatched
shapes, end the program with a message naming both shapes (or types), as numpy
raises.

`==` compares element type, shape and elements: NaN is never equal to NaN, and
-0 equals 0. `Debug.toString` prints `<tensor F64 [2,2] [1,2,3,4]>`.

On the JavaScript target an I64 element is exact, but it reaches Elm as a JS
number, so an Int read from it (`toIntList`) is exact only up to 2^53, as every
Int is there.

@docs Tensor, DType


# Construction

@docs fromList, fromIntList, fromFloatList, zeros, fill, range


# Inspection

@docs shape, dtype, size, get, toList, toIntList


# Element-wise

@docs add, sub, mul, div, map, cast


# Shapes

@docs reshape, transpose, slice, concat


# Reductions

Reductions read every element as a `Float` and work in row-major order, left
to right, from the first element; that order is part of the contract, so every
backend gives the same bits.

@docs sum, mean, max, argmax


# Linear algebra

@docs matmul, dot, outer, inverse


# Bytes

@docs toBytes, fromBytes

-}

import Bytes exposing (Bytes)
import Eco.Kernel.Tensor


{-| A tensor. Only the kernel builds one (HEAP\_099); Elm code never matches on
it.
-}
type Tensor
    = Tensor


{-| Element types. Every element reads as a `Float` (or an `Int` through
`toIntList`). A `Float` written into an element converts as follows:

  - `F64`: unchanged;
  - `F32`: rounded to the nearest single-precision value;
  - `I64`: NaN gives 0; truncated toward zero; below -2^63, or at or above
    2^63, clamped to the bounds;
  - `I32`: as JavaScript's ToInt32: NaN and ±Infinity give 0, otherwise
    truncated and wrapped modulo 2^32;
  - `U8`: as JavaScript's ToUint8: NaN and ±Infinity give 0, otherwise
    truncated and wrapped modulo 256;
  - `Boolean`: 0 for 0, -0 and NaN; 1 otherwise.

An `Int` written (`fromIntList`, or `cast` from `I64`) is exact into `I64`,
wraps into `I32` and `U8`, rounds to the nearest into `F64` and `F32`, and is 1
unless 0 into `Boolean`. Reading: `F32` widens exactly, integers round to the
nearest `Float`, `Boolean` reads 0 or 1.

-}
type DType
    = F64
    | F32
    | I64
    | I32
    | U8
    | Boolean



-- LIMITS AND CODES


maxRank : Int
maxRank =
    8


maxElements : Int
maxElements =
    2147483639


{-| The kernel's code of a dtype (02's `TensorDType`).
-}
dtypeCode : DType -> Int
dtypeCode t =
    case t of
        F64 ->
            0

        F32 ->
            1

        I64 ->
            2

        I32 ->
            3

        U8 ->
            4

        Boolean ->
            5


dtypeOf : Int -> DType
dtypeOf code =
    case code of
        0 ->
            F64

        1 ->
            F32

        2 ->
            I64

        3 ->
            I32

        4 ->
            U8

        _ ->
            Boolean


elementWidth : DType -> Int
elementWidth t =
    case t of
        F64 ->
            8

        I64 ->
            8

        F32 ->
            4

        I32 ->
            4

        _ ->
            1


{-| The element count of a shape, or Nothing when it has more than 8
dimensions, a negative one, or more than `maxElements` elements. A zero
dimension gives 0 whatever the others are.
-}
shapeCount : List Int -> Maybe Int
shapeCount dims =
    if List.length dims > maxRank || List.any (\d -> d < 0) dims then
        Nothing

    else if List.member 0 dims then
        Just 0

    else
        List.foldl
            (\d acc ->
                case acc of
                    Just n ->
                        -- n <= maxElements and d <= maxElements, so n * d stays exact.
                        if d > maxElements || n * d > maxElements then
                            Nothing

                        else
                            Just (n * d)

                    Nothing ->
                        Nothing
            )
            (Just 1)
            dims



-- CONSTRUCTION


{-| A tensor of the given element type and shape, from its elements in
row-major order, each converted to the element type. `Nothing` when a dimension
is negative, there are more than 8, the element count exceeds the limit, or the
list length differs from the product of the shape.

    fromList F64 [ 2, 2 ] [ 1, 2, 3, 4 ]

-}
fromList : DType -> List Int -> List Float -> Maybe Tensor
fromList t dims xs =
    case shapeCount dims of
        Just n ->
            if List.length xs == n then
                Just (kernelFromList (dtypeCode t) dims xs)

            else
                Nothing

        Nothing ->
            Nothing


{-| As `fromList`, from Ints: exact for `I64`, where a `Float` could not carry
integers above 2^53.
-}
fromIntList : DType -> List Int -> List Int -> Maybe Tensor
fromIntList t dims xs =
    case shapeCount dims of
        Just n ->
            if List.length xs == n then
                Just (kernelFromIntList (dtypeCode t) dims xs)

            else
                Nothing

        Nothing ->
            Nothing


{-| A rank-1 `F64` tensor of the given elements.
-}
fromFloatList : List Float -> Tensor
fromFloatList xs =
    kernelFromList 0 [ List.length xs ] xs


{-| `fill t dims 0`.
-}
zeros : DType -> List Int -> Maybe Tensor
zeros t dims =
    fill t dims 0


{-| A tensor whose every element is the given value, converted to the element
type. `Nothing` for an invalid shape, as `fromList`.
-}
fill : DType -> List Int -> Float -> Maybe Tensor
fill t dims x =
    case shapeCount dims of
        Just _ ->
            Just (kernelFill (dtypeCode t) dims x)

        Nothing ->
            Nothing


{-| `range start stop step`: the rank-1 `F64` tensor of `start + toFloat i * step`
for `i` from 0 while `i` is below `ceiling ((stop - start) / step)` (no
elements when that is NaN or not positive). `Nothing` when `step` is 0 or NaN,
or the count exceeds the element limit.

    range 0 1 0.25 -- [ 0, 0.25, 0.5, 0.75 ]

-}
range : Float -> Float -> Float -> Maybe Tensor
range start stop step =
    let
        span =
            (stop - start) / step
    in
    if step == 0 || isNaN step then
        Nothing

    else if isNaN span then
        -- Tested first: elm/core's JavaScript compares a NaN as greater than any number.
        Just (kernelRange start step 0)

    else if span > toFloat maxElements then
        Nothing

    else if span > 0 then
        Just (kernelRange start step (ceiling span))

    else
        Just (kernelRange start step 0)



-- INSPECTION


{-| The dimensions, outermost first; `[]` for a rank-0 tensor (one element).
-}
shape : Tensor -> List Int
shape t =
    Eco.Kernel.Tensor.shape t


{-| The element type.
-}
dtype : Tensor -> DType
dtype t =
    dtypeOf (kernelDtype t)


{-| The number of elements: the product of the dimensions.
-}
size : Tensor -> Int
size t =
    Eco.Kernel.Tensor.size t


{-| The element at an index, read as a `Float`. `Nothing` unless the index has
one entry per dimension, each in range.
-}
get : List Int -> Tensor -> Maybe Float
get index t =
    let
        dims =
            shape t
    in
    if List.length index == List.length dims && List.all identity (List.map2 (\i d -> i >= 0 && i < d) index dims) then
        Just (getFlat (List.foldl (\( i, d ) acc -> acc * d + i) 0 (List.map2 Tuple.pair index dims)) t)

    else
        Nothing


{-| The elements in row-major order, each read as a `Float`.
-}
toList : Tensor -> List Float
toList t =
    Eco.Kernel.Tensor.toList t


{-| The elements in row-major order, each as by `cast I64`, then exactly.
-}
toIntList : Tensor -> List Int
toIntList t =
    Eco.Kernel.Tensor.toIntList t



-- ELEMENT-WISE


{-| Element-wise sum, with numpy broadcasting: the shapes are aligned at their
last dimension, each pair of dimensions must be equal or one of them 1, and
the result takes the other one. Ends the program when the shapes do not
broadcast, the element types differ, or the tensors are `Boolean`.

Arithmetic per element type: `F64` IEEE double; `F32` computed in double and
rounded to single; `I64`, `I32` and `U8` wrap around.

-}
add : Tensor -> Tensor -> Tensor
add a b =
    Eco.Kernel.Tensor.add a b


{-| Element-wise difference, as `add`.
-}
sub : Tensor -> Tensor -> Tensor
sub a b =
    Eco.Kernel.Tensor.sub a b


{-| Element-wise product, as `add`.
-}
mul : Tensor -> Tensor -> Tensor
mul a b =
    Eco.Kernel.Tensor.mul a b


{-| Element-wise quotient, as `add`. Integer division truncates toward zero,
`x` divided by 0 is 0, and the most negative value divided by -1 wraps to
itself.
-}
div : Tensor -> Tensor -> Tensor
div a b =
    Eco.Kernel.Tensor.div a b


{-| Applies a function to every element, read as a `Float`; each result is
written back converted to the element type. Same shape and element type. The
order of the calls is not specified.
-}
map : (Float -> Float) -> Tensor -> Tensor
map f t =
    Eco.Kernel.Tensor.map f t


{-| The same elements converted to another element type (see `DType`).
-}
cast : DType -> Tensor -> Tensor
cast to t =
    kernelCast (dtypeCode to) t



-- SHAPES


{-| The same elements under a new shape of the same element count; `Nothing`
otherwise.
-}
reshape : List Int -> Tensor -> Maybe Tensor
reshape dims t =
    if shapeCount dims == Just (size t) then
        Just (kernelReshape dims t)

    else
        Nothing


{-| Reverses the dimensions (the matrix transpose for rank 2; rank 0 and 1 are
unchanged).
-}
transpose : Tensor -> Tensor
transpose t =
    Eco.Kernel.Tensor.transpose t


{-| The part of a tensor given by a `( start, end )` pair per leading dimension,
with `0 <= start <= end <= dimension`; dimensions not listed are kept whole.
`Nothing` otherwise, or when more pairs than dimensions are given.

    slice [ ( 0, 1 ) ] t -- the first row of a matrix

-}
slice : List ( Int, Int ) -> Tensor -> Maybe Tensor
slice bounds t =
    let
        dims =
            shape t

        valid =
            List.length bounds
                <= List.length dims
                && List.all identity (List.map2 (\( s, e ) d -> 0 <= s && s <= e && e <= d) bounds dims)
    in
    if valid then
        Just (kernelSlice (List.map Tuple.first bounds) (List.map Tuple.second bounds) t)

    else
        Nothing


{-| Joins tensors along an axis (0 is the outermost). `Nothing` for an empty
list, an axis out of range, different element types or ranks, other
dimensions that differ, or a result past the element limit.
-}
concat : Int -> List Tensor -> Maybe Tensor
concat axis ts =
    case ts of
        [] ->
            Nothing

        first :: _ ->
            let
                t0 =
                    dtype first

                dims0 =
                    shape first

                rank =
                    List.length dims0

                others ds =
                    List.take axis ds ++ List.drop (axis + 1) ds

                agrees t =
                    dtype t == t0 && List.length (shape t) == rank && others (shape t) == others dims0

                total =
                    List.sum (List.map (\t -> List.sum (List.take 1 (List.drop axis (shape t)))) ts)

                newDims =
                    List.take axis dims0 ++ total :: List.drop (axis + 1) dims0
            in
            if axis < 0 || axis >= rank || not (List.all agrees ts) || shapeCount newDims == Nothing then
                Nothing

            else
                Just (kernelConcat axis ts)



-- REDUCTIONS


{-| The sum of the elements, from the first; 0 for an empty tensor. Integers
are summed as `Float`s. Ends the program on a `Boolean` tensor.
-}
sum : Tensor -> Float
sum t =
    Eco.Kernel.Tensor.sum t


{-| `sum t / toFloat (size t)`; NaN for an empty tensor. Ends the program on a
`Boolean` tensor.
-}
mean : Tensor -> Float
mean t =
    Eco.Kernel.Tensor.mean t


{-| The largest element; NaN if any element is NaN; `Nothing` when empty.
-}
max : Tensor -> Maybe Float
max t =
    if size t == 0 then
        Nothing

    else
        Just (kernelMax t)


{-| The row-major index of the first largest element (of the first NaN, if
any); `Nothing` when empty.
-}
argmax : Tensor -> Maybe Int
argmax t =
    if size t == 0 then
        Nothing

    else
        Just (kernelArgmax t)



-- LINEAR ALGEBRA


{-| Matrix product: `[m,k]` times `[k,n]` is `[m,n]`. Each entry is the `p = 0`
product `a[i][0] * b[0][j]`, then each further product added for `p`
ascending, in the element type's arithmetic (0 when `k` is 0). Ends the
program when either is not rank 2 or the inner dimensions differ, when the
element types differ, or on `Boolean`.
-}
matmul : Tensor -> Tensor -> Tensor
matmul a b =
    Eco.Kernel.Tensor.matmul a b


{-| The dot product of two rank-1 tensors of equal length, by `matmul`'s rule,
read as a `Float`. Ends the program on other shapes, different element types,
or `Boolean`.
-}
dot : Tensor -> Tensor -> Float
dot a b =
    Eco.Kernel.Tensor.dot a b


{-| The outer product: rank-1 `[m]` and `[n]` give `[m,n]`. Ends the program
on other ranks, different element types, or `Boolean`.
-}
outer : Tensor -> Tensor -> Tensor
outer a b =
    Eco.Kernel.Tensor.outer a b


{-| The inverse of a square rank-2 `F64` or `F32` tensor, by Gauss-Jordan
elimination with partial pivoting (the largest absolute value in the column,
the first on ties), computed in double and written in the tensor's element
type. `Nothing` when a pivot is exactly 0, the tensor is not square rank 2, or
its element type is not `F64` or `F32`. (Not bit-equal to
`Math.Matrix4.inverse`, which uses cofactors.)
-}
inverse : Tensor -> Maybe Tensor
inverse t =
    case shape t of
        [ m, n ] ->
            if m == n && (dtype t == F64 || dtype t == F32) then
                kernelInverse t

            else
                Nothing

        _ ->
            Nothing



-- BYTES


{-| The elements, row-major, little-endian, with no header; a `Boolean` element
is one byte, 0 or 1.
-}
toBytes : Tensor -> Bytes
toBytes t =
    Eco.Kernel.Tensor.toBytes t


{-| A tensor of the given element type and shape read from bytes laid out as
`toBytes` writes them. `Nothing` for an invalid shape or a width that is not
the element count times the element width. A `Boolean` byte other than 0
becomes 1.
-}
fromBytes : DType -> List Int -> Bytes -> Maybe Tensor
fromBytes t dims bytes =
    case shapeCount dims of
        Just n ->
            if Bytes.width bytes == n * elementWidth t then
                Just (kernelFromBytes (dtypeCode t) dims bytes)

            else
                Nothing

        Nothing ->
            Nothing



-- KERNEL WRAPPERS (one annotated function per kernel taking a code or validated input)


kernelFromList : Int -> List Int -> List Float -> Tensor
kernelFromList code dims xs =
    Eco.Kernel.Tensor.fromList code dims xs


kernelFromIntList : Int -> List Int -> List Int -> Tensor
kernelFromIntList code dims xs =
    Eco.Kernel.Tensor.fromIntList code dims xs


kernelFill : Int -> List Int -> Float -> Tensor
kernelFill code dims x =
    Eco.Kernel.Tensor.fill code dims x


kernelRange : Float -> Float -> Int -> Tensor
kernelRange start step count =
    Eco.Kernel.Tensor.range start step count


kernelDtype : Tensor -> Int
kernelDtype t =
    Eco.Kernel.Tensor.dtype t


getFlat : Int -> Tensor -> Float
getFlat i t =
    Eco.Kernel.Tensor.getFlat i t


kernelCast : Int -> Tensor -> Tensor
kernelCast code t =
    Eco.Kernel.Tensor.cast code t


kernelReshape : List Int -> Tensor -> Tensor
kernelReshape dims t =
    Eco.Kernel.Tensor.reshape dims t


kernelSlice : List Int -> List Int -> Tensor -> Tensor
kernelSlice starts ends t =
    Eco.Kernel.Tensor.slice starts ends t


kernelConcat : Int -> List Tensor -> Tensor
kernelConcat axis ts =
    Eco.Kernel.Tensor.concat axis ts


kernelMax : Tensor -> Float
kernelMax t =
    Eco.Kernel.Tensor.max t


kernelArgmax : Tensor -> Int
kernelArgmax t =
    Eco.Kernel.Tensor.argmax t


kernelInverse : Tensor -> Maybe Tensor
kernelInverse t =
    Eco.Kernel.Tensor.inverse t


kernelFromBytes : Int -> List Int -> Bytes -> Tensor
kernelFromBytes code dims bytes =
    Eco.Kernel.Tensor.fromBytes code dims bytes
