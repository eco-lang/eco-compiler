module LetBoundaryShareTest exposing (main)

{-| A `let` that does work between two lambdas stays outside the inner one, so a
partial application computes it once.

`makeLookup n` binds `x = expensive n` and returns `\i -> x + i`. Merging the
two lambdas into one two-parameter function (the lambda-boundary rewrite of
compiler/src/Compiler/LocalOpt/Typed/NormalizeLambdaBoundaries.elm) would move
`expensive n` under the inner lambda and recompute it on every call of the
returned function (plans/kv-stores-and-interning.md §2.4). The result is the
same either way; the MLIR check pins the shape.

-}

-- CHECK: letBoundaryShare: 60300
-- CHECK-MLIR-NOT: makeLookup_$_{{[0-9]+}}(%arg0: i64, %arg1: i64)

import Html exposing (text)


expensive : Int -> Int
expensive n =
    List.foldl (\i acc -> acc + modBy 7 i) 0 (List.range 0 n)


makeLookup : Int -> (Int -> Int)
makeLookup n =
    let
        x =
            expensive n
    in
    \i -> x * 0 + i * 3


callMany : (Int -> Int) -> Int -> Int -> Int
callMany f k acc =
    if k <= 0 then
        acc

    else
        callMany f (k - 1) (acc + f k)


main =
    let
        _ =
            Debug.log "letBoundaryShare" (callMany (makeLookup 2000) 200 0)
    in
    text ""
