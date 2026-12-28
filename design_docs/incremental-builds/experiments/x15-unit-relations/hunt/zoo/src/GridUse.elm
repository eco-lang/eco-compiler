module GridUse exposing (results)

import Grid exposing (Grid)
import Set exposing (Set)


type Cell
    = Dead
    | Alive


walk : Int -> Grid Cell -> Grid Cell
walk n g =
    if n <= 0 then
        g

    else
        walk (n - 1) (Grid.set (modBy 4 n) (modBy 3 (n * 2)) Alive g)


seen : Int -> Set Int
seen n =
    Set.fromList (List.map (modBy 5) (List.range 0 n))


pairs : Set ( Int, Char )
pairs =
    Set.fromList [ ( 1, 'a' ), ( 2, 'b' ), ( 1, 'a' ) ]


results : Int -> List String
results n =
    [ String.fromInt (Grid.count ((==) Alive) (walk n (Grid.make 4 3 Dead)))
    , String.fromInt (Set.size (seen n))
    , String.fromInt (Set.size pairs)
    , case Grid.get 1 1 (Grid.set 1 1 "q" (Grid.make 2 2 "-")) of
        Just s ->
            s

        Nothing ->
            "?"
    ]
