module NullableChainClosureTest exposing (main)

{-| A `case` on a pair of `Maybe`s whose fallback branch holds a closure gives the right result for
every combination of `Just` and `Nothing`.


## eco

`Maybe { n : Int }` can be nullable: `Just r` is `r` itself. `Compiler.MonoOpt.NullableMaybe` then
splits the two `Just` tests of the first branch into nested tests, each with the fallback as its
failure branch. The fallback here holds a lambda, which must not be in the program twice, so the
pass moves it into a jump that both tests share.

-}

-- CHECK: jj: 3
-- CHECK: jn: 10
-- CHECK: nj: 10
-- CHECK: nn: 10

import Html exposing (text)


{-| Returns the sum of the two numbers when both are there, and otherwise 10, which it adds up with
a lambda so that the fallback branch holds a closure.
-}
pairOr : ( Maybe { n : Int }, Maybe { n : Int } ) -> Int
pairOr p =
    case p of
        ( Just a, Just b ) ->
            a.n + b.n

        _ ->
            List.foldl (\x acc -> x + acc) 0 [ 1, 2, 3, 4 ]


main =
    let
        r n =
            Just { n = n }

        _ =
            Debug.log "jj" (pairOr ( r 1, r 2 ))

        _ =
            Debug.log "jn" (pairOr ( r 1, Nothing ))

        _ =
            Debug.log "nj" (pairOr ( Nothing, r 2 ))

        _ =
            Debug.log "nn" (pairOr ( Nothing, Nothing ))
    in
    text "done"
