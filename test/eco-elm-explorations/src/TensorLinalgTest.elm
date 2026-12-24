module TensorLinalgTest exposing (main)

{-| `Tensor` defines how its matrix product and inverse are computed, so that hosts agree, and a
kernel that rounds differently may be wrong only in the last digits. The expected results are
therefore printed in full. These tests check:

  - `matmul` on `F64`, `F32`, `I32` and `U8`, with wrapping in the integer types, and zeros when
    the inner dimension is 0;
  - `dot` on `F64`, an empty tensor and `I64`, and `outer` on `F64` and `U8`;
  - `inverse` on matrices that include one needing a row swap, one with two equal candidates for
    the pivot, an `F32` one and an empty one;
  - `inverse` giving `Nothing` for a singular matrix, an integer one, one that is not square and a
    vector;
  - a matrix times its inverse, which is the identity up to rounding.

The matrix of "inverse FMA canary" has a second pivot of 2^-54 in exact arithmetic. It is 0, and
the result `Nothing`, only if the product is rounded before the subtraction. A fused multiply-add,
which rounds once, would give a `Just`.

-}

-- CHECK: matmul [2,3]x[3,2]: F64 [2,2] [58,64,139,154]
-- CHECK: matmul k=0: F64 [2,3] [0,0,0,0,0,0]
-- CHECK: matmul I32 wraps: I32 [1,1] [5]
-- CHECK: matmul U8: U8 [1,1] [44]
-- CHECK: matmul F32: F32 [1,1] [0.30000001192092896]
-- CHECK: dot: 12
-- CHECK: dot empty: 0
-- CHECK: dot I64: 39
-- CHECK: outer: F64 [2,3] [3,4,5,6,8,10]
-- CHECK: outer U8: U8 [2,1] [16,34]
-- CHECK: inverse diag: Just F64 [2,2] [0.5,0,0,0.25]
-- CHECK: inverse swap: Just F64 [2,2] [0,1,1,0]
-- CHECK: inverse 3x3: Just F64 [3,3] [0.75,0.49999999999999994,0.24999999999999994,0.49999999999999994,0.9999999999999999,0.4999999999999999,0.24999999999999997,0.49999999999999994,0.7499999999999999]
-- CHECK: inverse integer, exact: Just F64 [2,2] [1,-1,-1,2]
-- CHECK: inverse ties: Just F64 [2,2] [0.5,-0.5,0.5,0.5]
-- CHECK: inverse singular: Nothing
-- CHECK: inverse FMA canary: Nothing
-- CHECK: inverse F32: Just F32 [2,2] [0.3333333432674408,0,0,0.3333333432674408]
-- CHECK: inverse I32: Nothing
-- CHECK: inverse not square: Nothing
-- CHECK: inverse rank 1: Nothing
-- CHECK: inverse 0x0: Just F64 [0,0] []
-- CHECK: inverse x matmul: Just "F64 [2,2] [1.0000000000000002,0,0,1.0000000000000002]"
-- EXIT: 0

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (maybeT, run, show)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


main =
    run
        [ "matmul [2,3]x[3,2]: " ++ show (Tensor.matmul (t F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ]) (t F64 [ 3, 2 ] [ 7, 8, 9, 10, 11, 12 ]))
        , "matmul k=0: " ++ show (Tensor.matmul (t F64 [ 2, 0 ] []) (t F64 [ 0, 3 ] []))
        , "matmul I32 wraps: " ++ show (Tensor.matmul (t I32 [ 1, 2 ] [ 65536, 1 ]) (t I32 [ 2, 1 ] [ 65536, 5 ]))
        , "matmul U8: " ++ show (Tensor.matmul (t U8 [ 1, 2 ] [ 200, 100 ]) (t U8 [ 2, 1 ] [ 1, 1 ]))
        , "matmul F32: " ++ show (Tensor.matmul (t F32 [ 1, 2 ] [ 0.1, 0.2 ]) (t F32 [ 2, 1 ] [ 1, 1 ]))
        , "dot: " ++ String.fromFloat (Tensor.dot (t F64 [ 3 ] [ 1, 2, 3 ]) (t F64 [ 3 ] [ 4, -5, 6 ]))
        , "dot empty: " ++ String.fromFloat (Tensor.dot (t F64 [ 0 ] []) (t F64 [ 0 ] []))
        , "dot I64: " ++ String.fromFloat (Tensor.dot (t I64 [ 2 ] [ 3, 4 ]) (t I64 [ 2 ] [ 5, 6 ]))
        , "outer: " ++ show (Tensor.outer (t F64 [ 2 ] [ 1, 2 ]) (t F64 [ 3 ] [ 3, 4, 5 ]))
        , "outer U8: " ++ show (Tensor.outer (t U8 [ 2 ] [ 16, 2 ]) (t U8 [ 1 ] [ 17 ]))
        , "inverse diag: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 2, 0, 0, 4 ]))
        , "inverse swap: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 0, 1, 1, 0 ]))
        , "inverse 3x3: " ++ maybeT (Tensor.inverse (t F64 [ 3, 3 ] [ 2, -1, 0, -1, 2, -1, 0, -1, 2 ]))
        , "inverse integer, exact: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 2, 1, 1, 1 ]))
        , "inverse ties: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 1, 1, -1, 1 ]))
        , "inverse singular: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 1, 2, 2, 4 ]))
        , "inverse FMA canary: " ++ maybeT (Tensor.inverse (t F64 [ 2, 2 ] [ 1, 1 + 2 ^ -27, 1 - 2 ^ -27, 1 ]))
        , "inverse F32: " ++ maybeT (Tensor.inverse (t F32 [ 2, 2 ] [ 3, 0, 0, 3 ]))
        , "inverse I32: " ++ maybeT (Tensor.inverse (t I32 [ 2, 2 ] [ 1, 0, 0, 1 ]))
        , "inverse not square: " ++ maybeT (Tensor.inverse (t F64 [ 2, 3 ] [ 1, 0, 0, 0, 1, 0 ]))
        , "inverse rank 1: " ++ maybeT (Tensor.inverse (t F64 [ 1 ] [ 2 ]))
        , "inverse 0x0: " ++ maybeT (Tensor.inverse (t F64 [ 0, 0 ] []))
        , "inverse x matmul: " ++ Debug.toString (Maybe.map (\i -> show (Tensor.matmul (t F64 [ 2, 2 ] [ 4, 7, 2, 6 ]) i)) (Tensor.inverse (t F64 [ 2, 2 ] [ 4, 7, 2, 6 ])))
        ]
