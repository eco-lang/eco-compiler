module MergeProbe exposing (main)

{-| A two-argument function applied to one argument and then, with `<|`, to a second computed
argument gives the same result whether the function is `Bitwise.and` itself or a top-level value
defined as `Bitwise.and` without parameters.

`kernelStyled 22` computes `Bitwise.and 7 <| Bitwise.shiftRightZfBy 1 22`, which is `11` masked to
`3`. `userStyled 44` does the same through `userAnd` with mask `15`: `22` masked to `6`.

## eco

The inliner (`Compiler.MonoOpt.InlineSimplify`) merges a partial application and the call that
completes it into one call when it knows how many arguments the function takes. For a function
defined without parameters, as here, it has to find that number through the definition. The CHECK
line covers the results, not the merge; `ECO_REPORT_INLINE=1` prints a count that includes
such merges, as `partialMerges`.

-}

import Bitwise
import Html exposing (text)

-- CHECK: results: (3,6)


{-| `Bitwise.and` under a new name, defined without parameters.
-}
userAnd : Int -> Int -> Int
userAnd =
    Bitwise.and


{-| Masks half of `x` with 7, calling `Bitwise.and` by its own name.
-}
kernelStyled : Int -> Int
kernelStyled x =
    Bitwise.and 7 <| Bitwise.shiftRightZfBy 1 x


{-| Masks half of `x` with 15, calling `Bitwise.and` through `userAnd`.
-}
userStyled : Int -> Int
userStyled x =
    userAnd 15 <| Bitwise.shiftRightZfBy 1 x


main =
    let
        _ =
            Debug.log "results" ( kernelStyled 22, userStyled 44 )
    in
    text "done"
