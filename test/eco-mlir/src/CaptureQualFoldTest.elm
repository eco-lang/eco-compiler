module CaptureQualFoldTest exposing (main)

{-| A user-written map over a user-written right fold, called with three
different functions, gives each function's results.

`myMap f xs` folds `xs` with `myFoldr`, a user-written right fold, passing
it the lambda `\x acc -> f x :: acc`. It is called with `double`, with
`square`, and, through `shiftAll 10`, with a lambda that captures `k`. Mapping
`[ 1, 2, 3 ]` gives `[2,4,6]`, `[1,4,9]` and `[11,12,13]`.

## eco

The lambda that `myMap` passes to `myFoldr` captures `f`, which is a different function in each of
the three uses. The compiler must tell the three copies of the lambda apart by what they capture, so
that `myFoldr` gets a specialization for each and calls it directly. If the copies counted as one
function, `myFoldr` would have one specialization, whose call `fn y (...)` could not be resolved to
one of them. The output would still be right, so the CHECK-MLIR-NOT lines assert that the program
has no generic application.

`test/eco-elm/src/CaptureQualMapTest.elm` checks the results of the same program.

-}

-- CHECK: doubled: [2,4,6]
-- CHECK: squared: [1,4,9]
-- CHECK: shifted: [11,12,13]
-- CHECK-MODE: optimized
-- CHECK-MLIR-NOT: generic_apply
-- CHECK-MLIR-NOT: segmentation_unknown

import Html exposing (text)


{-| Folds a list from the right. The call of `fn` is the one that must be direct.
-}
myFoldr : (a -> b -> b) -> b -> List a -> b
myFoldr fn acc xs =
    case xs of
        [] ->
            acc

        y :: ys ->
            fn y (myFoldr fn acc ys)


{-| Maps `f` over a list with `myFoldr`, through a lambda that captures `f`.
-}
myMap : (a -> b) -> List a -> List b
myMap f xs =
    myFoldr (\x acc -> f x :: acc) [] xs


{-| Doubles a number. It is one of the functions mapped.
-}
double : Int -> Int
double x =
    x * 2


{-| Squares a number. It is one of the functions mapped.
-}
square : Int -> Int
square x =
    x * x


{-| Adds `k` to each number, mapping a lambda that captures `k`.
-}
shiftAll : Int -> List Int -> List Int
shiftAll k xs =
    myMap (\x -> x + k) xs


main =
    let
        _ =
            Debug.log "doubled" (myMap double [ 1, 2, 3 ])

        _ =
            Debug.log "squared" (myMap square [ 1, 2, 3 ])

        _ =
            Debug.log "shifted" (shiftAll 10 [ 1, 2, 3 ])
    in
    text "done"
