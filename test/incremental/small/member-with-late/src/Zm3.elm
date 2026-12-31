module Zm3 exposing (..)

import Html exposing (text)
import Zm0 exposing (..)
import Zm1 exposing (..)
import Zm2 exposing (..)


foldM : (b -> a -> IO b) -> b -> List a -> IO b
foldM f b list =
    loop (foldMHelp f) ( list, b )
