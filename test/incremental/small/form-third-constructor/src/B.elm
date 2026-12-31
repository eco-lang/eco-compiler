module B exposing (..)


spin : Int -> List a -> ( List a, Maybe a )
spin n xs =
    if n > 0 then
        spin (n - 1) (List.reverse xs)

    else
        ( xs, List.head xs )
