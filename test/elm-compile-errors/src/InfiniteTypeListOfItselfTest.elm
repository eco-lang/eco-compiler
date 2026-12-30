module InfiniteTypeListOfItselfTest exposing (..)

{-| A list holding a value and a list of that same value must be rejected with an INFINITE TYPE
error.

`[ x, [ x ] ]` needs the type of `x` to equal `List` of itself. The failure guarded against is a
native compiler that crashes on this program instead of reporting it.

-}

-- COMPILE-ERROR: INFINITE TYPE, a value and a list of it in one list
-- CHECK: -- INFINITE TYPE -


{-| The ill-typed function: `x` is both an element and the element of an element.
-}
f x =
    [ x, [ x ] ]
