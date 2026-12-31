module Ge exposing (tot)

import Dict exposing (Dict)
import Gd


tot : Dict comparable Int -> Int
tot d =
    Gd.total d
