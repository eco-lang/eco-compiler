module RandomStepTest exposing (main)

{-| `Random.step` with a fixed seed. The numbers are eco's own, so a change in
them means that programs with a fixed seed give other results than before.

elm/random computes in 32 bits by means of `Bitwise.shiftRightZfBy 0`, which cuts
an `Int` to 32 bits in Elm and leaves it as it is in eco. It also multiplies past
2^53, where JavaScript rounds. So stock Elm gives other numbers, for `ints`:
[151805,502756,915043,200120,151805,343667,635397].

-}

-- DIVERGENCE: Int and Bitwise are 64-bit in eco, so elm/random gives other numbers for the same seed than Elm
-- CHECK: ints: [678328,94149,163415,788702,15938,441468,387972]
-- CHECK: wide: [-283587346,-1580841208,-175895767,4922869]
-- CHECK: floats: [0.47301194371000344,0.07335647477916496,0.5965508138286911]
-- CHECK: uniform: ['c','d','b','c','a','d','b','a']
-- CHECK: weighted: ["y","y","y","y","x","y","y","x"]
-- CHECK: independent: 210829

import Html exposing (text)
import Random


sample : Random.Generator a -> Int -> a
sample gen seed =
    Tuple.first (Random.step gen (Random.initialSeed seed))


seeds : List Int
seeds =
    [ 0, 1, 42, 4294967295, 4294967296, 1766920000000, -7 ]


main =
    let
        _ =
            Debug.log "ints" (List.map (sample (Random.int 0 1000000)) seeds)

        _ =
            Debug.log "wide" (sample (Random.list 4 (Random.int Random.minInt Random.maxInt)) 42)

        _ =
            Debug.log "floats" (List.map (sample (Random.float 0 1)) [ 0, 42, 1766920000000 ])

        _ =
            Debug.log "uniform" (sample (Random.list 8 (Random.uniform 'a' [ 'b', 'c', 'd' ])) 42)

        _ =
            Debug.log "weighted" (sample (Random.list 8 (Random.weighted ( 1, "x" ) [ ( 3, "y" ) ])) 42)

        _ =
            Debug.log "independent"
                (Tuple.first (Random.step (Random.int 0 1000000) (sample Random.independentSeed 42)))
    in
    text "done"
