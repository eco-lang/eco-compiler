module B exposing (..)


type Inner
    = X Int


pick : List Inner -> List ( Bool, Maybe Inner )
pick xs =
    case xs of
        a :: b :: rest ->
            ( a == b, Just (choose a b 3) ) :: pick (b :: rest)

        _ ->
            []


choose : Inner -> Inner -> Int -> Inner
choose a b n =
    if n > 0 then
        choose b a (n - 1)

    else
        a
