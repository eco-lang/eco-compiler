module Zm3 exposing (..)

import Basics exposing (..)
import Char exposing (..)
import List exposing (..)
import Maybe exposing (..)
import String exposing (..)
import Html
import Zm0 exposing (..)
import Zm1 exposing (..)
import Zm2 exposing (..)


testValue : Int
testValue =
    let
        d0 =
            Empty

        d1 =
            insert ( "k0", 0 ) 0 d0

        d2 =
            insert ( "k1", 1 ) 10 d1

        d3 =
            insert ( "k2", 2 ) 20 d2

        d4 =
            insert ( "k3", 3 ) 30 d3

        d5 =
            insert ( "k4", 4 ) 40 d4
    in
    size d5
