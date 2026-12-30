module NumGen exposing (..)


sumBy : (a -> number) -> List a -> number
sumBy f xs =
    List.foldl (\x acc -> acc + f x) 0 xs


poly : number -> number -> number
poly a b =
    a * a + 3 * b


clampTo : comparable -> comparable -> comparable
clampTo lim x =
    if x > lim then
        lim

    else
        x


glue : appendable -> appendable -> appendable
glue a b =
    a ++ b ++ a


power : number -> Int -> number
power b n =
    if n <= 0 then
        1

    else
        b * power b (n - 1)
