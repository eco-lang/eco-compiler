module InfiniteTypeUnusedLocalSelfApplicationTest exposing (..)

{-| A self-applying local function must be rejected with an INFINITE TYPE error even when nothing
uses it.

`g y = y y` is never called, so no other constraint fails: only the occurs check, run on the `let`'s
names after its body, finds the cycle. The failure guarded against is a compiler that accepts this
program.

-}

-- COMPILE-ERROR: INFINITE TYPE, an unused local self application
-- CHECK: -- INFINITE TYPE -


{-| A function that is well typed but for its unused local `g`.
-}
f x =
    let
        g y =
            y y
    in
    1
