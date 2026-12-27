module BuildType exposing (Build(..))

{-| A type whose layout changes although no edit touches its module: `BNamed` can be bare, and the type
a tagged union, as long as `Types.Inner` has no constructor without fields.
-}

import Types exposing (Inner)


type Build
    = BNamed Inner
    | BSized Int
