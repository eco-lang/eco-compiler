module B exposing (show)


show : Int -> String
show n =
    let
        mono_cse_8 =
            String.repeat n "a"
    in
    let
        mono_cse_9 =
            String.fromInt (n * 7)
    in
    let
        go k acc =
            if k <= 0 then
                acc

            else if modBy 3 k == 0 then
                go (k - 1) (mono_cse_8 :: acc)

            else
                go (k - 1) (mono_cse_9 :: acc)
    in
    if n > 10 then
        show (n - 1) ++ String.concat (go n [])

    else
        String.concat (List.reverse (go n [])) ++ String.concat (go (n + 1) [ mono_cse_8 ])
