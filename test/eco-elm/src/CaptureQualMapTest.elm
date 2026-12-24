module CaptureQualMapTest exposing (main)

{-| A user-written map over a user-written right fold, called with three
different functions, gives each function's results.

`myMap f xs` folds `xs` with `myFoldr`, a user-written right fold, passing
it the lambda `\x acc -> f x :: acc`. It is called with `double`, with
`square`, and, through `shiftAll 10`, with a lambda that captures `k`. Mapping
`[ 1, 2, 3 ]` gives `[2,4,6]`, `[1,4,9]` and `[11,12,13]`.

## eco

The monomorphizer tells copies of one lambda apart by the functions they capture. The lambda in
`myMap` captures `f`, so its copies for the three functions are different, and each can have a
`myFoldr` of its own that calls it directly. If the copies were confused, one function's results
would appear in another's line. The results must be those of one shared `myFoldr` that calls
whatever function it is given. This test checks results only;
test/eco-mlir/src/CaptureQualFoldTest.elm is the same program with checks on the calls in the MLIR.

-}

-- CHECK: doubled: [2,4,6]
-- CHECK: squared: [1,4,9]
-- CHECK: shifted: [11,12,13]

import Html exposing (text)


{-| Folds a list from the right, by plain recursion.
-}
myFoldr : (a -> b -> b) -> b -> List a -> b
myFoldr fn acc xs =
    case xs of
        [] ->
            acc

        y :: ys ->
            fn y (myFoldr fn acc ys)


{-| Maps `f` over a list with `myFoldr`. The lambda it passes captures `f`.
-}
myMap : (a -> b) -> List a -> List b
myMap f xs =
    myFoldr (\x acc -> f x :: acc) [] xs


{-| Returns `x * 2`.
-}
double : Int -> Int
double x =
    x * 2


{-| Returns `x * x`.
-}
square : Int -> Int
square x =
    x * x


{-| Adds `k` to each element, through a lambda that captures `k`.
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
