module DynamicEqualityTest exposing (main)

{-| `==` and hashing on eco/system's `Dynamic` (plans/dynamic.md, decision 2): two Dynamics are equal when
they hold equal values of the same type, so `from 1 == from 1.0` is False, and equal Dynamics hash alike: a
`SeqSet` (hashed) of two equal Dynamics keeps one entry.

Natively the real checks; under JavaScript, where a Dynamic is its value and types are unknown, the
stubs' answers.

-}

-- CHECK: equal: True
-- CHECK: unequal: True
-- CHECK: hashes: True

import Dynamic exposing (Dynamic)
import SeqSet
import System
import Task


type W
    = W Int


type V
    = V Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


oneEntry : Dynamic -> Dynamic -> Bool
oneEntry a b =
    SeqSet.size (SeqSet.fromList [ a, b ]) == 1


report : () -> ()
report () =
    let
        built n =
            W (n + 1)

        _ =
            Debug.log "equal"
                (List.all identity
                    [ Dynamic.from [ 1, 2 ] == Dynamic.from (List.range 1 2)
                    , Dynamic.from (W 2) == Dynamic.from (built 1)
                    , Dynamic.from { a = "x", b = Just 1 } == Dynamic.from { b = Just 1, a = String.fromChar 'x' }
                    , Dynamic.equal (Dynamic.from 'c') (Dynamic.from 'c')
                    ]
                )

        _ =
            Debug.log "unequal"
                (if Dynamic.isSupported then
                    List.all identity
                        [ Dynamic.from 1 /= Dynamic.from 1.0
                        , Dynamic.from ( 1, 2 ) /= Dynamic.from [ 1, 2 ]
                        , Dynamic.from (W 1) /= Dynamic.from (V 1)
                        , Dynamic.from (W 1) /= Dynamic.from 1
                        , Dynamic.from [ 1 ] /= Dynamic.from [ 2 ]
                        ]

                 else
                    Dynamic.from [ 1 ] /= Dynamic.from [ 2 ]
                )

        _ =
            Debug.log "hashes"
                (List.all identity
                    [ oneEntry (Dynamic.from [ 1, 2 ]) (Dynamic.from (List.range 1 2))
                    , oneEntry (Dynamic.from (W 2)) (Dynamic.from (built 1))
                    , oneEntry (Dynamic.from { a = "x" }) (Dynamic.from { a = String.fromChar 'x' })
                    , Dynamic.hash (Dynamic.from "s") == Dynamic.hash (Dynamic.from (String.fromChar 's'))
                    ]
                )
    in
    ()
