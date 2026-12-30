module Mid exposing (chosen, colored, cost, fixed, partly, through)

import Alias
import Base


through : Int -> Int
through n =
    Alias.renamed (n + 1)


chosen : Int -> Int
chosen n =
    Base.twice (Base.choose Base.inc) n


fixed : Int -> Int
fixed n =
    Base.poly n


partly : List Int -> List Int
partly ns =
    List.map (Base.later 3) ns


type alias Step =
    Int -> Int


cost : Int -> Step
cost n =
    Base.small n


colored : Int -> Int
colored n =
    case Base.Green n of
        Base.Green m ->
            Base.named (Base.Green m)

        _ ->
            0
