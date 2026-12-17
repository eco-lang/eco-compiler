module TensorMathTest exposing (main)

{-| `Tensor.Math`: linear-algebra vectors and matrices as F64 tensors and back, the Mat4 column-major
layout, `toMat4 (fromMat4 m) == Just m`, and `Nothing` for a wrong shape or element type
(plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md).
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


t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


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
