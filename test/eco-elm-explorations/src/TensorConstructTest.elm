module TensorConstructTest exposing (main)

{-| A `Tensor` constructor must refuse a shape or a length that does not fit, and must convert
each number to the element type in the same way on every host. These tests check:

  - `fromList`, `fromIntList`, `fromFloatList`, `zeros`, `fill` and `range` on valid arguments;
  - `Nothing` for invalid arguments of `fromList`, `fromIntList`, `zeros` and `range`, such as nine
    dimensions or a step of 0;
  - `fromIntList` wrapping `Int`s that do not fit into `I32` or `U8`, and rounding one for `F32`;
  - the numbers of `inputs` written into each element type and read back as `Float`s;
  - `toIntList` of an `F64` tensor, `size` and `dtype`.

-}

-- CHECK: fromList: Just F64 [2,2] [1,2,3,4]
-- CHECK: fromList rank 0: Just F64 [] [7.5]
-- CHECK: fromList empty: Just F32 [2,0,3] []
-- CHECK: fromList negative dim: Nothing
-- CHECK: fromList 9 dims: Nothing
-- CHECK: fromList 8 dims: Just F64 [1,1,1,1,1,1,1,1] [1]
-- CHECK: fromList too many elements: Nothing
-- CHECK: fromList zero dim beside huge ones: Just U8 [1099511627776,0,1099511627776] []
-- CHECK: fromList short list: Nothing
-- CHECK: fromList long list: Nothing
-- CHECK: fromIntList I64: Just I64 [3] [1,-2,4611686018427388000]
-- CHECK: fromIntList I32 wraps: Just I32 [3] [5,-1,-2147483648]
-- CHECK: fromIntList U8 wraps: Just U8 [3] [44,255,255]
-- CHECK: fromIntList Boolean: Just Boolean [3] [0,1,1]
-- CHECK: fromIntList F32 rounds: Just F32 [1] [16777216]
-- CHECK: fromIntList bad length: Nothing
-- CHECK: fromFloatList: F64 [3] [1,2.5,-3]
-- CHECK: fromFloatList []: F64 [0] []
-- CHECK: zeros: Just I32 [2,2] [0,0,0,0]
-- CHECK: zeros invalid: Nothing
-- CHECK: fill: Just U8 [3] [1,1,1]
-- CHECK: fill Boolean NaN: Just Boolean [2] [0,0]
-- CHECK: range: Just F64 [4] [0,0.25,0.5,0.75]
-- CHECK: range partial step: Just F64 [4] [0,0.3,0.6,0.8999999999999999]
-- CHECK: range down: Just F64 [3] [3,2,1]
-- CHECK: range empty: Just F64 [0] []
-- CHECK: range step 0: Nothing
-- CHECK: range step NaN: Nothing
-- CHECK: range NaN stop: Just F64 [0] []
-- CHECK: range too long: Nothing
-- CHECK: range infinite: Nothing
-- CHECK: inputs: [NaN,Infinity,-Infinity,2147483648,-2147483649,9223372036854776000,255.9,-1,-0.5]
-- CHECK: into F64: Just F64 [9] [NaN,Infinity,-Infinity,2147483648,-2147483649,9223372036854776000,255.9,-1,-0.5]
-- CHECK: into F32: Just F32 [9] [NaN,Infinity,-Infinity,2147483648,-2147483648,9223372036854776000,255.89999389648438,-1,-0.5]
-- CHECK: into I64: Just I64 [9] [0,9223372036854776000,-9223372036854776000,2147483648,-2147483649,9223372036854776000,255,-1,0]
-- CHECK: into I32: Just I32 [9] [0,0,0,-2147483648,2147483647,0,255,-1,0]
-- CHECK: into U8: Just U8 [9] [0,0,0,0,255,0,255,255,0]
-- CHECK: into Boolean: Just Boolean [9] [0,1,1,1,1,1,1,1,1]
-- CHECK: -0 into Boolean: Just Boolean [1] [0]
-- CHECK: toIntList of F64: Just [-2,0,2,1000]
-- CHECK: size: Just 24
-- CHECK: dtype: Just Boolean
-- EXIT: 0

import Tensor exposing (DType(..))
import TensorTestHelp exposing (floats, maybeT, run, show)


{-| Numbers that some element type cannot hold: NaN, the infinities, whole numbers just outside
the range of `I32` or `I64`, fractions and negative numbers. 2^63 is written with an exponent on
purpose, which makes it a `Float` literal.
-}
inputs : List Float
inputs =
    [ 0 / 0, 1 / 0, -1 / 0, 2147483648, -2147483649, 9.223372036854775808e18, 255.9, -1, -0.5 ]


{-| Returns a line, labelled `name`, with the tensor of element type `t` made from `inputs`.
-}
conversion : DType -> String -> String
conversion t name =
    name ++ ": " ++ maybeT (Tensor.fromList t [ List.length inputs ] inputs)


main =
    run
        [ "fromList: " ++ maybeT (Tensor.fromList F64 [ 2, 2 ] [ 1, 2, 3, 4 ])
        , "fromList rank 0: " ++ maybeT (Tensor.fromList F64 [] [ 7.5 ])
        , "fromList empty: " ++ maybeT (Tensor.fromList F32 [ 2, 0, 3 ] [])
        , "fromList negative dim: " ++ maybeT (Tensor.fromList F64 [ 2, -1 ] [])
        , "fromList 9 dims: " ++ maybeT (Tensor.fromList F64 [ 1, 1, 1, 1, 1, 1, 1, 1, 1 ] [ 1 ])
        , "fromList 8 dims: " ++ maybeT (Tensor.fromList F64 [ 1, 1, 1, 1, 1, 1, 1, 1 ] [ 1 ])
        , "fromList too many elements: " ++ maybeT (Tensor.fromList F64 [ 100000, 100000 ] [])
        , "fromList zero dim beside huge ones: " ++ maybeT (Tensor.fromList U8 [ 1099511627776, 0, 1099511627776 ] [])
        , "fromList short list: " ++ maybeT (Tensor.fromList F64 [ 3 ] [ 1, 2 ])
        , "fromList long list: " ++ maybeT (Tensor.fromList F64 [ 1 ] [ 1, 2 ])
        , "fromIntList I64: " ++ maybeT (Tensor.fromIntList I64 [ 3 ] [ 1, -2, 4611686018427387904 ])
        , "fromIntList I32 wraps: " ++ maybeT (Tensor.fromIntList I32 [ 3 ] [ 4294967301, -1, 2147483648 ])
        , "fromIntList U8 wraps: " ++ maybeT (Tensor.fromIntList U8 [ 3 ] [ 300, -1, 255 ])
        , "fromIntList Boolean: " ++ maybeT (Tensor.fromIntList Boolean [ 3 ] [ 0, 2, -1 ])
        , "fromIntList F32 rounds: " ++ maybeT (Tensor.fromIntList F32 [ 1 ] [ 16777217 ])
        , "fromIntList bad length: " ++ maybeT (Tensor.fromIntList I64 [ 2 ] [ 1 ])
        , "fromFloatList: " ++ show (Tensor.fromFloatList [ 1, 2.5, -3 ])
        , "fromFloatList []: " ++ show (Tensor.fromFloatList [])
        , "zeros: " ++ maybeT (Tensor.zeros I32 [ 2, 2 ])
        , "zeros invalid: " ++ maybeT (Tensor.zeros I32 [ -2 ])
        , "fill: " ++ maybeT (Tensor.fill U8 [ 3 ] 257)
        , "fill Boolean NaN: " ++ maybeT (Tensor.fill Boolean [ 2 ] (0 / 0))
        , "range: " ++ maybeT (Tensor.range 0 1 0.25)
        , "range partial step: " ++ maybeT (Tensor.range 0 1 0.3)
        , "range down: " ++ maybeT (Tensor.range 3 0 -1)
        , "range empty: " ++ maybeT (Tensor.range 3 0 1)
        , "range step 0: " ++ maybeT (Tensor.range 0 1 0)
        , "range step NaN: " ++ maybeT (Tensor.range 0 1 (0 / 0))
        , "range NaN stop: " ++ maybeT (Tensor.range 0 (0 / 0) 1)
        , "range too long: " ++ maybeT (Tensor.range 0 1 1.0e-10)
        , "range infinite: " ++ maybeT (Tensor.range 0 (1 / 0) 1)
        , "inputs: " ++ floats inputs
        , conversion F64 "into F64"
        , conversion F32 "into F32"
        , conversion I64 "into I64"
        , conversion I32 "into I32"
        , conversion U8 "into U8"
        , conversion Boolean "into Boolean"
        , "-0 into Boolean: " ++ maybeT (Tensor.fromList Boolean [ 1 ] [ -0 ])
        , "toIntList of F64: " ++ Debug.toString (Maybe.map Tensor.toIntList (Tensor.fromList F64 [ 4 ] [ -2.7, 0 / 0, 2.7, 1.0e3 ]))
        , "size: " ++ Debug.toString (Maybe.map Tensor.size (Tensor.zeros F64 [ 2, 3, 4 ]))
        , "dtype: " ++ Debug.toString (Maybe.map Tensor.dtype (Tensor.zeros Boolean [ 1 ]))
        ]
