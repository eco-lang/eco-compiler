module InfiniteTypeSelfApplicationTest exposing (..)

{-| A top-level function that applies its argument to itself is rejected with an INFINITE TYPE error.

`x x` needs the type of `x` to be a function taking its own type. The native compiler once crashed on
this program (stack exhaustion while converting the cyclic type) instead of reporting it
(plans/eco-0.3.0-elm-exp-issue-fixes.md F1).

-}

-- COMPILE-ERROR: INFINITE TYPE, a top-level self application
-- CHECK: -- INFINITE TYPE -


f x =
    x x
