module LssKeyedFanoutTest exposing (main)

{-| Three different lambdas of the same type, passed to one recursive higher-order function, each
keep their own behaviour.

`applyN f n acc` applies `f` to `acc` `n` times. With `n` = 3:

  - `a`: `\x -> x + 1` from 0 gives 3.
  - `b`: `\x -> x * 2` from 1 gives 8.
  - `c`: `\x -> x + 4` from 1 gives 13.

## eco

Lambda-set specialization can compile a separate copy of `applyN` for each lambda, so that `f acc`
is a direct call in each copy. When the setting `mono.lss.maxSpecsPerGlobal` limits the number of
copies, later lambdas share one. The output must be the same either way; the test itself checks
only the configuration it is built with.

-}

-- CHECK: a: 3
-- CHECK: b: 8
-- CHECK: c: 13

import Html exposing (text)


{-| Applies `f` to `acc` `n` times.
-}
applyN : (Int -> Int) -> Int -> Int -> Int
applyN f n acc =
    if n <= 0 then
        acc

    else
        applyN f (n - 1) (f acc)


main =
    let
        _ =
            Debug.log "a" (applyN (\x -> x + 1) 3 0)

        _ =
            Debug.log "b" (applyN (\x -> x * 2) 3 1)

        _ =
            Debug.log "c" (applyN (\x -> x + 4) 3 1)
    in
    text "done"
