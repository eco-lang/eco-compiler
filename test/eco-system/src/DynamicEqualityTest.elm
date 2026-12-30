module DynamicEqualityTest exposing (main)

{-| Two `Dynamic`s are equal when they hold equal values of the same type, and equal ones must hash
alike, or a hashed collection would keep both. `equal` compares equal values, most of them built in
two different ways. `unequal` compares values that differ in type or content, among them `from 1`
with `from 1.0` and two wrappers of the same Int. `hashes` puts two equal Dynamics in a `SeqSet`,
which must keep one.

Under JavaScript a Dynamic is compared without its type, so there `unequal` checks only two lists
with different elements.

-}

-- CHECK: equal: True
-- CHECK: unequal: True
-- CHECK: hashes: True

import Dynamic exposing (Dynamic)
import SeqSet
import System
import Task


{-| A wrapper around an Int, with the same content as `V`.
-}
type W
    = W Int


{-| A wrapper around an Int, with the same content as `W`.
-}
type V
    = V Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns whether a `SeqSet` made of `a` and `b` has one element, so that they hash alike and are
equal.
-}
oneEntry : Dynamic -> Dynamic -> Bool
oneEntry a b =
    SeqSet.size (SeqSet.fromList [ a, b ]) == 1


{-| Logs the three results that the output checks expect.
-}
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
                    , oneEntry (Dynamic.from "s") (Dynamic.from (String.fromChar 's'))
                    ]
                )
    in
    ()
