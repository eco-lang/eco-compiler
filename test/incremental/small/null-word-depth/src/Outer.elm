module Outer exposing (Outer(..))

import Inner exposing (Inner)


type Outer
    = ONone
    | OSome Inner
