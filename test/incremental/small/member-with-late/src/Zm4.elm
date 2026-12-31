module Zm4 exposing (..)

import Html exposing (text)
import Zm0 exposing (..)


addM : Int -> Int -> IO Int
addM acc x s =
    ( s + 1, acc + x )
