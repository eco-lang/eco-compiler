module FunUse exposing (results)

import FunReg
import FunT exposing (Step(..))


collatz : Step Int
collatz =
    Choice (\n -> modBy 2 n == 0) (Pure (\n -> n // 2)) (Pure (\n -> 3 * n + 1))


apply : String -> Int -> Int
apply s n =
    case FunReg.find s of
        Just h ->
            h.run n

        Nothing ->
            n


results : Int -> List String
results n =
    [ String.fromInt (FunT.run (Seq (List.repeat n collatz)) 7)
    , String.fromInt (FunT.twice (apply "dbl") n)
    , String.fromInt (List.foldl apply n [ "inc", "neg", "sq", "zzz" ])
    , FunT.twice (String.append "o") "k"
    ]
