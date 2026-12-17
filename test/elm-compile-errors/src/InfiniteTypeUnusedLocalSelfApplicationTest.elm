module InfiniteTypeUnusedLocalSelfApplicationTest exposing (..)

{-| A self-applying local function is rejected with an INFINITE TYPE error even when nothing uses it.

`g y = y y` is never called, so no other constraint fails: only the occurs check, run on the `let`'s
names after its body, finds the cycle. The native compiler once accepted this program
(plans/eco-0.3.0-elm-exp-issue-fixes.md F1).

-}

-- COMPILE-ERROR: INFINITE TYPE, an unused local self application
-- CHECK: -- INFINITE TYPE -


f x =
    let
        g y =
            y y
    in
    1
