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

{-| Numerical work needs large arrays of numbers that are computed with as a whole, and this
module provides them. A [`Tensor`](#Tensor) is an immutable n-dimensional array whose elements
all have one numeric type.

A tensor has a _shape_, which is the list of its dimensions, outermost first, and an element
type, its [`DType`](#DType). `[ 2, 3 ]` is the shape of a matrix of 2 rows and 3 columns. The
number of dimensions is the tensor's _rank_, and a tensor of rank 0 has one element. Elements
are listed in _row-major_ order: the last index changes fastest. A tensor has at most 8
dimensions and 2,147,483,639 elements. The shape and the element type are run-time values, so
the compiler does not check that they fit together.

Many functions therefore return a `Maybe`, for example for an invalid shape or an index out of
range. Arithmetic does not: a misuse ends the program with an error message. That is the case for

  - `add`, `sub`, `mul`, `div`, `matmul`, `dot` and `outer` on shapes that do not fit, on
    different element types, or on `Boolean` tensors;
  - `sum` and `mean` on a `Boolean` tensor;
  - an operation of the first group whose result would have more elements than the limit.

`==` compares element type, shape and elements, with -0 equal to 0. Two tensors built separately
are unequal if either holds a NaN.

An `I64` element is a whole 64-bit integer. On JavaScript an Elm `Int` is exact only up to 2^53
in magnitude, so there the values that pass through `fromIntList` and `toIntList` are too.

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

These read the elements as `Float`s. A floating-point sum depends on the order of its additions
because each one can round, so the order is part of the contract: `sum` and `mean` add in row-major
order, starting from the first element.

@docs sum, mean, max, argmax


# Linear algebra

@docs matmul, dot, outer, inverse


# Bytes

@docs toBytes, fromBytes

-}

import Bytes exposing (Bytes)
import Eco.Kernel.Tensor


{-| An immutable n-dimensional array of numbers of one element type.

Its shape has at most 8 dimensions, none of them negative, and it has as many elements as the
product of its dimensions, at most 2,147,483,639. The functions under "Construction" and
`fromBytes` make a tensor, and those that are given a shape refuse one that breaks these rules.

-}
type Tensor
    = Tensor


{-| The type of a tensor's elements, which decides the values an element can hold and how a number
is converted when it is written into one.

`F64` is a double-precision number, the same as an Elm `Float`. A `Float` is stored unchanged,
and an `Int` too large to be exact is rounded.

`F32` is a single-precision number. A number written is rounded to single precision, and reading
it back as a `Float` is exact.

`I64` is a signed 64-bit integer. A `Float` written is truncated toward zero and clamped to the
range of the type, and NaN gives 0. Reading an element as a `Float` rounds it when it has more
digits than a `Float` holds.

`I32` is a signed 32-bit integer. A `Float` written is truncated toward zero and wrapped modulo
2^32, and NaN and the infinities give 0. An `Int` is wrapped in the same way.

`U8` is an integer from 0 to 255. Numbers are converted as for `I32`, but modulo 256.

`Boolean` is 0 or 1. A `Float` written gives 0 for 0, -0 and NaN, and 1 otherwise, and an `Int`
gives 0 for 0 and 1 otherwise. There is no arithmetic on `Boolean` tensors.

-}
type DType
    = F64
    | F32
    | I64
    | I32
    | U8
    | Boolean



-- LIMITS AND CODES


{-| The largest number of dimensions a tensor may have.
-}
maxRank : Int
maxRank =
    8


{-| The largest number of elements a tensor may have. It is the longest array the JVM kernel makes,
and the other kernels use the same limit.
-}
maxElements : Int
maxElements =
    2147483639


{-| Returns the number the kernels use for an element type. The C++, Java and JavaScript kernels have
the same numbers written into them.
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


{-| Returns the element type for a kernel's number, the inverse of `dtypeCode`.
-}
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


{-| Returns the number of bytes one element takes in the output of `toBytes`.
-}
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


{-| Returns the number of elements of a shape, or `Nothing` when the shape has more than `maxRank`
dimensions, a negative dimension, or more than `maxElements` elements. A shape with a dimension
of 0 has no elements, however large the others are.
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
                        -- Both factors are at most maxElements, so n * d cannot wrap around.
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


{-| Creates a tensor of the given element type and shape from its elements in row-major order, each
converted to the element type (see [`DType`](#DType)).

    fromList F64 [ 2, 2 ] [ 1, 2, 3, 4 ]

Returns `Nothing` when the shape has a negative dimension, more than 8 dimensions or too many
elements, or when the length of the list is not the product of the dimensions.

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


{-| Creates a tensor as `fromList` does, but from `Int`s. An `I64` tensor can so be given integers
above 2^53, which a `Float` cannot all represent.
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


{-| Creates a rank-1 `F64` tensor of the given elements.
-}
fromFloatList : List Float -> Tensor
fromFloatList xs =
    kernelFromList 0 [ List.length xs ] xs


{-| Creates a tensor whose elements are all 0, or returns `Nothing` for an invalid shape, as
`fromList` does.
-}
zeros : DType -> List Int -> Maybe Tensor
zeros t dims =
    fill t dims 0


{-| Creates a tensor whose elements are all the given number, converted to the element type. Returns
`Nothing` for an invalid shape, as `fromList` does.
-}
fill : DType -> List Int -> Float -> Maybe Tensor
fill t dims x =
    case shapeCount dims of
        Just _ ->
            Just (kernelFill (dtypeCode t) dims x)

        Nothing ->
            Nothing


{-| Creates a rank-1 `F64` tensor of evenly spaced numbers. In `range start stop step`, element `i`
is `start + toFloat i * step`, and the number of elements is `ceiling ((stop - start) / step)`,
or 0 when that quotient is NaN or not positive.

    range 0 1 0.25 -- [ 0, 0.25, 0.5, 0.75 ]

Returns `Nothing` when `step` is 0 or NaN, or when there would be too many elements.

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


{-| Returns the dimensions, outermost first. A rank-0 tensor gives `[]`.
-}
shape : Tensor -> List Int
shape t =
    Eco.Kernel.Tensor.shape t


{-| Returns the element type.
-}
dtype : Tensor -> DType
dtype t =
    dtypeOf (kernelDtype t)


{-| Returns the number of elements, which is the product of the dimensions.
-}
size : Tensor -> Int
size t =
    Eco.Kernel.Tensor.size t


{-| Returns the element at an index, read as a `Float`. The index has one entry per dimension,
counting from 0; the result is `Nothing` when it has more or fewer, or one out of range.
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


{-| Returns the elements in row-major order, each read as a `Float`.
-}
toList : Tensor -> List Float
toList t =
    Eco.Kernel.Tensor.toList t


{-| Returns the elements in row-major order as `Int`s. Elements of a type other than `I64` are
converted as `cast I64` converts them.
-}
toIntList : Tensor -> List Int
toIntList t =
    Eco.Kernel.Tensor.toIntList t



-- ELEMENT-WISE


{-| Adds two tensors element by element.

The shapes need not be equal, because they are _broadcast_ as in numpy. They are aligned at their
last dimension, and a missing dimension counts as 1. Two aligned dimensions must be equal, or one
of them must be 1; the result then has the other one, and the elements are repeated to fit it.
So `[ 2, 3 ]` and `[ 3 ]` give `[ 2, 3 ]`.

`F64` elements are added in double precision, and `F32` elements in double precision with the
result rounded to single. The integer types wrap around.

Ends the program when the shapes do not broadcast, the element types differ, the tensors are
`Boolean`, or the result would have too many elements.

-}
add : Tensor -> Tensor -> Tensor
add a b =
    Eco.Kernel.Tensor.add a b


{-| Subtracts the second tensor from the first element by element, with the broadcasting, arithmetic
and failures of `add`.
-}
sub : Tensor -> Tensor -> Tensor
sub a b =
    Eco.Kernel.Tensor.sub a b


{-| Multiplies two tensors element by element, with the broadcasting, arithmetic and failures of
`add`. For the matrix product, see `matmul`.
-}
mul : Tensor -> Tensor -> Tensor
mul a b =
    Eco.Kernel.Tensor.mul a b


{-| Divides the first tensor by the second element by element, with the broadcasting,
arithmetic and failures of `add`.

In the integer types the quotient is truncated toward zero and a division by 0 gives 0. In `I64`
and `I32` the most negative value divided by -1 gives itself.

-}
div : Tensor -> Tensor -> Tensor
div a b =
    Eco.Kernel.Tensor.div a b


{-| Applies a function to every element, read as a `Float`, and converts each result to the tensor's
element type. The shape and the element type stay the same. The order of the calls is not
specified.
-}
map : (Float -> Float) -> Tensor -> Tensor
map f t =
    Eco.Kernel.Tensor.map f t


{-| Converts the elements to another element type (see [`DType`](#DType)), keeping the shape. The
elements of an `I64` tensor are converted as `Int`s, and those of the other types as `Float`s.
-}
cast : DType -> Tensor -> Tensor
cast to t =
    kernelCast (dtypeCode to) t



-- SHAPES


{-| Returns the same elements, in the same row-major order, under a new shape. Returns `Nothing` when
the new shape is invalid or has a different number of elements.
-}
reshape : List Int -> Tensor -> Maybe Tensor
reshape dims t =
    if shapeCount dims == Just (size t) then
        Just (kernelReshape dims t)

    else
        Nothing


{-| Reverses the order of the dimensions. For a tensor of rank 2 this is the matrix transpose, and a
tensor of rank 0 or 1 is unchanged.
-}
transpose : Tensor -> Tensor
transpose t =
    Eco.Kernel.Tensor.transpose t


{-| Returns the part of a tensor between a `( start, end )` pair for each of its leading dimensions.
The start is included and the end is not. Dimensions without a pair are kept whole.

    slice [ ( 0, 1 ) ] t -- the first row of a matrix, still of rank 2

Returns `Nothing` when there are more pairs than dimensions, or when a pair breaks
`0 <= start <= end <= dimension`.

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


{-| Joins tensors along an axis, where axis 0 is the outermost dimension. Returns `Nothing` for an
empty list or an axis out of range, when the tensors differ in element type, in rank or in a
dimension other than the axis, or when the result would have too many elements.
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


{-| Adds up the elements. An empty tensor gives 0. Integers are added as `Float`s, so a large sum is
rounded. Ends the program on a `Boolean` tensor.
-}
sum : Tensor -> Float
sum t =
    Eco.Kernel.Tensor.sum t


{-| Returns the average, `sum t / toFloat (size t)`, which is NaN for an empty tensor. Ends the
program on a `Boolean` tensor.
-}
mean : Tensor -> Float
mean t =
    Eco.Kernel.Tensor.mean t


{-| Returns the largest element, or NaN if any element is NaN. Returns `Nothing` for an empty tensor.
-}
max : Tensor -> Maybe Float
max t =
    if size t == 0 then
        Nothing

    else
        Just (kernelMax t)


{-| Returns the position in row-major order, counting from 0, of the first largest element, or of the
first NaN if there is one. Returns `Nothing` for an empty tensor.
-}
argmax : Tensor -> Maybe Int
argmax t =
    if size t == 0 then
        Nothing

    else
        Just (kernelArgmax t)



-- LINEAR ALGEBRA


{-| Multiplies two matrices: shapes `[ m, k ]` and `[ k, n ]` give `[ m, n ]`.

Entry `( i, j )` starts as `a[i][0] * b[0][j]`, and the products for the second, third and later
columns of `a` are then added one at a time, in that order. Each step is done in the arithmetic
of the element type, as `add` and `mul` do it. When `k` is 0 the entries are 0.

Ends the program when either tensor is not of rank 2, the inner dimensions differ, the element
types differ, the tensors are `Boolean`, or the result would have too many elements.

-}
matmul : Tensor -> Tensor -> Tensor
matmul a b =
    Eco.Kernel.Tensor.matmul a b


{-| Returns the dot product of two rank-1 tensors of equal length, computed as an entry of `matmul`
is and read as a `Float`. Ends the program on other shapes, on different element types, or on
`Boolean` tensors.
-}
dot : Tensor -> Tensor -> Float
dot a b =
    Eco.Kernel.Tensor.dot a b


{-| Returns the outer product of two rank-1 tensors: lengths `m` and `n` give the shape `[ m, n ]`,
and entry `( i, j )` is `a[i] * b[j]`. Ends the program on other ranks, on different element
types, on `Boolean` tensors, or when the result would have too many elements.
-}
outer : Tensor -> Tensor -> Tensor
outer a b =
    Eco.Kernel.Tensor.outer a b


{-| Returns the inverse of a square `F64` or `F32` matrix, in the same element type.

It is computed in double precision by Gauss-Jordan elimination with partial pivoting: the
elimination of each column divides by a _pivot_, the entry of largest absolute value on or below
the diagonal. The result is `Nothing` when a pivot is exactly 0. A matrix that is singular only up
to rounding, or that holds a NaN, can therefore give a `Just` of meaningless numbers.

Returns `Nothing` too for a tensor of another shape or element type.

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


{-| Returns the elements in row-major order as little-endian bytes, with no header. `F64` and `I64`
elements take 8 bytes each, `F32` and `I32` 4, and `U8` and `Boolean` 1. A `Boolean` element is
0 or 1. Ends the program when the result would be larger than the host's largest `Bytes`.
-}
toBytes : Tensor -> Bytes
toBytes t =
    Eco.Kernel.Tensor.toBytes t


{-| Reads a tensor of the given element type and shape from bytes laid out as `toBytes` writes them.
A `Boolean` byte other than 0 is read as 1. Returns `Nothing` for an invalid shape, or when the
number of bytes is not exactly what the shape and the element type need.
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


{-| Creates a tensor from an element type's code, a shape and the elements. The shape must be valid
and have as many elements as the list.

The kernels make every tensor. The constructor in the declaration of `Tensor` is a placeholder
that no Elm code builds or matches.

-}
kernelFromList : Int -> List Int -> List Float -> Tensor
kernelFromList code dims xs =
    Eco.Kernel.Tensor.fromList code dims xs


{-| Creates a tensor from `Int`s, with the requirements of `kernelFromList`.
-}
kernelFromIntList : Int -> List Int -> List Int -> Tensor
kernelFromIntList code dims xs =
    Eco.Kernel.Tensor.fromIntList code dims xs


{-| Creates a tensor of one repeated number from an element type's code and a shape, which must be
valid.
-}
kernelFill : Int -> List Int -> Float -> Tensor
kernelFill code dims x =
    Eco.Kernel.Tensor.fill code dims x


{-| Creates the rank-1 `F64` tensor of `count` numbers from `start` in steps of `step`. `count` must
be from 0 to `maxElements`.
-}
kernelRange : Float -> Float -> Int -> Tensor
kernelRange start step count =
    Eco.Kernel.Tensor.range start step count


{-| Returns the code of a tensor's element type, which `dtypeOf` decodes.
-}
kernelDtype : Tensor -> Int
kernelDtype t =
    Eco.Kernel.Tensor.dtype t


{-| Returns element `i` in row-major order, read as a `Float`. `i` must be in range.
-}
getFlat : Int -> Tensor -> Float
getFlat i t =
    Eco.Kernel.Tensor.getFlat i t


{-| Converts a tensor to the element type with the given code.
-}
kernelCast : Int -> Tensor -> Tensor
kernelCast code t =
    Eco.Kernel.Tensor.cast code t


{-| Returns the elements under a new shape, which must be valid and have the same number of elements.
-}
kernelReshape : List Int -> Tensor -> Tensor
kernelReshape dims t =
    Eco.Kernel.Tensor.reshape dims t


{-| Returns the part of a tensor from `starts` to `ends`, one entry of each per leading dimension. The
two lists must have the same length, and their bounds must be valid as for `slice`.
-}
kernelSlice : List Int -> List Int -> Tensor -> Tensor
kernelSlice starts ends t =
    Eco.Kernel.Tensor.slice starts ends t


{-| Joins tensors along an axis. The list must not be empty, and the tensors must fit together as
`concat` checks.
-}
kernelConcat : Int -> List Tensor -> Tensor
kernelConcat axis ts =
    Eco.Kernel.Tensor.concat axis ts


{-| Returns the largest element, or NaN if there is one. The tensor must not be empty.
-}
kernelMax : Tensor -> Float
kernelMax t =
    Eco.Kernel.Tensor.max t


{-| Returns the row-major position of the first NaN, or else of the first largest element. The tensor
must not be empty.
-}
kernelArgmax : Tensor -> Int
kernelArgmax t =
    Eco.Kernel.Tensor.argmax t


{-| Returns the inverse of a square `F64` or `F32` matrix, or `Nothing` when a pivot is exactly 0. The
caller must have checked the shape and the element type.
-}
kernelInverse : Tensor -> Maybe Tensor
kernelInverse t =
    Eco.Kernel.Tensor.inverse t


{-| Creates a tensor from an element type's code, a valid shape and exactly as many bytes as they
need.
-}
kernelFromBytes : Int -> List Int -> Bytes -> Tensor
kernelFromBytes code dims bytes =
    Eco.Kernel.Tensor.fromBytes code dims bytes
