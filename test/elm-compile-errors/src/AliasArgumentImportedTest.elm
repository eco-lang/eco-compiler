module AliasArgumentImportedTest exposing (..)

{-| An error shows the argument of an imported value's alias as its module wrote it.

`m.names` is a `Pair (List Name)`. Comparing one of its fields with a
`List String` unifies that field with it, and must not turn the argument in the
second error message into `List String`: the two are equal, but the program never
wrote the second.

-}

-- COMPILE-ERROR: TYPE MISMATCH, naming the alias's argument as it was written
-- CHECK: -- TYPE MISMATCH -
-- CHECK: Pair (List Name)

import AliasArgumentImportedHelper exposing (Name, Pair, model)


x =
    let
        -- One value looked at twice: each use of `model` would get a type of its own.
        m =
            model
    in
    [ "a" ] == m.names.first && m.names + 1 > 0
