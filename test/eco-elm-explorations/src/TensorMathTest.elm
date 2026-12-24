module TensorMathTest exposing (main)

{-| `Tensor.Math` converts between the vectors and matrices of linear-algebra and `F64` tensors,
and a mistake in the order of a matrix's entries would give a valid but wrong matrix. These tests
check:

  - `fromVec2`, `fromVec3`, `fromVec4` and their inverses, and that a `Mat4` is laid out column by
    column;
  - that `toMat4` undoes `fromMat4` on a translation matrix;
  - `Nothing` for a wrong shape given to `toVec3` and `toMat4`, and for an `F32` tensor given to
    `toVec2`;
  - a vector used in tensor arithmetic and converted back, and a converted vector used in
    `Vector3.add`;
  - `Tensor.matmul` of two converted matrices, which equals `Matrix4.mul` with the arguments
    exchanged because each tensor is the transpose of its matrix.

-}

-- CHECK: fromVec2: F64 [2] [1,2]
-- CHECK: fromVec3: F64 [3] [1,2,3]
-- CHECK: fromVec4: F64 [4] [1,2,3,4]
-- CHECK: fromMat4 translate: F64 [4,4] [1,0,0,0,0,1,0,0,0,0,1,0,1,2,3,1]
-- CHECK: get [3,0] (row 1, col 4): Just 1
-- CHECK: toVec2: Just { x = 5, y = 6 }
-- CHECK: toVec3: Just { x = 5, y = 6, z = 7 }
-- CHECK: toVec4: Just [5,6,7,8]
-- CHECK: toVec3 wrong shape: Nothing
-- CHECK: toVec2 F32: Nothing
-- CHECK: toMat4 (fromMat4 m) == Just m: True
-- CHECK: toMat4 round trip record: Just 1
-- CHECK: toMat4 wrong shape: Nothing
-- CHECK: tensor ops then back: Just { x = 2, y = 4, z = 6 }
-- CHECK: converted Vec3 with V3.add: Just { x = 2, y = 3, z = 4 }
-- CHECK: matmul of fromMat4s == M4.mul transposed: True
-- EXIT: 0

import Math.Matrix4 as M4
import Math.Vector2 as V2
import Math.Vector3 as V3
import Math.Vector4 as V4
import Tensor exposing (DType(..), Tensor)
import Tensor.Math as TM
import TensorTestHelp exposing (run, show)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


{-| A translation. It is not symmetric, so a transposed layout shows.
-}
m : M4.Mat4
m =
    M4.makeTranslate3 1 2 3


main =
    run
        [ "fromVec2: " ++ show (TM.fromVec2 (V2.vec2 1 2))
        , "fromVec3: " ++ show (TM.fromVec3 (V3.vec3 1 2 3))
        , "fromVec4: " ++ show (TM.fromVec4 (V4.vec4 1 2 3 4))
        , "fromMat4 translate: " ++ show (TM.fromMat4 m)
        , "get [3,0] (row 1, col 4): " ++ Debug.toString (Tensor.get [ 3, 0 ] (TM.fromMat4 m))
        , "toVec2: " ++ Debug.toString (Maybe.map V2.toRecord (TM.toVec2 (t F64 [ 2 ] [ 5, 6 ])))
        , "toVec3: " ++ Debug.toString (Maybe.map V3.toRecord (TM.toVec3 (t F64 [ 3 ] [ 5, 6, 7 ])))
        , "toVec4: " ++ Debug.toString (Maybe.map (V4.toRecord >> (\r -> [ r.x, r.y, r.z, r.w ])) (TM.toVec4 (t F64 [ 4 ] [ 5, 6, 7, 8 ])))
        , "toVec3 wrong shape: " ++ Debug.toString (Maybe.map V3.toRecord (TM.toVec3 (t F64 [ 4 ] [ 5, 6, 7, 8 ])))
        , "toVec2 F32: " ++ Debug.toString (Maybe.map V2.toRecord (TM.toVec2 (t F32 [ 2 ] [ 5, 6 ])))
        , "toMat4 (fromMat4 m) == Just m: " ++ Debug.toString (TM.toMat4 (TM.fromMat4 m) == Just m)
        , "toMat4 round trip record: " ++ Debug.toString (Maybe.map (M4.toRecord >> .m14) (TM.toMat4 (TM.fromMat4 m)))
        , "toMat4 wrong shape: " ++ Debug.toString (Maybe.map M4.toRecord (TM.toMat4 (t F64 [ 16 ] (List.repeat 16 0))))
        , "tensor ops then back: " ++ Debug.toString (Maybe.map V3.toRecord (TM.toVec3 (Tensor.mul (TM.fromVec3 (V3.vec3 1 2 3)) (t F64 [] [ 2 ]))))
        , "converted Vec3 with V3.add: " ++ Debug.toString (Maybe.map (V3.add (V3.vec3 1 1 1) >> V3.toRecord) (TM.toVec3 (t F64 [ 3 ] [ 1, 2, 3 ])))
        , "matmul of fromMat4s == M4.mul transposed: "
            ++ Debug.toString
                (TM.toMat4 (Tensor.matmul (TM.fromMat4 (M4.makeScale3 2 3 4)) (TM.fromMat4 m))
                    == Just (M4.mul m (M4.makeScale3 2 3 4))
                )
        ]
