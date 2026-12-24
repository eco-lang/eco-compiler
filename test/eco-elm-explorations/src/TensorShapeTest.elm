module TensorShapeTest exposing (main)

{-| The shape operations of `Tensor` move elements by index arithmetic, where a mistake can give a
valid tensor with elements in the wrong places. These tests check the shape and the elements after
`reshape`, `transpose`, `slice` and `concat`, and single elements read with `get`. For each
function but `transpose`, which cannot fail, they also check `Nothing` for invalid arguments, such
as an index out of range or tensors whose shapes do not fit together.
-}

-- CHECK: m23: F64 [2,3] [1,2,3,4,5,6]
-- CHECK: get [1,2]: Just 6
-- CHECK: get [0,0]: Just 1
-- CHECK: get [2,0]: Nothing
-- CHECK: get [-1,0]: Nothing
-- CHECK: get [1]: Nothing
-- CHECK: get [] of a scalar: Just 4.5
-- CHECK: reshape [3,2]: Just F64 [3,2] [1,2,3,4,5,6]
-- CHECK: reshape [6]: Just F64 [6] [1,2,3,4,5,6]
-- CHECK: reshape [4]: Nothing
-- CHECK: reshape [-2,-3]: Nothing
-- CHECK: transpose m23: F64 [3,2] [1,4,2,5,3,6]
-- CHECK: transpose 234: I32 [4,3,2] [0,12,4,16,8,20,1,13,5,17,9,21,2,14,6,18,10,22,3,15,7,19,11,23]
-- CHECK: transpose vector: F64 [2] [1,2]
-- CHECK: slice rows 1..2: Just F64 [1,3] [4,5,6]
-- CHECK: slice cols 1..3: Just F64 [2,2] [2,3,5,6]
-- CHECK: slice empty: Just F64 [0,3] []
-- CHECK: slice 3-d: Just I32 [1,2,2] [18,19,22,23]
-- CHECK: slice end past: Nothing
-- CHECK: slice start > end: Nothing
-- CHECK: slice leading dimension only: Just F64 [1,3] [1,2,3]
-- CHECK: slice too many pairs: Nothing
-- CHECK: concat axis 0: Just F64 [4,3] [1,2,3,4,5,6,1,2,3,4,5,6]
-- CHECK: concat axis 1: Just F64 [2,6] [1,2,3,1,2,3,4,5,6,4,5,6]
-- CHECK: concat one: Just F64 [2,3] [1,2,3,4,5,6]
-- CHECK: concat none: Nothing
-- CHECK: concat bad axis: Nothing
-- CHECK: concat shape mismatch: Nothing
-- CHECK: concat dtype mismatch: Nothing
-- CHECK: concat of vectors: Just F64 [3] [1,2,3]
-- CHECK: concat scalar: Nothing
-- EXIT: 0

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (maybeT, run, show)


{-| A matrix of 2 rows and 3 columns, holding 1 to 6 in row-major order.
-}
m23 : Tensor
m23 =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ])


{-| An `I32` tensor of shape `[2,3,4]` in which each element is its own row-major position.
-}
t234 : Tensor
t234 =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList I32 [ 2, 3, 4 ] (List.map toFloat (List.range 0 23)))


main =
    run
        [ "m23: " ++ show m23
        , "get [1,2]: " ++ Debug.toString (Tensor.get [ 1, 2 ] m23)
        , "get [0,0]: " ++ Debug.toString (Tensor.get [ 0, 0 ] m23)
        , "get [2,0]: " ++ Debug.toString (Tensor.get [ 2, 0 ] m23)
        , "get [-1,0]: " ++ Debug.toString (Tensor.get [ -1, 0 ] m23)
        , "get [1]: " ++ Debug.toString (Tensor.get [ 1 ] m23)
        , "get [] of a scalar: " ++ Debug.toString (Maybe.andThen (Tensor.get []) (Tensor.fromList F64 [] [ 4.5 ]))
        , "reshape [3,2]: " ++ maybeT (Tensor.reshape [ 3, 2 ] m23)
        , "reshape [6]: " ++ maybeT (Tensor.reshape [ 6 ] m23)
        , "reshape [4]: " ++ maybeT (Tensor.reshape [ 4 ] m23)
        , "reshape [-2,-3]: " ++ maybeT (Tensor.reshape [ -2, -3 ] m23)
        , "transpose m23: " ++ show (Tensor.transpose m23)
        , "transpose 234: " ++ show (Tensor.transpose t234)
        , "transpose vector: " ++ show (Tensor.transpose (Tensor.fromFloatList [ 1, 2 ]))
        , "slice rows 1..2: " ++ maybeT (Tensor.slice [ ( 1, 2 ), ( 0, 3 ) ] m23)
        , "slice cols 1..3: " ++ maybeT (Tensor.slice [ ( 0, 2 ), ( 1, 3 ) ] m23)
        , "slice empty: " ++ maybeT (Tensor.slice [ ( 1, 1 ), ( 0, 3 ) ] m23)
        , "slice 3-d: " ++ maybeT (Tensor.slice [ ( 1, 2 ), ( 1, 3 ), ( 2, 4 ) ] t234)
        , "slice end past: " ++ maybeT (Tensor.slice [ ( 0, 3 ), ( 0, 3 ) ] m23)
        , "slice start > end: " ++ maybeT (Tensor.slice [ ( 2, 1 ), ( 0, 3 ) ] m23)
        , "slice leading dimension only: " ++ maybeT (Tensor.slice [ ( 0, 1 ) ] m23)
        , "slice too many pairs: " ++ maybeT (Tensor.slice [ ( 0, 1 ), ( 0, 1 ), ( 0, 1 ) ] m23)
        , "concat axis 0: " ++ maybeT (Tensor.concat 0 [ m23, m23 ])
        , "concat axis 1: " ++ maybeT (Tensor.concat 1 [ m23, m23 ])
        , "concat one: " ++ maybeT (Tensor.concat 0 [ m23 ])
        , "concat none: " ++ maybeT (Tensor.concat 0 [])
        , "concat bad axis: " ++ maybeT (Tensor.concat 2 [ m23, m23 ])
        , "concat shape mismatch: " ++ maybeT (Tensor.concat 0 [ m23, Tensor.transpose m23 ])
        , "concat dtype mismatch: " ++ maybeT (Tensor.concat 0 [ m23, Tensor.cast F32 m23 ])
        , "concat of vectors: " ++ maybeT (Tensor.concat 0 [ Tensor.fromFloatList [ 1 ], Tensor.fromFloatList [], Tensor.fromFloatList [ 2, 3 ] ])
        , "concat scalar: " ++ maybeT (Maybe.andThen (\s -> Tensor.concat 0 [ s, s ]) (Tensor.fromList F64 [] [ 1 ]))
        ]
