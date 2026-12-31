module Udynback exposing (..)

import T1m exposing (..)
import Dynamic


u : T1 -> String
u a =
    Dynamic.typeName (Dynamic.typeOf (Dynamic.from a))
