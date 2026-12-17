module Tensor.Math exposing
    ( fromVec2, fromVec3, fromVec4, fromMat4
    , toVec2, toVec3, toVec4, toMat4
    )

{-| Zero-copy views between `elm-explorations/linear-algebra` and `Tensor`:
natively and on the JVM both are the same object, on JavaScript the same
`Float64Array`.

A `Vec2`, `Vec3` or `Vec4` becomes an `F64` tensor of shape `[2]`, `[3]` or
`[4]`. A `Mat4` becomes an `F64` tensor of shape `[4,4]` holding the matrix
column by column, so `Tensor.get [ i, j ] (fromMat4 m)` is the entry in row
`j + 1`, column `i + 1`: the tensor is the matrix's transpose.
`toMat4 (fromMat4 m) == Just m`.

@docs fromVec2, fromVec3, fromVec4, fromMat4
@docs toVec2, toVec3, toVec4, toMat4

-}

import Eco.Kernel.Tensor
import Math.Matrix4 exposing (Mat4)
import Math.Vector2 exposing (Vec2)
import Math.Vector3 exposing (Vec3)
import Math.Vector4 exposing (Vec4)
import Tensor exposing (DType(..), Tensor)



-- Each conversion is its own kernel, used once, through an annotated point-free alias: the compiler gives
-- a kernel one type (ruling M11 of plans/eco-0.3.0-elm-explorations.md).


{-| The `F64` tensor of shape `[2]` holding the vector's x and y.
-}
fromVec2 : Vec2 -> Tensor
fromVec2 =
    Eco.Kernel.Tensor.fromVec2


{-| The `F64` tensor of shape `[3]` holding the vector's x, y and z.
-}
fromVec3 : Vec3 -> Tensor
fromVec3 =
    Eco.Kernel.Tensor.fromVec3


{-| The `F64` tensor of shape `[4]` holding the vector's x, y, z and w.
-}
fromVec4 : Vec4 -> Tensor
fromVec4 =
    Eco.Kernel.Tensor.fromVec4


{-| The `F64` tensor of shape `[4,4]` holding the matrix column by column (the
matrix's transpose, read row-major).
-}
fromMat4 : Mat4 -> Tensor
fromMat4 =
    Eco.Kernel.Tensor.fromMat4


{-| The vector of an `F64` tensor of shape `[2]`; `Nothing` for any other.
-}
toVec2 : Tensor -> Maybe Vec2
toVec2 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 2 ] then
        Just (unsafeToVec2 t)

    else
        Nothing


{-| The vector of an `F64` tensor of shape `[3]`; `Nothing` for any other.
-}
toVec3 : Tensor -> Maybe Vec3
toVec3 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 3 ] then
        Just (unsafeToVec3 t)

    else
        Nothing


{-| The vector of an `F64` tensor of shape `[4]`; `Nothing` for any other.
-}
toVec4 : Tensor -> Maybe Vec4
toVec4 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 4 ] then
        Just (unsafeToVec4 t)

    else
        Nothing


{-| The matrix of an `F64` tensor of shape `[4,4]`, read column by column (as
`fromMat4` writes it); `Nothing` for any other.
-}
toMat4 : Tensor -> Maybe Mat4
toMat4 t =
    if Tensor.dtype t == F64 && Tensor.shape t == [ 4, 4 ] then
        Just (unsafeToMat4 t)

    else
        Nothing


unsafeToVec2 : Tensor -> Vec2
unsafeToVec2 =
    Eco.Kernel.Tensor.toVec2


unsafeToVec3 : Tensor -> Vec3
unsafeToVec3 =
    Eco.Kernel.Tensor.toVec3


unsafeToVec4 : Tensor -> Vec4
unsafeToVec4 =
    Eco.Kernel.Tensor.toVec4


unsafeToMat4 : Tensor -> Mat4
unsafeToMat4 =
    Eco.Kernel.Tensor.toMat4
