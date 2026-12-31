module B exposing (other, show)


show : Int -> String
show k =
    let
        loop : Int -> a -> Maybe a -> List (Maybe a)
        loop n x m =
            if n <= 0 then
                step n x m

            else
                loop (n - 1) x (Just x)

        step : Int -> a -> Maybe a -> List (Maybe a)
        step n x m =
            if n < 0 then
                [ m, Nothing ]

            else
                m :: loop (n - 1) x m ++ step (0 - 1) x (Just x)

        inner h y =
            let
                a n =
                    if n <= 0 then
                        [ h y, Nothing ]

                    else
                        b (n - 1)

                b n =
                    h y :: a (n - 1)
            in
            a 3
    in
    Debug.toString ( loop k ( k, "q" ) Nothing, loop 0 1.5 Nothing, step k "s" (Just "t") )
        ++ Debug.toString ( inner Just k, inner (\_ -> Nothing) "z", inner (\r -> Maybe.map .n r) (Just { n = 4 }) )


other : Int -> String
other n =
    String.fromInt (n + 1)
