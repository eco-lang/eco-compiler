module FunctionValueBesideParameterTest exposing (main)

{-| A list holding a function the compiler cannot name beside one it can must apply each function
to its own element.

The compiler tracks which functions can reach a call (a _lambda set_) and can call a sole member
directly. If the unknown function leaves no trace in the set of the list's elements, the known one
looks like the sole member and is applied in place of both: `viaParameter inc` would then give 6
for its first element, not 8.

The unknown function comes from a parameter, from a call's result and from a record field, each
ahead of `dec`. The labels ending in `after` put it behind `dec`, `consumed` hands two functions
to the one function in a list, and `lambda in front` conses a lambda onto a list. The CHECK lines
give the element results in list order.

`inc` and `dec` are left without an annotation so that their members reach the list's elements.

-}

-- CHECK: parameter: [8,6]
-- CHECK: result: [71,6]
-- CHECK: field: [8,6]
-- CHECK: consumed: [71,69]
-- CHECK: alias after: [6,8]
-- CHECK: local after: [6,8]
-- CHECK: lambda in front: [21,6]
-- CHECK: applied after: [6,-2]

import Html exposing (text)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Returns a function that multiplies by `k` and adds 1 when `k` is over 5, and the identity
function otherwise.
-}
times : Int -> Int -> Int
times k =
    if k > 5 then
        \x -> x * k + 1

    else
        \x -> x


{-| Applies `p`, a parameter, and then `dec` to 7.
-}
viaParameter : (Int -> Int) -> List Int
viaParameter p =
    List.map (\h -> h 7) [ p, dec ]


{-| Applies the function that `times k` returns, and `dec`, to 7.
-}
viaResult : Int -> List Int
viaResult k =
    List.map (\h -> h 7) [ times k, dec ]


{-| Applies the function in the field `f`, and `dec`, to 7.
-}
viaField : { f : Int -> Int } -> List Int
viaField r =
    List.map (\h -> h 7) [ r.f, dec ]


{-| Applies `f` to ten times `x`.
-}
scaled : (Int -> Int) -> Int -> Int
scaled f x =
    f (x * 10)


{-| Calls `scaled`, taken from a list, with `inc` and then with `dec`.
-}
viaConsumed : Int -> List Int
viaConsumed n =
    List.map (\g -> g inc n) [ scaled ] ++ List.map (\g -> g dec n) [ scaled ]


{-| Applies `dec`, and `p` under a local name, to 7.
-}
viaAliasAfter : (Int -> Int) -> List Int
viaAliasAfter p =
    List.map (\h -> h 7)
        [ dec
        , let
            q =
                p
          in
          q
        ]


{-| Applies `dec`, and the function a local function returns, to 7. That function is `p` when `k`
is below 9.
-}
viaLocalAfter : (Int -> Int) -> Int -> List Int
viaLocalAfter p k =
    List.map (\h -> h 7)
        [ dec
        , let
            q j =
                if j > k then
                    p

                else
                    dec
          in
          q 9
        ]


{-| The results of applying a tripling lambda, consed onto a list of `dec`, and `dec` to 7.
-}
viaLambdaInFront : List Int
viaLambdaInFront =
    List.map (\h -> h 7) ((\x -> x * 3) :: [ dec ])


{-| Applies `dec`, and the function left when `p` has received 5, to 7.
-}
viaAppliedAfter : (Int -> Int -> Int) -> List Int
viaAppliedAfter p =
    List.map (\h -> h 7) [ dec, (\a -> p a) 5 ]


main =
    let
        _ =
            Debug.log "parameter" (viaParameter inc)

        _ =
            Debug.log "result" (viaResult 10)

        _ =
            Debug.log "field" (viaField { f = inc })

        _ =
            Debug.log "consumed" (viaConsumed 7)

        _ =
            Debug.log "alias after" (viaAliasAfter inc)

        _ =
            Debug.log "local after" (viaLocalAfter inc 3)

        _ =
            Debug.log "lambda in front" viaLambdaInFront

        _ =
            Debug.log "applied after" (viaAppliedAfter (\a b -> a - b))
    in
    text "done"
