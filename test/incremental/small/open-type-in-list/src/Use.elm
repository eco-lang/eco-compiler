module Use exposing (..)

import T
import Pass


use : Int -> Int
use n =
    List.sum (List.map T.isNon (Pass.pass n [ T.none, T.none ]))


use2 : Int -> Int
use2 n =
    List.sum (List.map T.size (Pass.keep n (T.empty n)))
