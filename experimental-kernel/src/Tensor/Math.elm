module Tensor.Math exposing
    ( fromVec2, fromVec3, fromVec4, fromMat4
    , toVec2, toVec3, toVec4, toMat4
    )

{-| The vectors and matrices of `elm-explorations/linear-algebra` hold their
numbers the way an `F64` tensor does. This module converts between the two
without copying the numbers, so a program can use the functions of both
libraries on the same data.

A `Vec2`, `Vec3` or `Vec4` becomes an `F64` tensor of shape `[2]`, `[3]` or
`[4]`. A `Mat4` becomes an `F64` tensor of shape `[4,4]` holding the matrix
column by column, so `Tensor.get [ i, j ] (fromMat4 m)` is the entry in row
`j + 1`, column `i + 1`: the tensor is the matrix's transpose.
`toMat4` reads a tensor the same way, so it undoes `fromMat4`.

@docs fromVec2, fromVec3, fromVec4, fromMat4
@docs toVec2, toVec3, toVec4, toMat4

-}

import Eco.Kernel.Tensor
import Math.Matrix4 exposing (Mat4)
import Math.Vector2 exposing (Vec2)
import Math.Vector3 exposing (Vec3)
import Math.Vector4 exposing (Vec4)
import Tensor exposing (DType(..), Tensor)



-- The definitions that name a kernel function are annotated and take no arguments: the compiler
-- takes the kernel function's type from the annotation.


{-| Returns the `F64` tensor of shape `[2]` holding the vector's x and y.
-}
fromVec2 : Vec2 -> Tensor
fromVec2 =
    Eco.Kernel.Tensor.fromVec2


{-| Returns the `F64` tensor of shape `[3]` holding the vector's x, y and z.
-}
fromVec3 : Vec3 -> Tensor
fromVec3 =
    Eco.Kernel.Tensor.fromVec3


{-| Returns the `F64` tensor of shape `[4]` holding the vector's x, y, z and
w.
-}
fromVec4 : Vec4 -> Tensor
fromVec4 =
    Eco.Kernel.Tensor.fromVec4


{-| Returns the `F64` tensor of shape `[4,4]` holding the matrix column by
column. As a tensor is read row by row, it is the transpose of the matrix.
-}
fromMat4 : Mat4 -> Tensor
fromMat4 =
    Eco.Kernel.Tensor.fromMat4


{-| Returns the vector held by an `F64` tensor of shape `[2]`, or `Nothing` for
any other tensor.
-}
toVec2 : Tensor -> Maybe Vec2
toVec2 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 2 ] then
        Just (unsafeToVec2 t)

    else
        Nothing


{-| Returns the vector held by an `F64` tensor of shape `[3]`, or `Nothing` for
any other tensor.
-}
toVec3 : Tensor -> Maybe Vec3
toVec3 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 3 ] then
        Just (unsafeToVec3 t)

    else
        Nothing


{-| Returns the vector held by an `F64` tensor of shape `[4]`, or `Nothing` for
any other tensor.
-}
toVec4 : Tensor -> Maybe Vec4
toVec4 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 4 ] then
        Just (unsafeToVec4 t)

    else
        Nothing


{-| Returns the matrix whose columns are the rows of an `F64` tensor of shape
`[4,4]`, as `fromMat4` lays them out, or `Nothing` for any other tensor.
-}
toMat4 : Tensor -> Maybe Mat4
toMat4 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 4, 4 ] then
        Just (unsafeToMat4 t)

    else
        Nothing


{-| Returns the vector held by a tensor, which must be `F64` and of shape
`[2]`: the kernel does not check.
-}
unsafeToVec2 : Tensor -> Vec2
unsafeToVec2 =
    Eco.Kernel.Tensor.toVec2


{-| Returns the vector held by a tensor, which must be `F64` and of shape
`[3]`: the kernel does not check.
-}
unsafeToVec3 : Tensor -> Vec3
unsafeToVec3 =
    Eco.Kernel.Tensor.toVec3


{-| Returns the vector held by a tensor, which must be `F64` and of shape
`[4]`: the kernel does not check.
-}
unsafeToVec4 : Tensor -> Vec4
unsafeToVec4 =
    Eco.Kernel.Tensor.toVec4


{-| Returns the matrix held by a tensor, which must be `F64` and of shape
`[4,4]`: the kernel does not check.
-}
unsafeToMat4 : Tensor -> Mat4
unsafeToMat4 =
    Eco.Kernel.Tensor.toMat4
