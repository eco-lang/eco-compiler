module Zm0 exposing (..)

import Html exposing (text)


flip : (a -> b -> c) -> b -> a -> c
flip f y x = f x y
