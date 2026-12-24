module TensorEqualityTest exposing (main)

{-| The declaration of `Tensor` says nothing about its contents, so `==` and `Debug.toString` need
code of their own for it, and a gap there could give a wrong answer. These tests check:

  - `==` comparing element type, shape and elements, with -0 equal to 0 and two separately built
    NaN tensors unequal;
  - `==` on the results of `reshape` and `transpose`;
  - `==` on a record and a list that hold a tensor, and `/=` on a `Maybe` that holds one;
  - the text `Debug.toString` gives for each element type, for an empty tensor and for a tensor in
    a record.

-}

-- CHECK: same: True
-- CHECK: different element: False
-- CHECK: different shape: False
-- CHECK: different dtype: False
-- CHECK: NaN: False
-- CHECK: -0 and 0: True
-- CHECK: empty [0] and [0,0]: False
-- CHECK: after reshape: True
-- CHECK: transpose twice: True
-- CHECK: in a record: True
-- CHECK: in a list: True
-- CHECK: in a Maybe: True
-- CHECK: toString F64: <tensor F64 [2] [1.5,0]>
-- CHECK: toString F32: <tensor F32 [1,1] [0.5]>
-- CHECK: toString I64: <tensor I64 [2] [-3,4]>
-- CHECK: toString I32: <tensor I32 [] [7]>
-- CHECK: toString U8: <tensor U8 [3] [0,1,255]>
-- CHECK: toString Boolean: <tensor Boolean [2] [True,False]>
-- CHECK: toString empty: <tensor F64 [0] []>
-- CHECK: toString in a record: { n = 1, tensor = <tensor I32 [1] [1]> }
-- EXIT: 0

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (run)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


{-| Returns a line with the name of a comparison and its result.
-}
eq : String -> Bool -> String
eq name b =
    name ++ ": " ++ Debug.toString b


main =
    run
        [ eq "same" (t F64 [ 2 ] [ 1, 2 ] == t F64 [ 2 ] [ 1, 2 ])
        , eq "different element" (t F64 [ 2 ] [ 1, 2 ] == t F64 [ 2 ] [ 1, 3 ])
        , eq "different shape" (t F64 [ 2, 1 ] [ 1, 2 ] == t F64 [ 1, 2 ] [ 1, 2 ])
        , eq "different dtype" (t F64 [ 2 ] [ 1, 2 ] == t F32 [ 2 ] [ 1, 2 ])
        , eq "NaN" (t F64 [ 1 ] [ 0 / 0 ] == t F64 [ 1 ] [ 0 / 0 ])
        , eq "-0 and 0" (t F64 [ 1 ] [ -0 ] == t F64 [ 1 ] [ 0 ])
        , eq "empty [0] and [0,0]" (t F64 [ 0 ] [] == t F64 [ 0, 0 ] [])
        , eq "after reshape" (Tensor.reshape [ 2 ] (t I32 [ 1, 2 ] [ 1, 2 ]) == Just (t I32 [ 2 ] [ 1, 2 ]))
        , eq "transpose twice" (Tensor.transpose (Tensor.transpose (t U8 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ])) == t U8 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ])
        , eq "in a record" ({ a = t F64 [ 1 ] [ 1 ], b = 2 } == { a = t F64 [ 1 ] [ 1 ], b = 2 })
        , eq "in a list" ([ t Boolean [ 2 ] [ 1, 0 ] ] == [ t Boolean [ 2 ] [ 1, 0 ] ])
        , eq "in a Maybe" (Just (t I64 [ 1 ] [ 3 ]) /= Just (t I64 [ 1 ] [ 4 ]))
        , "toString F64: " ++ Debug.toString (t F64 [ 2 ] [ 1.5, -0 ])
        , "toString F32: " ++ Debug.toString (t F32 [ 1, 1 ] [ 0.5 ])
        , "toString I64: " ++ Debug.toString (t I64 [ 2 ] [ -3, 4 ])
        , "toString I32: " ++ Debug.toString (t I32 [] [ 7 ])
        , "toString U8: " ++ Debug.toString (t U8 [ 3 ] [ 0, 1, 255 ])
        , "toString Boolean: " ++ Debug.toString (t Boolean [ 2 ] [ 1, 0 ])
        , "toString empty: " ++ Debug.toString (t F64 [ 0 ] [])
        , "toString in a record: " ++ Debug.toString { tensor = t I32 [ 1 ] [ 1 ], n = 1 }
        ]
