module TreeUse exposing (results)

import Tree exposing (Tree(..))


words : List String
words =
    [ "delta", "alpha", "gamma", "beta" ]


toList : Tree a -> List a
toList t =
    Tree.foldr (::) [] t


depth : Tree a -> Int
depth t =
    case t of
        Leaf ->
            0

        Node l _ r ->
            1 + max (depth l) (depth r)


results : Int -> List String
results n =
    [ String.join "," (toList (Tree.fromList words))
    , String.fromInt (Tree.size (Tree.fromList (List.range 1 n)))
    , String.join "," (List.map String.fromInt (toList (Tree.map (\k -> k * n) (Tree.fromList [ 3, 1, 2 ]))))
    , String.fromInt (depth (Tree.fromList [ ( 1, "a" ), ( 2, "b" ) ]))
    ]
