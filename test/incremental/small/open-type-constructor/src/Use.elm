module Use exposing (..)

import T
import Pass


use : Int -> Int
use n =
    T.un (Pass.pick n (T.mk n) (T.mk 7))
