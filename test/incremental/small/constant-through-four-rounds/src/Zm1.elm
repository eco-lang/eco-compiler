module Zm1 exposing (..)

import Basics exposing (..)
import Char exposing (..)
import List exposing (..)
import Maybe exposing (..)
import String exposing (..)
import Html
import Zm0 exposing (..)


insert : k -> v -> MyDict k v -> MyDict k v
insert key val dict =
    Entry key val dict
