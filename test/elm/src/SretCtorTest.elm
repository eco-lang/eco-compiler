module SretCtorTest exposing (main)

{-| Functions that return a value of a custom type with one constructor of two or three fields give
the right fields to callers that take the result apart.


## eco

With `repr.sretCtors` on, such a function can be compiled as a _worker_, named with the suffix
`$sret`, that returns the fields as separate results, as is done for tuples. A shim under the
function's own name rebuilds the value for callers that need it whole.

The lines cover a result taken apart by `case` and by a `let`, a result built in several branches, a
tail-recursive function, a Float field (returned raw), a Bool field, values put in a list, and a
function that takes apart the results of two others.

-}

-- CHECK: case: 7
-- CHECK: let: "a3"
-- CHECK: branches: [10,-1]
-- CHECK: loop: 55
-- CHECK: float: 3.75
-- CHECK: bool: [True,False]
-- CHECK: escape: [Ok2 1 "x",Ok2 2 "y"]
-- CHECK: chain: 12

import Html exposing (text)


{-| A type with one constructor of two fields, one raw and one boxed.
-}
type Ok2
    = Ok2 Int String


{-| A type with one constructor of three Float fields.
-}
type Vec
    = Vec Float Float Float


{-| A type with a Bool field, which is held boxed.
-}
type Flag
    = Flag Bool Int


{-| Returns `n + 1`, and `s` with `n` appended.
-}
step : Int -> String -> Ok2
step n s =
    Ok2 (n + 1) (s ++ String.fromInt n)


{-| Returns a result built in one of two branches, by the sign of `n`.
-}
pick : Int -> Ok2
pick n =
    if n > 0 then
        Ok2 (n * 10) "pos"

    else
        Ok2 -1 "neg"


{-| Returns `acc` plus the sum of 1 to `n`, by tail recursion.
-}
sumTo : Int -> Int -> Ok2
sumTo acc n =
    if n == 0 then
        Ok2 acc "done"

    else
        sumTo (acc + n) (n - 1)


{-| Returns a vector of `k * 1.5`, `k` and 0.
-}
scale : Float -> Vec
scale k =
    Vec (k * 1.5) k 0


{-| Returns whether `n` is positive, and `n`.
-}
flag : Int -> Flag
flag n =
    Flag (n > 0) n


{-| Returns a result computed from those of `step` and `pick`.
-}
chained : Int -> Ok2
chained n =
    let
        (Ok2 m _) =
            step n ""
    in
    pick m |> (\(Ok2 v s) -> Ok2 (v // 5 + 2) s)


main =
    let
        _ =
            Debug.log "case"
                (case step 6 "" of
                    Ok2 n _ ->
                        n
                )

        (Ok2 _ s) =
            step 3 "a"

        _ =
            Debug.log "let" s

        _ =
            Debug.log "branches" (List.map (\n -> case pick n of Ok2 v _ -> v) [ 1, -5 ])

        _ =
            Debug.log "loop" (case sumTo 0 10 of Ok2 v _ -> v)

        (Vec x y _) =
            scale 1.5

        _ =
            Debug.log "float" (x + y)

        _ =
            Debug.log "bool" (List.map (\n -> case flag n of Flag b _ -> b) [ 1, -1 ])

        _ =
            Debug.log "escape" [ Ok2 1 "x", step 1 "y" |> (\(Ok2 _ t) -> Ok2 2 (String.left 1 t)) ]

        _ =
            Debug.log "chain" (case chained 4 of Ok2 v _ -> v)
    in
    text "done"
