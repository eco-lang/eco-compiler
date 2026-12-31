module Zm2 exposing (..)

import Basics exposing (..)
import Char exposing (..)
import List exposing (..)
import Maybe exposing (..)
import String exposing (..)
import Html
import Zm0 exposing (..)


size : MyDict k v -> Int
size d =
    case d of
        Empty ->
            0

        Entry _ _ _ ->
            1
