module KernelCallbackGlobalRefLambdaSetTest exposing (main)

{-| A global function passed to a kernel together with a list of functions must be compiled for
every function in the list, not only for the first ones the compiler met.

`List.map2 (<|) [ isA, isB ] xs` applies each function of the list through `(<|)`. The compiler
specializes `(<|)` for the set of functions its parameter can be. The list's elements share that set
with `isA`'s own type, and the earlier `List.map isA` has already put `isA` in it. If the argument
`(<|)` were translated before the list, it would be specialized for `isA` alone, and its body would
call `isA` for every element: `apL` would be `[True,False]`. The first line of `main` is therefore
part of the fixture.

-}

import Html exposing (text)


-- CHECK: first: [True,False]
-- CHECK: apL: [True,True]
-- CHECK: apR: [True,True]
-- CHECK: three: [True,True,True]


{-| Tells whether `n` is 1.
-}
isA : Int -> Bool
isA n =
    n == 1


{-| Tells whether `n` is 2.
-}
isB : Int -> Bool
isB n =
    n == 2


{-| Tells whether `n` is 3.
-}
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
