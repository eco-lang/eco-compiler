module InfiniteTypeListOfItselfTest exposing (..)

{-| A list holding a value and a list of that same value is rejected with an INFINITE TYPE error.

`[ x, [ x ] ]` needs the type of `x` to equal `List` of itself. The native compiler once crashed on
this program instead of reporting it (plans/eco-0.3.0-elm-exp-issue-fixes.md F1).

-}

-- COMPILE-ERROR: INFINITE TYPE, a value and a list of it in one list
-- CHECK: -- INFINITE TYPE -


f x =
    [ x, [ x ] ]
