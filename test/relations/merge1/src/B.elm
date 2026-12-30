module B exposing (b)

import K exposing (Box(..))


b : Int -> List Int -> List Int
b n xs =
    List.map (\q -> K.run q n) (List.map (if n > 5 then Wrap else (\_ -> Nope)) [])
