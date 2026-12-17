module TensorLargeTest exposing (main)

{-| A 10^6-element F64 tensor through `add`, `reshape` and `sum` 50 times
(plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md; 8 MB tensors exercise plan 02's large
object placement and their reclamation by minor collections). Only the result is checked.
-}

-- CHECK: size: 1000000
-- CHECK: sum: 25000000
-- CHECK: shape: [1000,1000]

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (ints, run)


ones : Tensor
ones =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fill F64 [ 1000000 ] 0.5)


step : Int -> Tensor -> Tensor
step i acc =
    let
        next =
            Tensor.add (Maybe.withDefault acc (Tensor.reshape [ 1000000 ] acc)) ones
    in
    if modBy 2 i == 0 then
        Maybe.withDefault next (Tensor.reshape [ 1000, 1000 ] next)

    else
        next


main =
    let
        start =
            Maybe.withDefault ones (Tensor.zeros F64 [ 1000000 ])

        final =
            List.foldl step start (List.range 1 50)
    in
    run
        [ "size: " ++ String.fromInt (Tensor.size final)
        , "sum: " ++ String.fromFloat (Tensor.sum final)
        , "shape: " ++ ints (Tensor.shape final)
        ]
