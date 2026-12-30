module TensorArithmeticTest exposing (main)

{-| `Tensor` arithmetic follows the rules of the element type, and a kernel that computed in
another type might show it only at the edges.

The program checks such edges for `add`, `sub`, `mul`, `div`, `map` and `cast`:

  - broadcasting, including a scalar and an empty tensor;
  - `F64` division by zero, and `F32` rounding and overflow;
  - wrap-around in `I32` and `U8`;
  - integer division, which truncates toward zero and gives 0 for a division by 0, and for `I32`
    the most negative value divided by -1, which gives itself;
  - `map` on `F64`, `U8`, `Boolean` and `I32`, and on an empty tensor;
  - `cast` between some pairs of types, with NaN, an infinity and values out of range.

Among what is not tested: `map` on `F32` and `I64`, wrap-around in `I64`, and arithmetic on
`Boolean`, which ends the program.

-}

-- CHECK: F64 add: F64 [3] [1.5,0,1e+300]
-- CHECK: F64 div: F64 [4] [Infinity,-Infinity,NaN,3.5]
-- CHECK: broadcast [2,1]+[1,3]: F64 [2,3] [11,12,13,21,22,23]
-- CHECK: broadcast [2,3]-[3]: F64 [2,3] [0,0,0,3,3,3]
-- CHECK: broadcast scalar*[2,2]: F64 [2,2] [3,6,9,12]
-- CHECK: broadcast [1]+[0]: F64 [0] []
-- CHECK: F32 add: F32 [2] [0.30000001192092896,2.0000000300949324e+30]
-- CHECK: F32 div: F32 [2] [0.3333333432674408,0.6666666865348816]
-- CHECK: F32 mul overflow: F32 [1] [Infinity]
-- CHECK: I64 add: I64 [2] [12,-3]
-- CHECK: I64 div: I64 [4] [3,-3,0,0]
-- CHECK: I32 add wraps: I32 [1] [-2147483648]
-- CHECK: I32 mul wraps: I32 [2] [0,-196608]
-- CHECK: I32 div: I32 [4] [-2147483648,-3,0,0]
-- CHECK: U8 add wraps: U8 [2] [4,3]
-- CHECK: U8 sub wraps: U8 [1] [254]
-- CHECK: U8 mul wraps: U8 [1] [16]
-- CHECK: U8 div: U8 [2] [3,0]
-- CHECK: map sqrt F64: F64 [3] [2,1.4142135623730951,NaN]
-- CHECK: map into U8: U8 [3] [100,200,44]
-- CHECK: map into Boolean: Boolean [2] [0,1]
-- CHECK: map into I32: I32 [2] [3,-3]
-- CHECK: map empty: F64 [0,3] []
-- CHECK: cast F64->I32: I32 [5] [-2147483648,-2,2,0,0]
-- CHECK: cast F64->U8: U8 [4] [255,255,0,0]
-- CHECK: cast F64->F32: F32 [2] [0.10000000149011612,Infinity]
-- CHECK: cast F64->Boolean: Boolean [4] [0,0,0,1]
-- CHECK: cast Boolean->F64: F64 [2] [1,0]
-- CHECK: cast I32->U8: U8 [2] [44,255]
-- CHECK: cast F64->I64: I64 [2] [-2,0]
-- CHECK: cast same: F64 [1] [1.5]
-- EXIT: 0

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (run, show)


{-| Creates a tensor from its element type, shape and elements. If they do not fit together it
gives an empty `F64` tensor.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


main =
    run
        [ "F64 add: " ++ show (Tensor.add (t F64 [ 3 ] [ 1, 2, 3 ]) (t F64 [ 3 ] [ 0.5, -2, 1.0e300 ]))
        , "F64 div: " ++ show (Tensor.div (t F64 [ 4 ] [ 1, -1, 0, 7 ]) (t F64 [ 4 ] [ 0, 0, 0, 2 ]))
        , "broadcast [2,1]+[1,3]: " ++ show (Tensor.add (t F64 [ 2, 1 ] [ 10, 20 ]) (t F64 [ 1, 3 ] [ 1, 2, 3 ]))
        , "broadcast [2,3]-[3]: " ++ show (Tensor.sub (t F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ]) (t F64 [ 3 ] [ 1, 2, 3 ]))
        , "broadcast scalar*[2,2]: " ++ show (Tensor.mul (t F64 [] [ 3 ]) (t F64 [ 2, 2 ] [ 1, 2, 3, 4 ]))
        , "broadcast [1]+[0]: " ++ show (Tensor.add (t F64 [ 1 ] [ 5 ]) (t F64 [ 0 ] []))
        , "F32 add: " ++ show (Tensor.add (t F32 [ 2 ] [ 0.1, 1.0e30 ]) (t F32 [ 2 ] [ 0.2, 1.0e30 ]))
        , "F32 div: " ++ show (Tensor.div (t F32 [ 2 ] [ 1, 2 ]) (t F32 [ 2 ] [ 3, 3 ]))
        , "F32 mul overflow: " ++ show (Tensor.mul (t F32 [ 1 ] [ 1.0e30 ]) (t F32 [ 1 ] [ 1.0e30 ]))
        , "I64 add: " ++ show (Tensor.add (t I64 [ 2 ] [ 5, -5 ]) (t I64 [ 2 ] [ 7, 2 ]))
        , "I64 div: " ++ show (Tensor.div (t I64 [ 4 ] [ 7, -7, 7, 0 ]) (t I64 [ 4 ] [ 2, 2, 0, 0 ]))
        , "I32 add wraps: " ++ show (Tensor.add (t I32 [ 1 ] [ 2147483647 ]) (t I32 [ 1 ] [ 1 ]))
        , "I32 mul wraps: " ++ show (Tensor.mul (t I32 [ 2 ] [ 65536, -65536 ]) (t I32 [ 2 ] [ 65536, 3 ]))
        , "I32 div: " ++ show (Tensor.div (t I32 [ 4 ] [ -2147483648, -7, 5, 0 ]) (t I32 [ 4 ] [ -1, 2, 0, 0 ]))
        , "U8 add wraps: " ++ show (Tensor.add (t U8 [ 2 ] [ 250, 1 ]) (t U8 [ 2 ] [ 10, 2 ]))
        , "U8 sub wraps: " ++ show (Tensor.sub (t U8 [ 1 ] [ 3 ]) (t U8 [ 1 ] [ 5 ]))
        , "U8 mul wraps: " ++ show (Tensor.mul (t U8 [ 1 ] [ 16 ]) (t U8 [ 1 ] [ 17 ]))
        , "U8 div: " ++ show (Tensor.div (t U8 [ 2 ] [ 7, 7 ]) (t U8 [ 2 ] [ 2, 0 ]))
        , "map sqrt F64: " ++ show (Tensor.map sqrt (t F64 [ 3 ] [ 4, 2, -1 ]))
        , "map into U8: " ++ show (Tensor.map (\x -> x * 100) (t U8 [ 3 ] [ 1, 2, 3 ]))
        , "map into Boolean: " ++ show (Tensor.map (\x -> x - 1) (t Boolean [ 2 ] [ 1, 0 ]))
        , "map into I32: " ++ show (Tensor.map (\x -> x / 2) (t I32 [ 2 ] [ 7, -7 ]))
        , "map empty: " ++ show (Tensor.map (\x -> x + 1) (t F64 [ 0, 3 ] []))
        , "cast F64->I32: " ++ show (Tensor.cast I32 (t F64 [ 5 ] [ 2147483648, -2.7, 2.7, 0 / 0, 1 / 0 ]))
        , "cast F64->U8: " ++ show (Tensor.cast U8 (t F64 [ 4 ] [ 255.9, -1, 256, -0.5 ]))
        , "cast F64->F32: " ++ show (Tensor.cast F32 (t F64 [ 2 ] [ 0.1, 1.0e40 ]))
        , "cast F64->Boolean: " ++ show (Tensor.cast Boolean (t F64 [ 4 ] [ 0, -0, 0 / 0, 0.1 ]))
        , "cast Boolean->F64: " ++ show (Tensor.cast F64 (t Boolean [ 2 ] [ 1, 0 ]))
        , "cast I32->U8: " ++ show (Tensor.cast U8 (t I32 [ 2 ] [ 300, -1 ]))
        , "cast F64->I64: " ++ show (Tensor.cast I64 (t F64 [ 2 ] [ -2.5, 0 / 0 ]))
        , "cast same: " ++ show (Tensor.cast F64 (t F64 [ 1 ] [ 1.5 ]))
        ]
