module InfiniteTypeSelfApplicationTest exposing (..)

{-| A top-level function that applies its argument to itself must be rejected with an INFINITE TYPE
error.

`x x` needs the type of `x` to be a function taking its own type. The failure guarded against is a
native compiler that exhausts its stack converting the cyclic type, and so crashes instead of
reporting the error.

-}

-- COMPILE-ERROR: INFINITE TYPE, a top-level self application
-- CHECK: -- INFINITE TYPE -


{-| The ill-typed function, which applies `x` to itself.
-}
f x =
    x x
