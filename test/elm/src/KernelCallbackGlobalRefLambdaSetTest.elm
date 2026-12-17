module KernelCallbackGlobalRefLambdaSetTest exposing (main)

{-| A global function passed to a kernel together with a list of functions is specialized at a
lambda set that holds every function in the list.

`List.map2 (<|) [ isA, isB ] xs` applies each function of the list through `(<|)`. Under lambda-set
specialization the solver engine translated the argument `(<|)` before the list, and so filed
`(<|)`'s specialization at the lambda set its parameter had at that moment. The list's element type
shares its set with `isA`'s own type, and an earlier `List.map isA` had already put `isA` there, so
`(<|)` was filed at the set `{ isA }` before the list added `isB`, and its body called `isA` for
every element. The compiler's own `HoleyAliasLocalRecTest` failed natively so
(plans/eco-0.3.0-elm-exp-issue-fixes.md F2).

-}

import Html exposing (text)


-- CHECK: first: [True,False]
-- CHECK: apL: [True,True]
-- CHECK: apR: [True,True]
-- CHECK: three: [True,True,True]


isA : Int -> Bool
isA n =
    n == 1


isB : Int -> Bool
isB n =
    n == 2


isC : Int -> Bool
isC n =
    n == 3


main =
    let
        _ =
            Debug.log "first" (List.map isA [ 1, 2 ])

        _ =
            Debug.log "apL" (List.map2 (<|) [ isA, isB ] [ 1, 2 ])

        _ =
            Debug.log "apR" (List.map2 (|>) [ 1, 2 ] [ isA, isB ])

        _ =
            Debug.log "three" (List.map2 (<|) [ isA, isB, isC ] [ 1, 2, 3 ])
    in
    text ""
