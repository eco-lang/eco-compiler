module Q exposing (run)


type W
    = W String
    | V


run : Int -> String
run n =
    case go n (W "a") of
        W s ->
            s

        _ ->
            ""


go : Int -> W -> W
go n w =
    if n > 0 then
        go (n - 1) w

    else
        w
