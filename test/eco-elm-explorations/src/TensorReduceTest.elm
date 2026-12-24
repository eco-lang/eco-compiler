module TensorReduceTest exposing (main)

{-| The reductions of `Tensor` have edge cases on which kernels can easily disagree: an empty
tensor, NaN, -0 and the order in which rounded numbers are added. These tests check:

  - `sum` on `F64`, `I32`, `U8` and `F32`, where the integer sums do not wrap, on an empty tensor
    and with a NaN;
  - `sum` starting from the first element, so that a lone -0 gives -0, and adding from left to
    right;
  - `mean`, which is NaN for an empty tensor;
  - `max` and `argmax`, which give `Nothing` for an empty tensor, prefer a NaN to any number, and
    in `argmax` give the first of several equal positions in row-major order.

-}

-- CHECK: sum: 10
-- CHECK: sum empty: 0
-- CHECK: sum lone -0 is -0: True
-- CHECK: sum left to right: 10000000000000000
-- CHECK: sum NaN: NaN
-- CHECK: sum I32: 4294967296
-- CHECK: sum U8: 765
-- CHECK: sum F32: 0.30000000447034836
-- CHECK: mean: 2.5
-- CHECK: mean empty: NaN
-- CHECK: max: Just 3
-- CHECK: max empty: Nothing
-- CHECK: max NaN: Just "NaN"
-- CHECK: max U8: Just 200
-- CHECK: argmax: Just 1
-- CHECK: argmax NaN: Just 2
-- CHECK: argmax 2-d (flat): Just 1
-- CHECK: argmax empty: Nothing
-- CHECK: argmax scalar: Just 0
-- EXIT: 0

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (run)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


{-| Returns the number as text. This is `String.fromFloat` under a short name.
-}
f : Float -> String
f =
    String.fromFloat


{-| Tells whether `x` is -0, which `==` does not distinguish from 0.
-}
isNegZero : Float -> Bool
isNegZero x =
    x == 0 && 1 / x < 0


main =
    run
        [ "sum: " ++ f (Tensor.sum (t F64 [ 2, 2 ] [ 1, 2, 3, 4 ]))
        , "sum empty: " ++ f (Tensor.sum (t F64 [ 0 ] []))
        , "sum lone -0 is -0: " ++ Debug.toString (isNegZero (Tensor.sum (t F64 [ 1 ] [ -0 ])))
        , "sum left to right: " ++ f (Tensor.sum (t F64 [ 3 ] [ 1.0e16, 1, 1 ]))
        , "sum NaN: " ++ f (Tensor.sum (t F64 [ 2 ] [ 1, 0 / 0 ]))
        , "sum I32: " ++ f (Tensor.sum (t I32 [ 3 ] [ 2147483647, 2147483647, 2 ]))
        , "sum U8: " ++ f (Tensor.sum (t U8 [ 3 ] [ 255, 255, 255 ]))
        , "sum F32: " ++ f (Tensor.sum (t F32 [ 2 ] [ 0.1, 0.2 ]))
        , "mean: " ++ f (Tensor.mean (t F64 [ 4 ] [ 1, 2, 3, 4 ]))
        , "mean empty: " ++ f (Tensor.mean (t F64 [ 0 ] []))
        , "max: " ++ Debug.toString (Tensor.max (t F64 [ 4 ] [ 1, 3, -2, 3 ]))
        , "max empty: " ++ Debug.toString (Tensor.max (t F64 [ 0 ] []))
        , "max NaN: " ++ Debug.toString (Maybe.map f (Tensor.max (t F64 [ 3 ] [ 1, 0 / 0, 3 ])))
        , "max U8: " ++ Debug.toString (Tensor.max (t U8 [ 3 ] [ 7, 200, 9 ]))
        , "argmax: " ++ Debug.toString (Tensor.argmax (t F64 [ 4 ] [ 1, 3, -2, 3 ]))
        , "argmax NaN: " ++ Debug.toString (Tensor.argmax (t F64 [ 4 ] [ 1, 3, 0 / 0, 0 / 0 ]))
        , "argmax 2-d (flat): " ++ Debug.toString (Tensor.argmax (t I32 [ 2, 2 ] [ 1, 9, 9, 2 ]))
        , "argmax empty: " ++ Debug.toString (Tensor.argmax (t F64 [ 2, 0 ] []))
        , "argmax scalar: " ++ Debug.toString (Tensor.argmax (t F64 [] [ 5 ]))
        ]
