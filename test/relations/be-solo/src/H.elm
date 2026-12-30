module H exposing (g)
g : Int -> Int -> Int
g n acc =
    let
        a0 = n + acc
        a1 = if modBy 3 a0 == 1 then a0 * 5 + n else a0 - acc * 6
        a2 = if modBy 4 a1 == 2 then a1 * 7 + n else a1 - acc * 7
        a3 = if modBy 5 a2 == 0 then a2 * 9 + n else a2 - acc * 8
        a4 = if modBy 6 a3 == 1 then a3 * 11 + n else a3 - acc * 9
        a5 = if modBy 7 a4 == 2 then a4 * 13 + n else a4 - acc * 10
        a6 = if modBy 8 a5 == 0 then a5 * 15 + n else a5 - acc * 11
        a7 = if modBy 9 a6 == 1 then a6 * 17 + n else a6 - acc * 12
        a8 = if modBy 10 a7 == 2 then a7 * 19 + n else a7 - acc * 13
        a9 = if modBy 11 a8 == 0 then a8 * 21 + n else a8 - acc * 14
        a10 = if modBy 12 a9 == 1 then a9 * 23 + n else a9 - acc * 15
    in
    a10 + a3 * a7
