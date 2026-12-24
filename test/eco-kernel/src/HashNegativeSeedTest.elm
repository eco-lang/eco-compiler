module HashNegativeSeedTest exposing (main)

{-| `Eco.Hash.stringWithSeed` with a negative seed. The hash is in `[0, 2^26)` for every seed,
because the seed is first reduced as `modBy` reduces it. The `%` of C++ and of JavaScript keeps the
sign of a negative number, so a kernel that used it alone could return a negative hash.

The CHECK lines give the hashes of three Strings with the seed -1000000 and of one with the seed
-5, assert that the four are in range, and give the hash of `"abc"` with the positive seed 23 as a
control. The expected hashes are those of the formula in the docstring of `stringWithSeed`.

-}

-- CHECK: negEmpty: 66108864
-- CHECK: negA: 34108968
-- CHECK: negAb: 51854225
-- CHECK: negHello: 7079474
-- CHECK: inRange: True
-- CHECK: pos: 943378

import Eco.Hash
import Platform


{-| Returns `b`. The first argument is there to make one `let` binding depend on another, which
fixes the order of their `Debug.log` lines.
-}
after : a -> b -> b
after _ b =
    b


{-| Logs each hash and the range check, in the order of the CHECK lines, when it is applied.
-}
report : () -> ()
report _ =
    let
        negEmpty =
            Debug.log "negEmpty" (Eco.Hash.stringWithSeed (-1000000) "")

        negA =
            after negEmpty (Debug.log "negA" (Eco.Hash.stringWithSeed (-1000000) "a"))

        negAb =
            after negA (Debug.log "negAb" (Eco.Hash.stringWithSeed (-1000000) "ab"))

        negHello =
            after negAb (Debug.log "negHello" (Eco.Hash.stringWithSeed (-5) "hello"))

        -- Fresh calls, not the `Debug.log` results above, so that this check does not also
        -- depend on what `Debug.log` returns.
        inRange =
            after negHello
                (Debug.log "inRange"
                    (List.all (\h -> h >= 0 && h < 67108864)
                        [ Eco.Hash.stringWithSeed (-1000000) ""
                        , Eco.Hash.stringWithSeed (-1000000) "a"
                        , Eco.Hash.stringWithSeed (-1000000) "ab"
                        , Eco.Hash.stringWithSeed (-5) "hello"
                        ]
                    )
                )
    in
    after inRange (always () (Debug.log "pos" (Eco.Hash.stringWithSeed 23 "abc")))


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
