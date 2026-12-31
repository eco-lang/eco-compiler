module Z exposing (..)

import P exposing (Trailing(..))


type Prob
    = ExpectedStart
    | ExpectedEnd
    | ExpectedSep
    | ExpectedInt


intList : P.Parser c Prob (List Int)
intList =
    P.sequence
        { start = P.Token "q" ExpectedStart
        , separator = P.Token "," ExpectedSep
        , end = P.Token "]" ExpectedEnd
        , spaces = P.succeed ()
        , item = P.int ExpectedInt
        , trailing = Forbidden
        }
