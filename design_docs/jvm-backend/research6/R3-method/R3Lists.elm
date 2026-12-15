module R3Lists exposing (benchDropCells, benchDropChunked, benchSumCells, benchSumChunked, benchTakeCells, benchTakeChunked, benchTakeSmall)

{-| R3 research: list-take-drop split into its halves, and the other spine of each. -}


m : Int
m =
    20000


h : Int
h =
    m // 2


chunked : List Int
chunked =
    List.range 1 m


cells : List Int
cells =
    List.foldl (\x acc -> x :: acc) [] (List.range 1 m)


rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


benchTakeChunked : Int -> Bool
benchTakeChunked size =
    rounds size (\_ -> List.sum (List.take h chunked)) == size * (h * (h + 1) // 2)


benchTakeCells : Int -> Bool
benchTakeCells size =
    rounds size (\_ -> List.sum (List.take h cells)) == size * (m * (m + 1) // 2 - h * (h + 1) // 2)


benchDropCells : Int -> Bool
benchDropCells size =
    rounds size (\_ -> List.sum (List.drop h cells)) == size * (h * (h + 1) // 2)


benchDropChunked : Int -> Bool
benchDropChunked size =
    rounds size (\_ -> List.sum (List.drop h chunked)) == size * (m * (m + 1) // 2 - h * (h + 1) // 2)


benchSumChunked : Int -> Bool
benchSumChunked size =
    rounds size (\_ -> List.sum chunked) == size * (m * (m + 1) // 2)


benchSumCells : Int -> Bool
benchSumCells size =
    rounds size (\_ -> List.sum cells) == size * (m * (m + 1) // 2)


{-| take of 3 to 40 elements, many times: short takes as real programs do. -}
benchTakeSmall : Int -> Bool
benchTakeSmall size =
    rounds size (\r -> List.sum (List.take (3 + modBy 38 r) cells) + List.sum (List.take (3 + modBy 38 r) chunked))
        > 0

