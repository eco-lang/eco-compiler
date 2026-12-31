module Zm2 exposing (..)

import Html exposing (text)
import Zm0 exposing (..)


foldMHelp : (b -> a -> IO b) -> ( List a, b ) -> IO (Step ( List a, b ) b)
foldMHelp callback ( list, result ) =
    case list of
        [] ->
            \s -> ( s, Done result )

        x :: rest ->
            \s ->
                let
                    ( s2, newAcc ) =
                        callback result x s
                in
                ( s2, Loop ( rest, newAcc ) )
