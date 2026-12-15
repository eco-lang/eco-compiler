module R4Lists exposing (..)

{-| R4 probes: each List operation on a dense chunk (`List.range`) and on a cons spine (`List.map`'s result,
which eco native builds as cells), 20,000 Ints, `size` rounds. Every probe's total is checked.
-}


m : Int
m =
    20000


h : Int
h =
    m // 2


chunk : List Int
chunk =
    List.range 1 m


spine : List Int
spine =
    List.map (\x -> x + 1) (List.range 0 (m - 1))


rounds : Int -> (Int -> Int) -> Int
rounds size f =
    List.foldl (\r acc -> acc + f r) 0 (List.range 1 size)


headOr : List Int -> Int
headOr xs =
    case xs of
        x :: _ ->
            x

        [] ->
            0


walk : List Int -> Int -> Int
walk xs acc =
    case xs of
        x :: rest ->
            walk rest (acc + x)

        [] ->
            acc


depth : List Int -> Int
depth xs =
    case xs of
        _ :: rest ->
            1 + depth rest

        [] ->
            0


step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


sumOf : Int
sumOf =
    m * (m + 1) // 2


sumB : List Int -> Int -> Bool
sumB xs size =
    rounds size (\r -> List.sum xs + r) == size * sumOf + size * (size + 1) // 2


lenB : List Int -> Int -> Bool
lenB xs size =
    rounds size (\r -> List.length xs + r) == size * m + size * (size + 1) // 2


dropB : List Int -> Int -> Bool
dropB xs size =
    rounds size (\r -> headOr (List.drop (h + modBy 2 r) xs)) == size * (h + 1) + size // 2


takeB : List Int -> Int -> Bool
takeB xs size =
    rounds size (\r -> List.length (List.take (h + modBy 2 r) xs)) == size * h + size // 2


revB : List Int -> Int -> Bool
revB xs size =
    rounds size (\r -> headOr (List.reverse xs) + r) == size * m + size * (size + 1) // 2


appB : List Int -> Int -> Bool
appB xs size =
    rounds size (\r -> List.length (xs ++ [ r ])) == size * (m + 1)


foldrB : List Int -> Int -> Bool
foldrB xs size =
    let
        w =
            List.foldr step 7 chunk
    in
    rounds size (\_ -> List.foldr step 7 xs - w) == 0


walkB : List Int -> Int -> Bool
walkB xs size =
    rounds size (\r -> walk xs r) == size * sumOf + size * (size + 1) // 2


depthB : List Int -> Int -> Bool
depthB xs size =
    rounds size (\_ -> depth xs) == size * m


mapB : List Int -> Int -> Bool
mapB xs size =
    rounds size (\_ -> List.sum (List.map (\x -> x * 2) xs)) == size * 2 * sumOf


sumChunk : Int -> Bool
sumChunk =
    sumB chunk


sumSpine : Int -> Bool
sumSpine =
    sumB spine


lenChunk : Int -> Bool
lenChunk =
    lenB chunk


lenSpine : Int -> Bool
lenSpine =
    lenB spine


dropChunk : Int -> Bool
dropChunk =
    dropB chunk


dropSpine : Int -> Bool
dropSpine =
    dropB spine


takeChunk : Int -> Bool
takeChunk =
    takeB chunk


takeSpine : Int -> Bool
takeSpine =
    takeB spine


revChunk : Int -> Bool
revChunk =
    revB chunk


revSpine : Int -> Bool
revSpine =
    revB spine


appChunk : Int -> Bool
appChunk =
    appB chunk


appSpine : Int -> Bool
appSpine =
    appB spine


foldrChunk : Int -> Bool
foldrChunk =
    foldrB chunk


foldrSpine : Int -> Bool
foldrSpine =
    foldrB spine


walkChunk : Int -> Bool
walkChunk =
    walkB chunk


walkSpine : Int -> Bool
walkSpine =
    walkB spine


depthChunk : Int -> Bool
depthChunk =
    depthB chunk


depthSpine : Int -> Bool
depthSpine =
    depthB spine


mapChunk : Int -> Bool
mapChunk =
    mapB chunk


mapSpine : Int -> Bool
mapSpine =
    mapB spine
