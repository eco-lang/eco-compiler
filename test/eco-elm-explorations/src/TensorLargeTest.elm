module TensorLargeTest exposing (main)

{-| Each tensor here has 1,000,000 `F64` elements, about 8 MB, far above the size from which the
native runtime allocates an object as a large one. The program makes many of them in turn, and
most soon become garbage, so an error in how such objects are placed or reclaimed could lose
elements or exhaust memory. Their reclamation by minor collections is what the program is meant to
exercise.

It adds 0.5 to every element 50 times, reshaping along the way, and the assertions check the size,
sum and shape of the final tensor. They do not check how much memory is used.

-}

-- CHECK: size: 1000000
-- CHECK: sum: 25000000
-- CHECK: shape: [1000,1000]

import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (ints, run)


{-| The tensor added at each step. Despite the name, its elements are 0.5.
-}
ones : Tensor
ones =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fill F64 [ 1000000 ] 0.5)


{-| Returns `acc` with `ones` added, of shape `[1000,1000]` when `i` is even and `[1000000]` when
it is odd.
-}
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
