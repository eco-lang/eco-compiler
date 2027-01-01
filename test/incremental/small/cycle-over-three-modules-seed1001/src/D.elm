module D exposing (..)


mk : Int -> ( Int, Int )
mk x =
    ( x, 1 )


un : ( Int, Int ) -> Int
un p =
    Tuple.first p


join : ( Int, Int ) -> ( Int, Int ) -> ( Int, Int )
join a b =
    if un a > un b then
        a

    else
        b
