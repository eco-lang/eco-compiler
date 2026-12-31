module Zm0 exposing (..)

import Basics exposing (..)
import Char exposing (..)
import List exposing (..)
import Maybe exposing (..)
import String exposing (..)
import Html


type MyDict k v
    = Empty
    | Entry k v (MyDict k v)
