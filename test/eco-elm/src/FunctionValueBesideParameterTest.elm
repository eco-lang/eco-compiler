module FunctionValueBesideParameterTest exposing (main)

{-| A function value of unknown origin beside a known function.

Lambda-set specialization must not take the known one for the only member of the
list's elements. `viaParameter` answered 6 for its first element, `dec` applied
in place of `inc`, because the annotated parameter wrote nothing to the set it
was joined with. The `after` cases have the unknown value second, when the known one is already in the
set, and `lambda in front` joins the two in a kernel's (`List.cons`) result. `inc` and `dec` have no annotation on purpose: with one, their members do not
reach the list's elements.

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


inc x =
    x + 1


dec x =
    x - 1


times : Int -> Int -> Int
times k =
    if k > 5 then
        \x -> x * k + 1

    else
        \x -> x


viaParameter : (Int -> Int) -> List Int
viaParameter p =
    List.map (\h -> h 7) [ p, dec ]


viaResult : Int -> List Int
viaResult k =
    List.map (\h -> h 7) [ times k, dec ]


viaField : { f : Int -> Int } -> List Int
viaField r =
    List.map (\h -> h 7) [ r.f, dec ]


scaled : (Int -> Int) -> Int -> Int
scaled f x =
    f (x * 10)


viaConsumed : Int -> List Int
viaConsumed n =
    List.map (\g -> g inc n) [ scaled ] ++ List.map (\g -> g dec n) [ scaled ]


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


viaLambdaInFront : List Int
viaLambdaInFront =
    List.map (\h -> h 7) ((\x -> x * 3) :: [ dec ])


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
