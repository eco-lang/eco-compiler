module LetBoundaryShareTest exposing (main)

{-| A `let` that does work between two lambdas stays outside the inner one, so a partial application
computes it once.

`makeLookup n` binds `x = expensive n` and returns a function of `i`. Merging the two lambdas into
one function of two parameters would move `expensive n` under the inner lambda and compute it again
on every call of the returned function. `Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries`, which
does such merges, must therefore leave this one alone. The result is the same either way, so it
cannot show the difference: the `CHECK-MLIR-NOT` line does, by checking that no `makeLookup` takes
two `Int`s.

-}

-- CHECK: letBoundaryShare: 60300
-- CHECK-MLIR-NOT: makeLookup_$_{{[0-9]+}}(%arg0: i64, %arg1: i64)

import Html exposing (text)


{-| Returns a sum over 0 to `n`: work that is not cheap to repeat.
-}
expensive : Int -> Int
expensive n =
    List.foldl (\i acc -> acc + modBy 7 i) 0 (List.range 0 n)


{-| Returns a function that gives `i * 3`. It uses `x` without letting it change the result.
-}
makeLookup : Int -> (Int -> Int)
makeLookup n =
    let
        x =
            expensive n
    in
    \i -> x * 0 + i * 3


{-| Returns `acc` plus `f k`, `f (k - 1)` and so on down to `f 1`.
-}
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
